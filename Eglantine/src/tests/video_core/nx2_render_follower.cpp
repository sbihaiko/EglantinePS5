// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <latch>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/nx2_render_follower.h"

namespace {

using VideoCommon::Nx2RenderFollower;

void PlayUntilStop(Nx2RenderFollower& follower) {
    while (follower.PlayNext() != Nx2RenderFollower::Kind::Stop) {
    }
}

/// Sets EDEN_NX2_PORT_PERF_GPU the way the process reads it at start, then reads it.
void SetPerfGpuEnv(const char* value) {
#ifdef _WIN32
    _putenv_s("EDEN_NX2_PORT_PERF_GPU", value != nullptr ? value : "");
#else
    if (value != nullptr) {
        setenv("EDEN_NX2_PORT_PERF_GPU", value, 1);
    } else {
        unsetenv("EDEN_NX2_PORT_PERF_GPU");
    }
#endif
    VideoCore::PortSwitches::ReadSwitch();
}

/// The trace the follower writes while a side stays parked: the sink runs on that side's thread.
struct TraceLog {
    std::mutex mutex;
    std::vector<std::string> lines;

    static void Sink(void* user, const char* line) {
        auto* const log = static_cast<TraceLog*>(user);
        std::lock_guard lock{log->mutex};
        log->lines.emplace_back(line);
    }

    [[nodiscard]] std::optional<std::string> Find(const std::string& needle) {
        std::lock_guard lock{mutex};
        for (const std::string& line : lines) {
            if (line.find(needle) != std::string::npos) {
                return line;
            }
        }
        return std::nullopt;
    }

    /// Every line holding "needle", in the order the sink wrote them.
    [[nodiscard]] std::vector<std::string> FindAll(const std::string& needle) {
        std::lock_guard lock{mutex};
        std::vector<std::string> found;
        for (const std::string& line : lines) {
            if (line.find(needle) != std::string::npos) {
                found.push_back(line);
            }
        }
        return found;
    }

    /// The elapsed_ms field of a line, -1 when the line has none.
    [[nodiscard]] static long long ElapsedMs(const std::string& line) {
        static const std::string key = "elapsed_ms=";
        const auto at = line.find(key);
        if (at == std::string::npos) {
            return -1;
        }
        return std::stoll(line.substr(at + key.size()));
    }

    /// Waits up to "timeout" for a line holding "needle"; empty when none came.
    std::string WaitFor(const std::string& needle, std::chrono::milliseconds timeout) {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            if (const auto line = Find(needle)) {
                return *line;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return {};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{20});
        }
    }
};

/// The consume advance a lent call publishes before it waits: the position it publishes, and the
/// follower's played and pushed counts at that moment (issue #61).
struct ConsumeLog {
    Nx2RenderFollower* follower;
    std::atomic<u64> position{};
    std::atomic<u64> played_at{};
    std::atomic<u64> pushed_at{};
    std::atomic<bool> fired{};
    std::atomic<bool> lent_ran{};

    static void Sink(void* user, u64 position) {
        auto& log = *static_cast<ConsumeLog*>(user);
        // Pushed() is E's own count and the sink runs on E's thread; Played() is atomic.
        log.played_at.store(log.follower->Played(), std::memory_order_relaxed);
        log.pushed_at.store(log.follower->Pushed(), std::memory_order_relaxed);
        log.position.store(position, std::memory_order_relaxed);
        log.fired.store(true, std::memory_order_release);
    }
};

/// A map's rasterizer half as the back posts it (#61): the ring position it plays at, and the sum
/// the render side records there.
struct HalfCall {
    std::atomic<u64>* played;
    u64 position;
};

void PlayHalf(void* argument) {
    auto& call = *static_cast<HalfCall*>(argument);
    call.played->fetch_add(call.position, std::memory_order_relaxed);
}

} // Anonymous namespace

TEST_CASE("Render follower keeps a dequeued packet pending until it plays",
          "[nx2_render_follower]") {
    Nx2RenderFollower follower;
    std::latch executing{1};
    std::latch release{1};
    std::vector<size_t> played;
    std::jthread render{[&] { PlayUntilStop(follower); }};
    const auto engine_id = std::this_thread::get_id();
    bool on_render = false;
    follower.Post(0, [&] {
        on_render = std::this_thread::get_id() != engine_id;
        executing.count_down();
        release.wait();
        played.push_back(0);
    });
    executing.wait();
    const bool pending_while_executing = follower.Pending();
    release.count_down();
    follower.Wait();
    const bool pending_after_wait = follower.Pending();
    for (size_t sequence = 1; sequence <= 256; ++sequence) {
        follower.Post(sequence, [&, sequence] { played.push_back(sequence); });
    }
    follower.Stop();
    render.join();

    REQUIRE(on_render);
    REQUIRE(pending_while_executing);
    REQUIRE_FALSE(pending_after_wait);
    REQUIRE(played.size() == 257);
    for (size_t sequence = 0; sequence < played.size(); ++sequence) {
        CHECK(played[sequence] == sequence);
    }
}

TEST_CASE("Render follower hands back-to-back packets over without parking while it polls",
          "[nx2_render_follower]") {
    Nx2RenderFollower follower{std::chrono::seconds{1}};
    std::vector<size_t> played;
    std::jthread render{[&] { PlayUntilStop(follower); }};
    size_t parked = 0;
    for (size_t sequence = 0; sequence < 4096; ++sequence) {
        follower.Post(sequence, [&, sequence] { played.push_back(sequence); });
        parked += follower.Wait() ? 1 : 0;
    }
    follower.Stop();
    render.join();

    CHECK(parked == 0);
    REQUIRE(played.size() == 4096);
    for (size_t sequence = 0; sequence < played.size(); ++sequence) {
        CHECK(played[sequence] == sequence);
    }
}

TEST_CASE("Render follower wakes a parked peer on both sides", "[nx2_render_follower]") {
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}};
    std::latch executing{1};
    std::latch release{1};
    size_t played = 0;
    std::jthread render{[&] { PlayUntilStop(follower); }};
    follower.Post(0, [&] {
        executing.count_down();
        release.wait();
        ++played;
    });
    executing.wait();
    std::jthread releaser{[&] {
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
        release.count_down();
    }};
    const bool parked = follower.Wait();
    for (size_t sequence = 0; sequence < 1024; ++sequence) {
        if (sequence % 64 == 0) {
            std::this_thread::sleep_for(std::chrono::microseconds{200});
        }
        follower.Post(sequence, [&] { ++played; });
        follower.Wait();
    }
    follower.Stop();
    render.join();

    CHECK(parked);
    CHECK(played == 1025);
}

TEST_CASE("Render follower ring keeps 10k mixed packets in order across wraps",
          "[nx2_render_follower]") {
    // A 4 KiB ring: the packets below wrap it hundreds of times, with many in flight at once.
    Nx2RenderFollower follower{std::chrono::microseconds{5}, true, 4096};
    std::vector<u64> played;
    played.reserve(10000);
    size_t alive = 0;
    size_t lends = 0;
    size_t lends_in_order = 0;
    struct Small {
        std::vector<u64>* out;
        u64 sequence;
        void operator()() const {
            out->push_back(sequence);
        }
    };
    struct Large {
        std::vector<u64>* out;
        size_t* alive;
        u64 sequence;
        std::array<u64, 40> words;
        std::unique_ptr<u64> owned;
        void operator()() const {
            bool intact = *owned == sequence;
            for (const u64 word : words) {
                intact = intact && word == sequence * 3;
            }
            out->push_back(intact ? sequence : ~u64{0});
            --*alive;
        }
    };
    std::jthread render{[&] { PlayUntilStop(follower); }};
    for (u64 sequence = 0; sequence < 10000; ++sequence) {
        switch (sequence % 7) {
        case 3: {
            Large large{&played, &alive, sequence, {}, std::make_unique<u64>(sequence)};
            large.words.fill(sequence * 3);
            ++alive;
            follower.Post(sequence, std::move(large));
            break;
        }
        case 6: {
            struct Probe {
                std::vector<u64>* out;
                u64 sequence;
                size_t* in_order;
            } probe{&played, sequence, &lends_in_order};
            follower.Lend(
                sequence,
                [](void* argument) {
                    auto& lent = *static_cast<Probe*>(argument);
                    *lent.in_order += lent.out->size() == lent.sequence ? 1 : 0;
                    lent.out->push_back(lent.sequence);
                },
                &probe);
            ++lends;
            break;
        }
        default:
            follower.Post(sequence, Small{&played, sequence});
            break;
        }
    }
    follower.Stop();
    render.join();

    REQUIRE(played.size() == 10000);
    for (u64 sequence = 0; sequence < played.size(); ++sequence) {
        CHECK(played[sequence] == sequence);
    }
    CHECK(alive == 0);
    CHECK(lends_in_order == lends);
    CHECK(follower.Lent() == lends);
    CHECK(follower.OutOfOrder() == 0);
    CHECK(follower.Wraps() > 100);
    CHECK(follower.MaxDepth() > 1);
}

TEST_CASE("Render follower takes the ported ring only with EDEN_NX2_PORT_PERF_GPU",
          "[nx2_render_follower]") {
    // 4096 / 32 + 1 = 129 base slots; the ported ring rounds them up to 256.
    REQUIRE(sizeof(Nx2RenderFollower::Header) == 32);
    SCOPE_EXIT {
        SetPerfGpuEnv(nullptr);
    };
    // GpuSplit::MaybeStart's call shape: spin, ahead, bytes.
    SetPerfGpuEnv(nullptr);
    Nx2RenderFollower off{std::chrono::nanoseconds{0}, true, 4096};
    CHECK(off.Slots() == 129);
    SetPerfGpuEnv("1");
    Nx2RenderFollower on{std::chrono::nanoseconds{0}, true, 4096};
    CHECK(on.Slots() == 256);

    // The ported ring serves packets across many wraps, with a pad at the tail.
    struct Small {
        std::vector<u64>* out;
        u64 sequence;
        void operator()() const {
            out->push_back(sequence);
        }
    };
    struct Large {
        std::vector<u64>* out;
        u64 sequence;
        std::array<u64, 40> words;
        void operator()() const {
            out->push_back(sequence);
        }
    };
    std::vector<u64> played;
    played.reserve(600);
    std::jthread render{[&] { PlayUntilStop(on); }};
    for (u64 sequence = 0; sequence < 600; ++sequence) {
        if (sequence % 5 == 2) {
            on.Post(sequence, Large{&played, sequence, {}});
        } else {
            on.Post(sequence, Small{&played, sequence});
        }
    }
    on.Stop();
    render.join();

    REQUIRE(played.size() == 600);
    for (u64 sequence = 0; sequence < played.size(); ++sequence) {
        CHECK(played[sequence] == sequence);
    }
    CHECK(on.OutOfOrder() == 0);
    CHECK(on.Wraps() > 0);
}

TEST_CASE("Render follower lends a call to GPURender and returns its result and exception",
          "[nx2_render_follower]") {
    Nx2RenderFollower follower;
    std::jthread render{[&] { PlayUntilStop(follower); }};
    struct Call {
        std::thread::id thread;
        int value;
    } call{{}, 1};
    follower.Lend(
        0,
        [](void* argument) {
            auto& lent = *static_cast<Call*>(argument);
            lent.thread = std::this_thread::get_id();
            lent.value *= 42;
        },
        &call);
    const bool pending_after = follower.Pending();
    bool thrown = false;
    try {
        follower.Lend(1, [](void*) { throw std::runtime_error{"lent"}; }, nullptr);
    } catch (const std::runtime_error&) {
        thrown = true;
    }
    const auto render_id = render.get_id();
    follower.Stop();
    render.join();

    CHECK(call.thread == render_id);
    CHECK(call.thread != std::this_thread::get_id());
    CHECK(call.value == 42);
    CHECK_FALSE(pending_after);
    CHECK(thrown);
}

TEST_CASE("Render follower consumes a lent map position before it waits for the packet",
          "[nx2_render_follower]") {
    // Issue #61: the back parked in the lent wait of a map call, and the front's drain never saw
    // the map's words consumed. The back consumes the outstanding position before it waits, so
    // the consumer advances while the back is parked. The wait is bounded, so the pre-fix back
    // fails here instead of hanging the test.
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}};
    ConsumeLog consume{&follower};
    follower.SetConsumeSink(&ConsumeLog::Sink, &consume);
    std::jthread back{[&] {
        follower.Lend(
            43218,
            [](void* argument) {
                static_cast<ConsumeLog*>(argument)->lent_ran.store(true,
                                                                   std::memory_order_release);
            },
            &consume);
    }};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!consume.fired.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    const bool consumed = consume.fired.load(std::memory_order_acquire);
    const u64 position = consume.position.load(std::memory_order_relaxed);
    const u64 played_at = consume.played_at.load(std::memory_order_relaxed);
    const u64 pushed_at = consume.pushed_at.load(std::memory_order_relaxed);
    std::jthread render{[&] { PlayUntilStop(follower); }};
    back.join();
    follower.Stop();
    render.join();

    REQUIRE(consumed);
    CHECK(position == 43218);
    CHECK(consume.lent_ran.load(std::memory_order_relaxed));
    // The consume comes first: GPURender had not played the lent packet when the sink ran.
    CHECK(played_at < pushed_at);
}

TEST_CASE("Render follower posts a map's call and goes on while the render is in play",
          "[nx2_render_follower]") {
    // Issue #61: the trace caught the back parked in map A's lent rasterizer half [46283,46286)
    // while GPURender held packet 3064 (position 46255). The front's 5 units at [46286,46291) and
    // map B [46291,46294) stayed unread, so the drain of 46294 stayed 8 units short. The back
    // posts the half instead, and the packet owns the argument, so the back reaches map B's end
    // while the render still holds its packet. The wait is bounded: a waiting back fails here.
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}, true};
    std::latch executing{1};
    std::latch release{1};
    std::atomic<u64> halves{};
    std::atomic<bool> back_done{};
    std::jthread render{[&] { PlayUntilStop(follower); }};
    follower.Post(46255, [&] {
        executing.count_down();
        release.wait();
    });
    executing.wait();
    std::jthread back{[&] {
        for (const u64 position : {u64{46286}, u64{46294}}) {
            HalfCall call{&halves, position};
            // The call always posts; the wait for room is not what this case measures.
            (void)follower.PostCall(position, &PlayHalf, &call, sizeof(call));
            // The packet owns its copy: this store reaches no play.
            call.position = 0;
        }
        back_done.store(true, std::memory_order_release);
    }};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!back_done.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    const bool reached_map_end = back_done.load(std::memory_order_acquire);
    const u64 played_while_in_play = follower.Played();
    const u64 halves_while_in_play = halves.load(std::memory_order_relaxed);
    release.count_down();
    back.join();
    follower.Stop();
    render.join();

    REQUIRE(reached_map_end);
    CHECK(played_while_in_play == 0);
    CHECK(halves_while_in_play == 0);
    CHECK(halves.load(std::memory_order_relaxed) == 46286 + 46294);
    CHECK(follower.Lent() == 0);
}

TEST_CASE("Render follower floor is the oldest unplayed packet's position",
          "[nx2_render_follower]") {
    Nx2RenderFollower follower{Nx2RenderFollower::DefaultSpin, true};
    std::latch executing{1};
    std::latch release{1};
    const u64 empty_floor = follower.Floor();
    std::jthread render{[&] { PlayUntilStop(follower); }};
    follower.Post(100, [&] {
        executing.count_down();
        release.wait();
    });
    follower.Post(200, [] {});
    executing.wait();
    const u64 blocked_floor = follower.Floor();
    release.count_down();
    follower.Wait();
    const u64 played_floor = follower.Floor();
    follower.Stop();
    render.join();

    CHECK(empty_floor == ~u64{0});
    CHECK(blocked_floor == 100);
    CHECK(played_floor == ~u64{0});
}

TEST_CASE("Render follower floor holds the packet in play after the ported slot table laps",
          "[nx2_render_follower]") {
    // 4096 bytes: 256 ported slots. 300 played packets lap the table, so a stale slot would
    // hold an earlier packet's position.
    Nx2RenderFollower follower{Nx2RenderFollower::DefaultSpin, true, 4096, true};
    REQUIRE(follower.Slots() == 256);
    std::jthread render{[&] { PlayUntilStop(follower); }};
    for (u64 sequence = 0; sequence < 300; ++sequence) {
        follower.Post(sequence, [] {});
    }
    follower.Wait();
    std::latch executing{1};
    std::latch release{1};
    follower.Post(1000, [&] {
        executing.count_down();
        release.wait();
    });
    for (u64 sequence = 0; sequence < 40; ++sequence) {
        follower.Post(2000 + sequence, [] {});
    }
    executing.wait();
    const u64 held_floor = follower.Floor();
    release.count_down();
    follower.Wait();
    const u64 drained_floor = follower.Floor();
    follower.Stop();
    render.join();

    CHECK(held_floor == 1000);
    CHECK(drained_floor == ~u64{0});
    CHECK(follower.OutOfOrder() == 0);
}

TEST_CASE("Render follower traces the back's parked wait for a played packet",
          "[nx2_render_follower]") {
    // A console hang left the GPU threads silent and named no wait (#61): a parked side logs the
    // condition it waits on once a second, and the line carries the ring's state.
    TraceLog log;
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}};
    follower.SetTraceSink(&TraceLog::Sink, &log);
    bool parked = false;
    std::jthread engine{[&] {
        follower.Post(0, [] {});
        parked = follower.Wait();
    }};
    const std::string line = log.WaitFor("side=back wait=played", std::chrono::seconds{3});
    std::jthread render{[&] { PlayUntilStop(follower); }};
    engine.join();
    follower.Stop();
    render.join();

    REQUIRE_FALSE(line.empty());
    CHECK(line.find("target=1") != std::string::npos);
    CHECK(line.find("played=0") != std::string::npos);
    CHECK(line.find("pushed=1") != std::string::npos);
    CHECK(parked);
}

TEST_CASE("Render follower traces the render side's parked wait for a packet",
          "[nx2_render_follower]") {
    TraceLog log;
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}};
    follower.SetTraceSink(&TraceLog::Sink, &log);
    std::jthread render{[&] { PlayUntilStop(follower); }};
    const std::string line = log.WaitFor("side=render wait=packet", std::chrono::seconds{3});
    follower.Post(0, [] {});
    follower.Stop();
    render.join();

    REQUIRE_FALSE(line.empty());
    CHECK(line.find("target=0") != std::string::npos);
    CHECK(line.find("sent=0") != std::string::npos);
}

TEST_CASE("Render follower traces the back's parked wait for a lent call",
          "[nx2_render_follower]") {
    TraceLog log;
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}};
    follower.SetTraceSink(&TraceLog::Sink, &log);
    bool lent_ran = false;
    std::jthread engine{[&] {
        follower.Lend(
            0, [](void* argument) { *static_cast<bool*>(argument) = true; }, &lent_ran);
    }};
    const std::string line = log.WaitFor("side=back wait=lent", std::chrono::seconds{3});
    std::jthread render{[&] { PlayUntilStop(follower); }};
    engine.join();
    follower.Stop();
    render.join();

    REQUIRE_FALSE(line.empty());
    CHECK(line.find("target=1") != std::string::npos);
    CHECK(lent_ran);
}

TEST_CASE("Render follower traces a packet that stays in play past the threshold",
          "[nx2_render_follower]") {
    // A console hang left GPURender inside one packet, and no line named what it waited for (#61):
    // a packet still in play after the threshold logs one line a second, naming the site the play
    // path published for that packet. The rate limit is per packet, so a second stuck packet logs
    // again.
    TraceLog log;
    // Ahead, so the test posts the second packet while the first is still in play.
    Nx2RenderFollower follower{std::chrono::nanoseconds{0}, true};
    follower.SetTraceSink(&TraceLog::Sink, &log);
    std::latch executing{1};
    std::latch release{1};
    std::jthread render{[&] { PlayUntilStop(follower); }};
    follower.Post(0, [&] {
        follower.NoteRenderSite(Nx2RenderFollower::Site::TextureCacheLock);
        executing.count_down();
        release.wait();
    });
    executing.wait();
    const std::string line =
        log.WaitFor("side=render wait=in-play", std::chrono::milliseconds{3000});
    REQUIRE_FALSE(line.empty());
    CHECK(line.find("packet=1") != std::string::npos);
    CHECK(line.find("kind=packet") != std::string::npos);
    CHECK(line.find("site=texture-cache-lock") != std::string::npos);
    CHECK(line.find("elapsed_ms=") != std::string::npos);

    // At most one line for the same packet within one second: hold packet 1 past the threshold
    // and past one slice, then name every line it produced. Two lines are allowed only when the
    // second is a slice after the first; a third line would mean the rate limit leaked.
    std::this_thread::sleep_for(std::chrono::milliseconds{1300});
    const std::vector<std::string> first_packet =
        log.FindAll("side=render wait=in-play packet=1 ");
    REQUIRE(first_packet.size() >= 1);
    CHECK(first_packet.size() <= 2);
    if (first_packet.size() == 2) {
        CHECK(TraceLog::ElapsedMs(first_packet[1]) - TraceLog::ElapsedMs(first_packet[0]) >= 1000);
    }

    // A second packet that reaches the threshold emits again: its own rate limit starts over.
    std::latch executing2{1};
    std::latch release2{1};
    follower.Post(1, [&] {
        follower.NoteRenderSite(Nx2RenderFollower::Site::PipelineConfigure);
        executing2.count_down();
        release2.wait();
    });
    release.count_down();
    executing2.wait();
    const std::string second =
        log.WaitFor("side=render wait=in-play packet=2 ", std::chrono::milliseconds{3000});
    REQUIRE_FALSE(second.empty());
    CHECK(second.find("site=pipeline-configure") != std::string::npos);
    release2.count_down();
    follower.Stop();
    render.join();
}

TEST_CASE("Render follower keeps the trace off without its switch", "[nx2_render_follower]") {
    // EDEN_NX2_FOLLOWER_TRACE=1 is off unless the owner sets it: a test run keeps its defaults.
    if (std::getenv("EDEN_NX2_FOLLOWER_TRACE") != nullptr) {
        return;
    }
    Nx2RenderFollower follower;
    CHECK_FALSE(follower.Tracing());
}
