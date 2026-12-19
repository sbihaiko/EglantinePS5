// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "common/assert.h"
#include "common/common_types.h"
#include "common/scope_exit.h"
#include "video_core/nx2_port_switches.h"

namespace VideoCommon {

/// Packets from the GPU back (E) to GPURender (R) in order: an SPSC byte ring of a header and a
/// typed payload each, built in place, so a packet allocates nothing (port of Fritchii's follower
/// ring, ead877857). A packet never straddles the ring's end: a pad fills the tail. A lent packet
/// runs a call on R while E waits for it (Lend). A posted call runs on R and E does not wait
/// (PostCall, issue #61, rule (d)): the packet owns the call's argument. Both sides poll for a
/// while before they park: a futex wake-up costs more than a packet. Each side wakes only a parked
/// peer, with a full fence between its store and its look at the peer's flag (3cc04f7e6, the lost
/// wake-up).
class Nx2RenderFollower {
public:
    static constexpr std::chrono::nanoseconds DefaultSpin = std::chrono::microseconds{30};
    /// EDEN_NX2_PORT_FOLLOWER_FAST: GPURender polls 4 us and the ring holds 4 MiB by default.
    static constexpr std::chrono::nanoseconds DefaultRenderSpin = std::chrono::microseconds{4};
    static constexpr size_t DefaultBytes = size_t{1} << 20;
    static constexpr size_t FastBytes = size_t{4} << 20;
    /// Phase 14's ring: the deeper pipeline needs room for the packets of a longer render lead.
    static constexpr size_t Phase14Bytes = size_t{8} << 20;
    static constexpr size_t Align = 16;

    enum class Kind : u8 { Pad, Packet, Lent, Stop, Wake };

    struct alignas(Align) Header {
        u32 bytes;
        Kind kind;
        u64 number;
        u64 position;
        void (*play)(void*);
    };

    /// A packet's size with a payload of "payload" bytes: whole headers, so a pad at the ring's
    /// end always has room for its own header.
    static constexpr size_t PacketBytes(size_t payload) {
        return (sizeof(Header) + payload + sizeof(Header) - 1) / sizeof(Header) * sizeof(Header);
    }

    /// With "ahead" E may post while earlier packets are unplayed; without it a post first waits
    /// for the packet before it, as the single slot did. "masked_" takes the ported ring
    /// (f572458330): a power-of-two slot table, indexed with masks. It defaults to
    /// EDEN_NX2_PORT_PERF_GPU, read when the follower is built.
    explicit Nx2RenderFollower(std::chrono::nanoseconds spin_ = DefaultSpin, bool ahead_ = false,
                               size_t bytes = DefaultBytes,
                               bool masked_ = VideoCore::PortSwitches::PerfGpu(),
                               std::chrono::nanoseconds render_spin_ = std::chrono::nanoseconds{0})
        : capacity{bytes}, capacity_mask{bytes - 1},
          slots{masked_ ? std::bit_ceil(bytes / sizeof(Header) + 1) : bytes / sizeof(Header) + 1},
          slot_mask{slots - 1}, masked{masked_}, engine_spin{spin_},
          render_spin{render_spin_.count() > 0 ? render_spin_ : spin_}, ahead{ahead_},
          follower_fast{VideoCore::PortSwitches::FollowerFast()},
          follower_freed{VideoCore::PortSwitches::FollowerFreed()},
          ring{std::make_unique<Block[]>(bytes / Align)},
          positions{std::make_unique<u64[]>(slots)}, trace_on{TraceFromEnv()} {
        ASSERT(bytes % sizeof(Header) == 0 && bytes >= 2 * sizeof(Header));
        ASSERT(!masked || std::has_single_bit(bytes));
        if (trace_on.load(std::memory_order_relaxed)) {
            StartTraceWatch();
        }
    }

    ~Nx2RenderFollower() {
        StopTraceWatch();
    }

    // Diagnostics: EDEN_NX2_FOLLOWER_TRACE=1 logs one line per second per parked side, naming the
    // condition the side waits on (issue #61: the console hang names no wait). A test binds a sink
    // and reads the lines without the switch.

    using TraceSink = void (*)(void* user, const char* line);

    void SetTraceSink(TraceSink sink, void* user) noexcept {
        trace_sink = sink;
        trace_user = user;
        trace_on.store(sink != nullptr, std::memory_order_release);
        if (sink != nullptr) {
            StartTraceWatch();
        }
    }

    /// Whether a parked side logs. A sink alone turns the trace on, so a host test reads lines
    /// without the environment.
    [[nodiscard]] bool Tracing() const noexcept {
        return trace_on.load(std::memory_order_relaxed);
    }

    /// The back publishes the position of a lent call before it enters the lent wait (issue #61);
    /// the sink is the split's advance of its consumed count. A test binds one and reads the
    /// order without the split.
    using ConsumeSink = void (*)(void* user, u64 position);

    void SetConsumeSink(ConsumeSink sink, void* user) noexcept {
        consume_sink = sink;
        consume_user = user;
    }

    /// Where a packet in play sits: one id for the packet body, and one for each wait site of the
    /// packet-play path that a hung packet can be parked in (#61). The in-play line names it.
    enum class Site : u8 {
        None,              ///< No packet in play.
        PacketPlay,        ///< The packet's own play call, with no known wait.
        FlushWork,         ///< The draw's or dispatch's scheduler flush and its submit.
        TextureCacheLock,  ///< The texture cache's mutex.
        PipelineConfigure, ///< The graphics or compute pipeline's configure.
        DynamicState,      ///< The dynamic state's buffer cache binds.
        QueryCache,        ///< The query cache's segment and counter calls.
        SchedulerRecord,   ///< The scheduler's record of a command.
        DispatchPlay,      ///< The unlent dispatch body outside a known wait.
    };

    /// The id a trace line carries for a site: one fixed string per Site value. The profile line
    /// (EDEN_PROFILE) names its phases with the same strings, so a phase means the same thing in
    /// both lines.
    static const char* SiteName(Site site) noexcept {
        switch (site) {
        case Site::None:
            return "none";
        case Site::PacketPlay:
            return "packet-play";
        case Site::FlushWork:
            return "flush-work";
        case Site::TextureCacheLock:
            return "texture-cache-lock";
        case Site::PipelineConfigure:
            return "pipeline-configure";
        case Site::DynamicState:
            return "dynamic-state";
        case Site::QueryCache:
            return "query-cache";
        case Site::SchedulerRecord:
            return "scheduler-record";
        case Site::DispatchPlay:
            return "dispatch-play";
        }
        return "none";
    }

    /// GPURender, while it plays a packet: publishes the point the packet sits at, keyed to the
    /// packet in play so the watcher drops a note that belongs to another packet. The note is a
    /// relaxed store, released by the key, and there is none with the trace off, so a run without
    /// the switch is unchanged.
    void NoteRenderSite(Site site) noexcept {
        if (Tracing()) {
            // GPURender stores render_at itself, so its own relaxed read is the packet in play.
            const u64 packet = render_at.load(std::memory_order_relaxed);
            render_site.store(site, std::memory_order_relaxed);
            render_site_packet.store(packet, std::memory_order_release);
        }
    }

    // E's side.

    [[nodiscard]] bool Pending() const {
        return pushed != played.load(std::memory_order_acquire);
    }

    /// Waits until R played every packet. Returns whether E parked.
    bool Wait() {
        return EngineWait([&] { return played.load(std::memory_order_acquire) == pushed; },
                          "played", pushed) == Waited::Parked;
    }

    /// Posts a packet for the ring position "position": R calls it once, then destroys it.
    /// Returns whether E had to wait for room or for the packet before it.
    template <typename Packet>
    bool Post(u64 position, Packet&& packet) {
        using T = std::remove_cvref_t<Packet>;
        static_assert(alignof(T) <= Align);
        constexpr u32 bytes = static_cast<u32>(PacketBytes(sizeof(T)));
        std::byte* at;
        const bool waited = Reserve(bytes, at);
        ::new (static_cast<void*>(at + sizeof(Header))) T(std::forward<Packet>(packet));
        Commit(at, bytes, Kind::Packet, &PlayPacket<T>, position);
        return waited;
    }

    /// Constructs a packet in-place in the ring buffer (avoiding stack-to-ring move copies of
    /// inline small_vector payloads), populates it via `init(Packet&)`, then commits it.
    template <typename Packet, typename Init>
    bool Emplace(u64 position, Init&& init) {
        static_assert(alignof(Packet) <= Align);
        constexpr u32 bytes = static_cast<u32>(PacketBytes(sizeof(Packet)));
        std::byte* at;
        const bool waited = Reserve(bytes, at);
        // Default-initialize (not value-initialize) so user-defined Packet() leaves inline
        // small_vector storage untouched instead of zeroing >1 KiB per draw.
        Packet* const slot = ::new (static_cast<void*>(at + sizeof(Header))) Packet;
        try {
            init(*slot);
        } catch (...) {
            std::destroy_at(slot);
            throw;
        }
        Commit(at, bytes, Kind::Packet, &PlayPacket<Packet>, position);
        return waited;
    }

    /// Runs call(argument) on R once R played every earlier packet, E waiting meanwhile. An
    /// exception the call throws is rethrown here. Returns whether E parked.
    bool Lend(u64 position, void (*call)(void*), void* argument) {
        constexpr u32 bytes = static_cast<u32>(PacketBytes(sizeof(void*)));
        std::byte* at;
        Reserve(bytes, at);
        std::memcpy(at + sizeof(Header), &argument, sizeof(argument));
        Commit(at, bytes, Kind::Lent, call, position);
        // Issue #61, rule (c): the back consumes the lent position before it enters the wait, so
        // the split's consumer can advance while this side is parked.
        if (consume_sink != nullptr) {
            consume_sink(consume_user, position);
        }
        const u64 number = pushed;
        const bool parked = EngineWait([&] {
                                return played.load(std::memory_order_acquire) >= number;
                            },
                            "lent", number) == Waited::Parked;
        if (lent_error) {
            std::rethrow_exception(std::exchange(lent_error, nullptr));
        }
        return parked;
    }

    /// Runs call(a copy of the `bytes` at `argument`) on R at its place in the stream, and does
    /// not wait for it (issue #61, rule (d)): the packet owns the argument, so the back's frame
    /// can end before R plays the call. The call always posts; the result is `waited_for_room`,
    /// whether E had to wait for room to post it, never whether it posted. The copy starts at an
    /// 8-byte-aligned offset, so `argument` needs no alignment above 8.
    [[nodiscard]] bool PostCall(u64 position, void (*call)(void*), const void* argument,
                                size_t bytes) {
        constexpr u32 call_bytes = static_cast<u32>(sizeof(void (*)(void*)));
        const u32 copy = static_cast<u32>((bytes + sizeof(u64) - 1) / sizeof(u64) * sizeof(u64));
        const u32 total = static_cast<u32>(PacketBytes(call_bytes + copy));
        std::byte* at;
        const bool waited_for_room = Reserve(total, at);
        std::memcpy(at + sizeof(Header), &call, sizeof(call));
        if (bytes != 0) {
            std::memcpy(at + sizeof(Header) + call_bytes, argument, bytes);
        }
        Commit(at, total, Kind::Packet, &PlayCall, position);
        return waited_for_room;
    }

    /// The last packet: PlayNext returns Kind::Stop for it. It holds no position (Floor).
    void Stop() {
        constexpr u32 bytes = static_cast<u32>(sizeof(Header));
        std::byte* at;
        Reserve(bytes, at);
        Commit(at, bytes, Kind::Stop, nullptr, ~u64{0});
    }

    /// Binds external wake atomics that outlive Stop() so any thread can wake GPURender safely.
    void BindRenderWake(std::atomic<u32>* wake_var, std::atomic<bool>* sleep_var) noexcept {
        r_wake_ptr = wake_var != nullptr ? wake_var : &r_wake;
        r_sleeping_ptr = sleep_var != nullptr ? sleep_var : &r_sleeping;
    }

    // R's side.

    /// Takes the next packet (waiting for one), plays it and retires it. Returns its kind.
    Kind PlayNext(std::atomic<bool>* wake_flag = nullptr, void (*before_sleep)(void*) = nullptr,
                  void* before_sleep_arg = nullptr) {
        for (;;) {
            if (wake_flag != nullptr && wake_flag->load(std::memory_order_acquire)) [[unlikely]] {
                return Kind::Wake;
            }
            if (sent.load(std::memory_order_acquire) == read_at) {
                if (RenderWait(wake_flag, before_sleep, before_sleep_arg)) {
                    return Kind::Wake;
                }
                continue;
            }
            std::byte* const at = Base() + RingOffset(read_at);
            Header header;
            std::memcpy(&header, at, sizeof(header));
            if (header.kind == Kind::Pad) {
                read_at += header.bytes;
                if (follower_fast) {
                    freed.store(read_at, std::memory_order_seq_cst);
                } else {
                    freed.store(read_at, std::memory_order_release);
                }
                WakeEngine();
                continue;
            }
            out_of_order += header.number != played.load(std::memory_order_relaxed) + 1 ? 1 : 0;
            void* const payload = at + sizeof(Header);
            if (header.kind == Kind::Packet || header.kind == Kind::Lent) {
                // The packet the trace names while R runs it: a lent call that blocks is the
                // cycle a back line points at. With the trace on, its start and its kind go out
                // before render_at, with the start keyed to the packet number, so the watcher
                // pairs a start only with the packet it began.
                if (Tracing()) {
                    trace_start_ns.store(NowNs(), std::memory_order_relaxed);
                    trace_start_packet.store(header.number, std::memory_order_relaxed);
                    trace_read_at.store(read_at, std::memory_order_relaxed);
                    trace_kind.store(header.kind == Kind::Lent ? 1 : 0, std::memory_order_relaxed);
                    render_site.store(Site::PacketPlay, std::memory_order_relaxed);
                    render_site_packet.store(header.number, std::memory_order_relaxed);
                }
                render_at.store(header.number, std::memory_order_release);
                render_pos.store(header.position, std::memory_order_relaxed);
                SCOPE_EXIT {
                    render_at.store(0, std::memory_order_relaxed);
                    render_pos.store(0, std::memory_order_relaxed);
                    if (Tracing()) {
                        trace_start_packet.store(0, std::memory_order_relaxed);
                        trace_start_ns.store(0, std::memory_order_relaxed);
                        render_site.store(Site::None, std::memory_order_relaxed);
                        render_site_packet.store(0, std::memory_order_relaxed);
                    }
                };
                if (header.kind == Kind::Packet) {
                    header.play(payload);
                } else {
                    void* argument;
                    std::memcpy(&argument, payload, sizeof(argument));
                    ++lent;
                    try {
                        header.play(argument);
                    } catch (...) {
                        lent_error = std::current_exception();
                    }
                }
            }
            read_at += header.bytes;
            freed.store(read_at, std::memory_order_release);
            played.store(header.number, std::memory_order_seq_cst);
            WakeEngine();
            return header.kind;
        }
    }

    // Either side.

    /// The ring position of the oldest packet R has not finished, ~0 when it finished them all.
    [[nodiscard]] u64 Floor() const {
        const u64 done = played.load(std::memory_order_acquire);
        const u64 count = sent_packets.load(std::memory_order_acquire);
        return done < count ? positions[SlotOf(done + 1)] : ~u64{0};
    }

    // Counters: E's are read on E or once it stopped, R's on R or once it stopped.

    /// E: the number of the last packet posted.
    [[nodiscard]] u64 Pushed() const {
        return pushed;
    }
    /// Either side: the number of the last packet R finished.
    [[nodiscard]] u64 Played() const {
        return played.load(std::memory_order_acquire);
    }
    /// Either side: the number of the last packet E posted, read atomically.
    [[nodiscard]] u64 PushedCount() const {
        return sent_packets.load(std::memory_order_acquire);
    }

    [[nodiscard]] u64 MaxDepth() const {
        return max_depth;
    }
    [[nodiscard]] u64 RoomWaits() const {
        return room_waits;
    }
    [[nodiscard]] u64 Wraps() const {
        return wraps;
    }
    [[nodiscard]] u64 Lent() const {
        return lent;
    }
    /// Must be 0: packets R took with another number than the one after the last.
    [[nodiscard]] u64 OutOfOrder() const {
        return out_of_order;
    }
    /// The size of the position table.
    [[nodiscard]] size_t Slots() const noexcept {
        return slots;
    }

private:
    using Clock = std::chrono::steady_clock;
    /// The trace slice: one line per second while a side stays parked.
    static constexpr std::chrono::seconds TraceSlice{1};
    /// The in-play line: a packet still in play after the threshold logs, at most once a second
    /// per packet, so one stuck packet cannot flood the log. The watcher samples this often.
    static constexpr std::chrono::milliseconds TraceInPlayThreshold{250};
    static constexpr std::chrono::milliseconds TraceWatchPeriod{25};

    struct alignas(Align) Block {
        std::byte bytes[Align];
    };

    enum class Waited : u8 { No, Polled, Parked };

    template <typename T>
    static void PlayPacket(void* payload) {
        T* const packet = std::launder(static_cast<T*>(payload));
        SCOPE_EXIT {
            std::destroy_at(packet);
        };
        (*packet)();
    }

    /// A posted call's play: the function pointer in the packet, then the packet's copy of its
    /// argument at the 8-byte-aligned offset that follows it.
    static void PlayCall(void* payload) {
        void (*call)(void*);
        std::memcpy(&call, payload, sizeof(call));
        call(static_cast<std::byte*>(payload) + sizeof(call));
    }

    std::byte* Base() const {
        return ring[0].bytes;
    }

    // On the ported ring both counts are powers of two, so the mask gives the modulo's result
    // without the division. The behaviour change is the rounded slot count.
    size_t RingOffset(u64 index) const noexcept {
        return static_cast<size_t>(masked ? index & capacity_mask : index % capacity);
    }

    size_t SlotOf(u64 number) const noexcept {
        return static_cast<size_t>(masked ? number & slot_mask : number % slots);
    }

    /// E: room for a packet of "bytes" at the write position, after a pad when the tail is short.
    /// The caller may already have consumed the map entry end this packet plays (PostMapRaster
    /// does, before it posts), so a future bounded wait or bail-out here must not become a failure
    /// path: it would leave a consumed entry whose rasterizer half never plays.
    bool Reserve(u32 bytes, std::byte*& at) {
        ASSERT(bytes <= capacity);
        bool waited = false;
        const u64 offset = RingOffset(write);
        if (offset + bytes > capacity) {
            const u64 pad = capacity - offset;
            // EDEN_NX2_PORT_FOLLOWER_FREED (#156): the cached freed count skips the load while
            // the cached value says the ring has room, and reloads inside the wait otherwise.
            // Off, every reserve loads the freed count, as before.
            if (follower_freed) {
                if (write + pad - freed_cache > capacity) {
                    waited |= RoomWait(
                        [&] {
                            freed_cache = freed.load(std::memory_order_acquire);
                            return write + pad - freed_cache <= capacity;
                        },
                        "room-pad", write + pad);
                }
            } else {
                waited |= RoomWait(
                    [&] { return write + pad - freed.load(std::memory_order_acquire) <= capacity; },
                    "room-pad", write + pad);
            }
            const Header header{static_cast<u32>(pad), Kind::Pad, 0, 0, nullptr};
            std::memcpy(Base() + offset, &header, sizeof(header));
            write += pad;
            if (follower_fast) {
                sent.store(write, std::memory_order_seq_cst);
            } else {
                sent.store(write, std::memory_order_release);
            }
            WakeRender();
            ++wraps;
        }
        if (!ahead) {
            waited |= EngineWait([&] {
                          return played.load(std::memory_order_acquire) == pushed;
                      },
                          "previous", pushed) != Waited::No;
        }
        if (follower_freed) {
            if (write + bytes - freed_cache > capacity) [[unlikely]] {
                waited |= RoomWait(
                    [&] {
                        freed_cache = freed.load(std::memory_order_acquire);
                        return write + bytes - freed_cache <= capacity;
                    },
                    "room", write + bytes);
            }
        } else {
            waited |= RoomWait(
                [&] { return write + bytes - freed.load(std::memory_order_acquire) <= capacity; },
                "room", write + bytes);
        }
        at = Base() + RingOffset(write);
        return waited;
    }

    void Commit(std::byte* at, u32 bytes, Kind kind, void (*play)(void*), u64 position) {
        const u64 number = ++pushed;
        const Header header{bytes, kind, number, position, play};
        std::memcpy(at, &header, sizeof(header));
        positions[SlotOf(number)] = position;
        write += bytes;
        const u64 depth = number - played.load(std::memory_order_relaxed);
        max_depth = depth > max_depth ? depth : max_depth;
        // The position before the count: Floor reads it after an acquire of the count.
        sent_packets.store(number, std::memory_order_release);
        if (follower_fast) {
            sent.store(write, std::memory_order_seq_cst);
        } else {
            sent.store(write, std::memory_order_release);
        }
        WakeRender();
    }

    template <typename Ready>
    bool RoomWait(Ready&& ready, const char* what = nullptr, u64 target = 0) {
        const bool waited = EngineWait(ready, what, target) != Waited::No;
        room_waits += waited ? 1 : 0;
        return waited;
    }

    /// Parks E until "ready". With the trace on, every wait is a one-second slice that logs the
    /// line naming the condition; the trace never changes when the wait ends.
    template <typename Ready>
    Waited EngineWait(Ready&& ready, const char* what = nullptr, u64 target = 0) {
        if (ready()) {
            return Waited::No;
        }
        if (Poll(ready, engine_spin)) {
            return Waited::Polled;
        }
        e_waiting.store(true, std::memory_order_seq_cst);
        if (!Tracing()) {
            for (;;) {
                std::atomic_thread_fence(std::memory_order_seq_cst);
                const u32 seen = e_wake.load(std::memory_order_seq_cst);
                if (ready()) {
                    break;
                }
                e_wake.wait(seen, std::memory_order_seq_cst);
            }
        } else {
            // One-second slices, logged: the wait ends when "ready" holds, and the wake path
            // notifies under trace_mutex (NotifyTraceWaiters), so a notify is never missed.
            const auto start = Clock::now();
            auto next = start + TraceSlice;
            for (;;) {
                {
                    std::unique_lock lock{trace_mutex};
                    if (trace_cv.wait_for(lock, TraceSlice, ready)) {
                        break;
                    }
                }
                const auto now = Clock::now();
                if (now >= next) {
                    next = now + TraceSlice;
                    TraceLine("back", what != nullptr ? what : "ready", target, start);
                }
            }
        }
        e_waiting.store(false, std::memory_order_relaxed);
        return Waited::Parked;
    }

    bool RenderWait(std::atomic<bool>* wake_flag, void (*before_sleep)(void*),
                    void* before_sleep_arg) {
        const auto ready = [&] {
            return sent.load(std::memory_order_acquire) != read_at ||
                   (wake_flag != nullptr && wake_flag->load(std::memory_order_acquire));
        };
        if (Poll(ready, render_spin)) {
            return wake_flag != nullptr && wake_flag->load(std::memory_order_acquire) &&
                   sent.load(std::memory_order_acquire) == read_at;
        }
        if (before_sleep != nullptr) {
            before_sleep(before_sleep_arg);
        }
        r_sleeping_ptr->store(true, std::memory_order_seq_cst);
        if (!follower_fast) {
            std::atomic_thread_fence(std::memory_order_seq_cst);
        }
        const u32 seen = r_wake_ptr->load(std::memory_order_seq_cst);
        const bool is_ready = sent.load(std::memory_order_seq_cst) != read_at ||
                              (wake_flag != nullptr && wake_flag->load(std::memory_order_seq_cst));
        if (!is_ready) {
            if (Tracing()) {
                // A one-second slice names what R waits for: the back's line then points at the
                // packet it played, and the two together name the cycle.
                const auto start = Clock::now();
                auto next = start + TraceSlice;
                for (;;) {
                    {
                        std::unique_lock lock{trace_mutex};
                        if (trace_cv.wait_for(lock, TraceSlice, ready)) {
                            break;
                        }
                    }
                    const auto now = Clock::now();
                    if (now >= next) {
                        next = now + TraceSlice;
                        TraceLine("render", "packet", read_at, start);
                    }
                }
            } else {
                r_wake_ptr->wait(seen, std::memory_order_seq_cst);
            }
        }
        r_sleeping_ptr->store(false, std::memory_order_relaxed);
        return wake_flag != nullptr && wake_flag->load(std::memory_order_acquire) &&
               sent.load(std::memory_order_acquire) == read_at;
    }

    /// The traced waits sleep on trace_cv for a whole slice. The waker takes trace_mutex before
    /// the notify: the waiter asks its predicate under that mutex, so a notify can no longer land
    /// between the ask and the sleep and cost the waiter a full one-second slice per wait.
    void NotifyTraceWaiters() {
        { std::lock_guard lock{trace_mutex}; }
        trace_cv.notify_all();
    }

    void WakeRender() {
        if (!follower_fast) {
            std::atomic_thread_fence(std::memory_order_seq_cst);
        }
        if (r_sleeping_ptr->load(std::memory_order_seq_cst)) {
            r_wake_ptr->fetch_add(1, std::memory_order_seq_cst);
            r_wake_ptr->notify_one();
            if (trace_on.load(std::memory_order_relaxed)) {
                NotifyTraceWaiters();
            }
        }
    }

    void WakeEngine() {
        if (!follower_fast) {
            std::atomic_thread_fence(std::memory_order_seq_cst);
        }
        if (e_waiting.load(std::memory_order_seq_cst)) {
            e_wake.fetch_add(1, std::memory_order_seq_cst);
            e_wake.notify_one();
            if (trace_on.load(std::memory_order_relaxed)) {
                NotifyTraceWaiters();
            }
        }
    }

    /// EDEN_NX2_FOLLOWER_TRACE=1: read once, so a trace never changes a run's waits. Like every
    /// EDEN_NX2_RENDER_* switch, a value that starts with '0' turns it off.
    static bool TraceFromEnv() {
        static const bool on = [] {
            const char* const value = std::getenv("EDEN_NX2_FOLLOWER_TRACE");
            return value != nullptr && value[0] != '0';
        }();
        return on;
    }

    /// One line per second while a side is parked: the waited condition, then the ring's state
    /// when it was still false. Fields are fixed and never reordered.
    void TraceLine(const char* side, const char* what, u64 target, Clock::time_point start) const {
        char line[384];
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
        std::snprintf(line, sizeof(line),
                      "EDEN_NX2_FOLLOWER_TRACE side=%s wait=%s target=%llu played=%llu "
                      "pushed=%llu sent=%llu freed=%llu render_at=%llu render_pos=%llu ms=%lld",
                      side, what, static_cast<unsigned long long>(target),
                      static_cast<unsigned long long>(played.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(sent_packets.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(sent.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(freed.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(render_at.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(render_pos.load(std::memory_order_relaxed)),
                      static_cast<long long>(ms.count()));
        const TraceSink sink = trace_sink;
        if (sink != nullptr) {
            sink(trace_user, line);
        } else {
            std::fprintf(stderr, "%s\n", line);
        }
    }

    /// The trace's clock: nanoseconds of the steady clock, one base for every line.
    static u64 NowNs() noexcept {
        return static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
                .count());
    }

    /// One line for a packet that stays in play: its number, its kind, the site the play path last
    /// named for this packet, how long it has played, and the ring's counters. Fields are fixed and
    /// never reordered. The site is advisory: a note can land just after a sample, so it names the
    /// point the packet reaches next, never a point of a finished packet (the packet key drops a
    /// matched read that belongs to another packet).
    void TracePacketLine(u64 packet, u64 elapsed_ns, Site site) const {
        char line[448];
        std::snprintf(line, sizeof(line),
                      "EDEN_NX2_FOLLOWER_TRACE side=render wait=in-play packet=%llu kind=%s "
                      "site=%s elapsed_ms=%lld played=%llu pushed=%llu sent=%llu freed=%llu "
                      "render_pos=%llu read_at=%llu",
                      static_cast<unsigned long long>(packet),
                      trace_kind.load(std::memory_order_relaxed) != 0 ? "lent" : "packet",
                      SiteName(site),
                      static_cast<long long>(elapsed_ns / 1'000'000),
                      static_cast<unsigned long long>(played.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(sent_packets.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(sent.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(freed.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(render_pos.load(std::memory_order_relaxed)),
                      static_cast<unsigned long long>(trace_read_at.load(std::memory_order_relaxed)));
        const TraceSink sink = trace_sink;
        if (sink != nullptr) {
            sink(trace_user, line);
        } else {
            std::fprintf(stderr, "%s\n", line);
        }
    }

    /// Starts the in-play watcher once, unless teardown has begun. The stopping flag and the
    /// jthread sit under the same mutex, so a SetTraceSink that races the follower's teardown
    /// either starts the watcher before StopTraceWatch joins or not at all.
    void StartTraceWatch() noexcept {
        std::lock_guard lock{trace_watch_mutex};
        if (trace_watch_stopping) {
            return;
        }
        if (!trace_watch.joinable()) {
            try {
                trace_watch = std::jthread{[this](std::stop_token stop) { TraceWatchLoop(stop); }};
            } catch (...) {
            }
        }
    }

    /// Stops the watcher and keeps it stopped. The flag goes on under the mutex first, so no
    /// watcher starts after the join. The watcher takes no lock this function holds, so the join
    /// under the mutex cannot deadlock with it.
    void StopTraceWatch() noexcept {
        std::lock_guard lock{trace_watch_mutex};
        trace_watch_stopping = true;
        if (trace_watch.joinable()) {
            trace_watch.request_stop();
            trace_watch.join();
        }
    }

    /// Samples the packet in play. After the threshold it logs at most one line a second for the
    /// same packet; a new packet starts the rate limit over.
    void TraceWatchLoop(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::this_thread::sleep_for(TraceWatchPeriod);
            if (stop.stop_requested()) {
                break;
            }
            if (!Tracing()) {
                continue;
            }
            const u64 packet = render_at.load(std::memory_order_acquire);
            if (packet == 0) {
                continue;
            }
            // The start is keyed to the packet. A sample that reads the packet before its own
            // start is visible, or after the next packet's start replaced it, drops the read
            // instead of giving one packet another packet's elapsed time. The key is read first:
            // once render_at is acquired its packet's start is visible, so a stale start from an
            // earlier packet cannot pass the key.
            const u64 start_packet = trace_start_packet.load(std::memory_order_acquire);
            const u64 start_ns = trace_start_ns.load(std::memory_order_acquire);
            if (start_packet != packet || start_ns == 0) {
                continue;
            }
            const u64 now_ns = NowNs();
            const u64 elapsed_ns = now_ns > start_ns ? now_ns - start_ns : 0;
            if (elapsed_ns < static_cast<u64>(TraceInPlayThreshold.count()) * 1'000'000) {
                continue;
            }
            if (trace_log_packet.load(std::memory_order_relaxed) == packet) {
                const u64 logged_ns = trace_log_ns.load(std::memory_order_relaxed);
                if (now_ns < logged_ns + static_cast<u64>(TraceSlice.count()) * 1'000'000'000) {
                    continue;
                }
            }
            trace_log_packet.store(packet, std::memory_order_relaxed);
            trace_log_ns.store(now_ns, std::memory_order_relaxed);
            // The site is read only when its key names this packet: a note from a finished packet
            // is dropped, so site= never names a point the packet in play is not at.
            Site site = Site::PacketPlay;
            if (render_site_packet.load(std::memory_order_acquire) == packet) {
                site = render_site.load(std::memory_order_acquire);
            }
            TracePacketLine(packet, elapsed_ns, site);
        }
    }

    static void Relax() {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        asm volatile("yield");
#else
        std::this_thread::yield();
#endif
    }

    /// Whether "ready" turned true within the spin.
    template <typename Ready>
    bool Poll(Ready&& ready, std::chrono::nanoseconds duration) const {
        if (duration.count() <= 0) {
            return ready();
        }
        const auto deadline = std::chrono::steady_clock::now() + duration;
        for (;;) {
            for (u32 i = 0; i < 64; ++i) {
                if (ready()) {
                    return true;
                }
                Relax();
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return ready();
            }
        }
    }

    const size_t capacity;
    const size_t capacity_mask;
    const size_t slots;
    const size_t slot_mask;
    /// The ported ring: masks for the ring offset and the slot, read only when this is set.
    const bool masked;
    const std::chrono::nanoseconds engine_spin;
    const std::chrono::nanoseconds render_spin;
    const bool ahead;
    const bool follower_fast;
    /// EDEN_NX2_PORT_FOLLOWER_FREED (#156): read once when the follower is built.
    const bool follower_freed;
    std::unique_ptr<Block[]> ring;
    /// The ring position of packet n at SlotOf(n): fewer than "slots" packets fit in the ring.
    std::unique_ptr<u64[]> positions;

    // E's side.
    alignas(128) u64 write{};
    /// EDEN_NX2_PORT_FOLLOWER_FREED (#156): the freed count last loaded by Reserve.
    u64 freed_cache{};
    u64 pushed{};
    u64 max_depth{};
    u64 room_waits{};
    u64 wraps{};
    std::atomic<u64> sent{};
    std::atomic<u64> sent_packets{};

    // R's side.
    alignas(128) u64 read_at{};
    u64 lent{};
    u64 out_of_order{};
    std::exception_ptr lent_error;
    std::atomic<u64> freed{};
    std::atomic<u64> played{};

    alignas(128) std::atomic<u32> r_wake{};
    std::atomic<bool> r_sleeping{};
    std::atomic<u32>* r_wake_ptr{&r_wake};
    std::atomic<bool>* r_sleeping_ptr{&r_sleeping};
    alignas(128) std::atomic<u32> e_wake{};
    std::atomic<bool> e_waiting{};

    /// The trace's view of R: the packet it plays now, 0 while none.
    std::atomic<u64> render_at{};
    std::atomic<u64> render_pos{};
    /// The trace's view of the packet in play, published before render_at: its start (keyed to
    /// trace_start_packet, so a sample pairs a start only with the packet it began), its ring read
    /// position, whether it is a lent call, and the site the play path last named (keyed to
    /// render_site_packet, so a sample drops a note of another packet).
    std::atomic<u64> trace_start_ns{};
    std::atomic<u64> trace_start_packet{};
    std::atomic<u64> trace_read_at{};
    std::atomic<u32> trace_kind{};
    std::atomic<Site> render_site{};
    std::atomic<u64> render_site_packet{};
    /// The in-play line's rate limit: the packet it last named and the time it did.
    std::atomic<u64> trace_log_packet{};
    std::atomic<u64> trace_log_ns{};
    TraceSink trace_sink{};
    void* trace_user{};
    ConsumeSink consume_sink{};
    void* consume_user{};
    /// With the trace on a parked side waits on this condition variable in one-second slices, so
    /// it can name its wait; the wake stores still happen first. Off, neither side touches it.
    std::atomic<bool> trace_on{};
    std::mutex trace_mutex;
    std::condition_variable trace_cv;
    /// With the trace on, one watcher samples the packet in play and names a packet that stays
    /// there. Off, it is never started. Declared last so it stops before the atomics it reads.
    std::mutex trace_watch_mutex;
    /// Set under trace_watch_mutex when teardown begins: no watcher starts after that.
    bool trace_watch_stopping{};
    std::jthread trace_watch;
};

} // namespace VideoCommon
