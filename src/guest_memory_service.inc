// SPDX-License-Identifier: GPL-3.0-or-later
// ---- The guest's memory as a service: shared until written (included by memory_pages.cpp) ----
//
// After Gregory Price's "A Compressed RAM Service" (Linux Plumbers 2026, mm/cram.c): memory that
// is read where it lies and promoted when it is written. There the device compresses; here the
// emulator is the device, and the two forms a processor can read without a fault are a slot that
// shares the block of zeroes and a slot that shares a block with another slot of the same bytes.
//
//   Zero    the slot shows the shared block of zeroes, read-only
//   Own     the slot has a block of its own, read-write
//   Shared  the slot shows a block it shares with other slots of the same bytes, read-only
//   Fine    the slot is 128 pages of 16 KiB, read-only: its pages of zeroes show the zero block, the
//           others a compact block that holds only them (a written slot with many pages of zeroes);
//           a write makes it whole again, and it waits longer each time before it may be Fine again
//
//   Packed  the slot has no block: its data is LZ4-compressed in the packed store, or in the swap store
//           on the console's storage ("Swap" below); any access unpacks it
//   Idle    the slot keeps its block but allows no access: the first access of any kind wakes it. How
//           the scanner learns which slots nothing reads or writes; only those are packed or swapped
//   Clean   the slot has its block back from the swap store, read-only, and the store still holds the
//           same bytes: giving the block up again costs no write to the storage. A write makes it Own
//
// A write to a Zero or Shared slot faults; HandleGuestWriteFault gives the slot a block of its
// own (zeroed, or a copy) and the write repeats. So memory is no longer taken when the guest's
// kernel hands pages out, only when they are written; a slot the guest's kernel clears or frees
// whole goes back to the zero block; and a scanner gives back slots that hold only zeroes and
// lets slots of the same bytes share one block. A slot is locked (bit 7 of its state) while it
// changes; a writer that faults on a locked slot waits for it.
//
// 64-bit games only: a 32-bit game's fastmem window aliases the backing, which takes it whole.

namespace {
enum : std::uint8_t { SlotZero = 0, SlotOwn = 1, SlotShared = 2, SlotFine = 3, SlotPacked = 4, SlotIdle = 5, SlotClean = 6, SlotLock = 0x80, SlotMask = 0x7f };
constexpr std::size_t FinePage = 16384, FinePages = SparseSlot / FinePage;
// A written slot becomes Fine with at least this many pages of zeroes (512 KiB given back).
constexpr std::size_t FineMinZeroPages = 32;
// A slot made whole again by a write waits 1, 2, 4 ... 1024 scan passes before it may be Fine again.
constexpr unsigned FineBackoffMax = 10;

// Duplicate sharing is off unless asked for (dev-settings cram_dedup=on): on the console it found a
// dozen 2 MiB pairs that were written apart within a minute, and with it on a large game held 20 FPS
// instead of 30 (the GPU worker waited for every fence, once a frame) where it held 30 without.
std::atomic<bool> service_requested{true}, scan_requested{true}, dedup_requested{false}, fine_requested{true};
std::atomic<SparseRange*> service_range{nullptr}; // the guest range the service runs for
std::atomic<SparseRange*> probe_range{nullptr};   // the self-test's range
std::atomic<int> service_state{0};                // 0 not tested, 1 works here, 2 does not
const char* service_refused = "";

struct Counters {
    std::atomic<std::uint64_t> faults{0}, promotions{0}, copies{0}, waits{0};
    std::atomic<std::uint64_t> returns_clear{0}, returns_free{0}, returns_scan{0}, dedup{0};
    std::atomic<std::uint64_t> reserve_used{0}, host_reserve_used{0}, failures{0}, passes{0}, scan_ns{0};
    std::atomic<std::uint64_t> fined{0}, unfined{0}, fine_failures{0};
};
Counters counters;

// ---- The 64-bit fastmem window's aliases (src/host_memory.cpp, Window64; backported from ProsperoEden) ----
// A window region (2 MiB) shows a slot's block from a JIT fault until the slot's block changes. Every
// change of a slot's block or protection (a promotion, a return, a scan's fence) first drops its
// aliases, under the slot's lock: a stale alias would reach memory the slot gave up. An entry is the
// window address, plus AliasReadOnly when it shows the block read-only, or AliasSmall when it shows
// 16 KiB pieces of it rather than the whole block.
constexpr unsigned AliasesPerSlot = 4;
constexpr std::uintptr_t AliasReadOnly = 1, AliasSmall = 2, AliasFlags = AliasReadOnly | AliasSmall;
std::atomic<std::uint64_t> aliases_made{0}, aliases_dropped{0}, aliases_refused{0};
// The window asked for a slot or a page at least once (EDEN_FASTMEM64=1): a slot in 64 KiB units
// then comes back whole at a touch, as the window can only show whole blocks ("Units" below).
std::atomic<bool> window_seen{false};
// The window region at `at` shows nothing again: a reservation straight over the mapping.
void VoidWindowRegion([[maybe_unused]] std::uintptr_t at) noexcept {
#ifdef PS5_NATIVE
    void* address = reinterpret_cast<void*>(at);
    if (sceKernelReserveVirtualRange(&address, SparseSlot, MAP_FIXED, SparseSlot) == 0 && address == reinterpret_cast<void*>(at))
        return;
    address = reinterpret_cast<void*>(at);
    if (munmap(address, SparseSlot) != 0 || sceKernelReserveVirtualRange(&address, SparseSlot, MAP_FIXED, SparseSlot) != 0 ||
        address != reinterpret_cast<void*>(at))
        std::abort(); // a window region left mapped would expose memory the slot gives up
#else
    if (mmap(reinterpret_cast<void*>(at), SparseSlot, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0) ==
        MAP_FAILED)
        std::abort();
#endif
}
// Slot locked.
void DropSlotAliases(SparseRange& range, std::size_t slot) noexcept {
    if (!range.guest || !range.aliases) return;
    for (unsigned i = 0; i < AliasesPerSlot; ++i)
        if (auto& alias = range.aliases[slot * AliasesPerSlot + i]) {
            VoidWindowRegion(alias & ~AliasFlags);
            alias = 0;
            aliases_dropped.fetch_add(1, std::memory_order_relaxed);
        }
}
void ResetCounters() noexcept {
    for (auto* counter : {&counters.faults, &counters.promotions, &counters.copies, &counters.waits,
                          &counters.returns_clear, &counters.returns_free, &counters.returns_scan, &counters.dedup,
                          &counters.reserve_used, &counters.host_reserve_used, &counters.failures, &counters.passes, &counters.scan_ns,
                          &counters.fined, &counters.unfined, &counters.fine_failures})
        counter->store(0, std::memory_order_relaxed);
}

// Freed pages cleared (GuestMemoryFreedPart, below).
std::atomic<std::uint64_t> freed_part_calls{0}, freed_part_bytes{0};
// Idle blocks RecoverMemory gave back (GiveBackIdleBlocks).
std::atomic<std::uint64_t> idle_given_back{0}, idle_give_back_calls{0};
// What the keeper had given back before an allocation failed (KeepFree).
std::atomic<std::uint64_t> keeper_calls{0}, keeper_bytes{0};

bool LockSlot(SparseRange& range, std::size_t slot, bool count_wait = false) noexcept {
    auto& state = range.state[slot];
    bool waited = false;
    for (;;) {
        std::uint8_t value = state.load(std::memory_order_relaxed);
        if (!(value & SlotLock) &&
            state.compare_exchange_weak(value, value | SlotLock, std::memory_order_acquire, std::memory_order_relaxed))
            break;
        waited = true;
        sched_yield();
    }
    if (waited && count_wait) counters.waits.fetch_add(1, std::memory_order_relaxed);
    return waited;
}
// The lock, if the slot is not locked now. For whoever holds pack_mutex: a fault handler keeps its
// slot locked while it waits for a block, and asks for pack_mutex meanwhile to have memory given
// back (WaitForBlock). Waiting for that slot here would hold both up until the handler gave up,
// 50 s later, with its access refused. A locked slot is in use: it is left for another time.
bool TryLockSlot(SparseRange& range, std::size_t slot) noexcept {
    auto& state = range.state[slot];
    std::uint8_t value = state.load(std::memory_order_relaxed);
    return !(value & SlotLock) &&
           state.compare_exchange_strong(value, value | SlotLock, std::memory_order_acquire, std::memory_order_relaxed);
}
std::size_t FineKept(SparseRange& range, std::size_t slot) noexcept {
    return range.fine[slot] & 0xff;
}
std::uint8_t SlotState(SparseRange& range, std::size_t slot) noexcept {
    return range.state[slot].load(std::memory_order_acquire) & SlotMask;
}
// ---- The memo (EDEN_SWAP_MEMO, default off): what the last look at a unit found ----
// A unit that may leave is given to zstd, hashed, and looked up in the swap store (UnitsOut). A slot
// that then stays (the budget or the store's room said no, the pool had no block, too little of it
// would go) is looked at again by the next request, and by the next: its units are still the same
// bytes, and the same work is done on them each time. The memo keeps, for a unit that is still
// where it was looked at and that nothing can have written since:
//   raw     zstd was asked and could not bring it under UnitPackMax (it is not asked again);
//   hashed  its content hash, in unit_memo_values (it is not hashed again);
//   found   the slot + 1 of the swap store that holds its bytes, in unit_memo_values (it is neither
//           hashed nor looked up and compared again). A slot the memo found or appended is held by a
//           page of this session, so EDEN_SWAP_REUSE never writes it again while the memo names it.
//           (The one exception is an entry of an earlier session, which a reuse since could name
//           wrongly: with EDEN_SWAP_REUSE the store drops every found entry at its start.)
// A unit of the memo is one of two things, and the memo is made only under the slot's lock:
//   - a unit of an Idle slot (no access at its address, no alias, its block mapped nowhere else).
//     Whatever lets the slot be written first takes the slot's lock and sets another state:
//     UnlockSlot forgets the slot's memo for every state but Idle and Packed.
//   - a unit of a slot in units that has its memory in a slab and is not mapped (idle). UnitBack
//     forgets the unit before it maps anything; UnitForget and ForgetPacked forget the slot.
// Forgetting is always safe (the unit is worked out again); a memo kept too long would not be.
struct UnitMemo {
    std::uint32_t raw = 0, hashed = 0, found = 0; // a bit for each unit of the slot
    // (EDEN_SWAP_MEMO_PACK) zstd packed the unit, to the size in unit_memo_values. Never with one
    // of the three above: a unit zstd packs is not hashed.
    std::uint32_t packs = 0;
};
UnitMemo* unit_memo = nullptr;                              // per slot (made with the packed table; the slot's lock)
[[maybe_unused]] std::uint64_t* unit_memo_values = nullptr; // per unit: its hash, or the store's slot + 1
std::size_t unit_memo_slots = 0;
void UnitMemoForget(std::size_t slot) noexcept {
    if (unit_memo != nullptr && slot < unit_memo_slots) unit_memo[slot] = {};
}
[[maybe_unused]] void UnitMemoForgetUnits(std::size_t slot, std::uint32_t bits) noexcept {
    if (unit_memo == nullptr || slot >= unit_memo_slots) return;
    unit_memo[slot].raw &= ~bits;
    unit_memo[slot].hashed &= ~bits;
    unit_memo[slot].found &= ~bits;
    unit_memo[slot].packs &= ~bits;
}
// Sets the state and lets the slot go.
void UnlockSlot(SparseRange& range, std::size_t slot, std::uint8_t to) noexcept {
    // (EDEN_SWAP_MEMO) Only an Idle slot and a Packed one keep what was found of their units: in
    // every other state the slot can be written, or has no units to look at.
    if (to != SlotIdle && to != SlotPacked) UnitMemoForget(slot);
    // Packed: no block. Idle and Clean: a block that may not be written yet (CommitSparsePage must
    // come through ServiceCommit).
    range.owned[slot].store(to != SlotZero && to != SlotPacked && to != SlotIdle && to != SlotClean, std::memory_order_release);
    range.state[slot].store(to, std::memory_order_release);
}
std::uintptr_t SlotAddress(SparseRange& range, std::size_t slot) noexcept {
    return range.begin.load(std::memory_order_relaxed) + slot * SparseSlot;
}

// ---- Blocks: the pool, a reserve for when the pool says no, and shared blocks' references ----
//
// The reserve is the guest's headroom in the pool, held as blocks of its own: 1 GiB that a game's
// writes take when the pool has no block left. It used to be 32 MiB here, plus 1 GiB that the
// graphics caches only counted as taken (headless/performance.cpp): that 1 GiB stayed in the pool,
// where Eden's heap, the driver and the caches themselves could take it, and where 2 MiB blocks
// could no longer be cut from what was left. Tears of the Kingdom's writes found no block four
// times with the pool's largest free block at 1 or 2 MiB. Held here, nothing else can take it or
// cut it up; the caches see the pool as it is, less what is not held yet, and evict as soon as a
// burst of writes has used half of it (performance.h ViewOfPool). It is topped up every 100 ms
// (ReserveKeeper) and given back with the guest's memory when the session ends.
constexpr std::size_t ReserveBlocks = 256;      // 512 MiB (diagnostic62 shared-pool test)
constexpr std::size_t ReserveAtStart = 16;      // taken as the service starts; the keeper takes the rest
std::int64_t reserve[ReserveBlocks];
bool PackEnabled() noexcept; // packing (below)
// The reserve kept, in blocks: EDEN_CRAM_RESERVE_MIB (up to 512), else 128 MiB while packing runs
// (packing gives blocks back when the pool is short; MKW used none of the 512 MiB), else 512 MiB.
// (EglantinePS5, e124268/77763f5) Read each time: a game's own default is set when it launches
// (headless/main.cpp), after the service has started for the first guest range.
std::size_t ReserveTarget() noexcept {
    const char* value = std::getenv("EDEN_CRAM_RESERVE_MIB");
    const std::size_t mib = value != nullptr ? std::strtoull(value, nullptr, 10) : PackEnabled() ? 128 : 512;
    return std::max<std::size_t>(1, std::min(ReserveBlocks, mib / (SparseSlot >> 20)));
}
std::atomic<std::size_t> reserve_count{0};
std::atomic_flag reserve_lock = ATOMIC_FLAG_INIT;
constexpr std::size_t SharedBlocks = 4096;
std::int64_t shared_block[SharedBlocks];
int shared_refs[SharedBlocks];
std::atomic_flag shared_lock = ATOMIC_FLAG_INIT;

void Spin(std::atomic_flag& flag) noexcept {
    while (flag.test_and_set(std::memory_order_acquire)) sched_yield();
}

// ---- Packed slots: an Own slot unwritten for a while, LZ4-compressed while the pool is short ----
// The slot maps the zero block with no access and its block goes back; the next access of any
// kind faults, and the fault handler gives it a block and unpacks it there (UnpackSlot). Packed
// data lives in the heap. A buffer the fault handler is done with is freed by the scanner (no
// free in a signal handler): it goes on a list through its first word.
struct PackedSlot {
    void* data = nullptr;       // in the packed store (memory); null when the data is in the swap store
    std::uint32_t size = 0;     // bytes in the packed store
    std::uint32_t swap = 0;     // not 0: the swap store has the slot's bytes (its units' slots are in swap_units)
    std::uint64_t hash = 0;     // swap store only: FullHash of the slot's 2 MiB, checked when read back
    bool units = false;         // the slot is in 64 KiB units ("Units"): data is its packed units' piece, and
                                // swap_units says where each unit is
};
std::atomic<PackedSlot*> packed_slots{nullptr}; // per slot of the guest's range, made by the scanner
// Diagnostic (EDEN_CRAM_PACK_KEEP=1): a packed slot keeps its block, and the unpack compares what it
// unpacked with it. A difference means the slot's data changed while it was packed (written through a
// mapping other than the slot's own). Saves no memory: for finding what packing breaks.
bool PackKeep() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_CRAM_PACK_KEEP");
        return value != nullptr && value[0] == '1';
    }();
    return on;
}
std::int64_t* pack_kept = nullptr; // per slot: the block a packed slot kept, -1 none
// Pages of each slot the GPU's caches hold (eden_guest_gpu_cached, from the core's device memory
// manager): such a slot is not packed. With packing, Mario Kart World's emulated GPU read impossible
// draw arguments (1.8-2.9 billion indices) and the GPU hung, only in sessions where the GPU thread
// itself touched packed slots; the slots' data came back intact, so what the GPU reads through its
// caches and their ordering must not meet a packed slot. That left MKW ~86 MiB to pack (it maps
// nearly all its memory for the GPU), and it still ran out; the impossible draws come without
// packing too. So such slots are packed by default; EDEN_CRAM_PACK_GPU=0 keeps them out.
std::atomic<std::atomic<std::int32_t>*> gpu_cached_table{nullptr};
std::size_t gpu_cached_slots = 0;
std::atomic<std::uint64_t> pack_gpu_skips{0}, pack_gpu_marked{0};
// Slots a GPU thread (the command reader "GPU", or "GPUBack") ever had to unpack: never packed again.
// The caches' count misses what the command reader reads (command lists, draw arguments), and one
// such unpack was enough for impossible draws.
std::atomic<std::uint8_t>* gpu_touched = nullptr;
// (EglantinePS5, 0db6014/5c4a499/ca5cc69/cde45a0.) Whether the slot must keep its access: it holds
// pages DeviceMemoryManager maps for the GPU, which never go no-access or unmapped (Idle, packed,
// in units): a GPU read there is a GPU page fault and the PS5 ends the process with no signal.
// EDEN_CRAM_KEEP_GPU_MAPPED=0 lets them go like any other slot (Ocarina of Time sets it: its kills
// were later traced to the driver's trim, headless/main.cpp). EDEN_CRAM_PACK_GPU=0 also keeps the
// slots a GPU thread had to unpack (gpu_touched). Checked again under the slot's lock by whatever
// takes the access; eden_guest_gpu_cached takes the lock once before it reads the page.
bool GpuKeepsSlot(std::size_t slot) noexcept {
    static const bool pack_gpu = [] {
        const char* value = std::getenv("EDEN_CRAM_PACK_GPU");
        return value == nullptr || value[0] != '0';
    }();
    if (slot >= gpu_cached_slots) return false;
    if (auto* table = gpu_cached_table.load(std::memory_order_acquire);
        table != nullptr && table[slot].load(std::memory_order_acquire) > 0) {
        // (Read each time, like ReserveTarget: Ocarina of Time sets it when it launches.)
        // EDEN_CRAM_PACK_GPU=0 keeps them too, as it did before.
        const char* value = std::getenv("EDEN_CRAM_KEEP_GPU_MAPPED");
        if (!pack_gpu || value == nullptr || value[0] != '0') return true;
    }
    return !pack_gpu && gpu_touched != nullptr && gpu_touched[slot].load(std::memory_order_acquire) != 0;
}
// Diagnostic: which threads touched packed slots (unpacks by thread name, 16 names at most).
struct Unpacker {
    char name[24];
    std::atomic<std::uint32_t> count;
};
Unpacker unpackers[16];
std::atomic_flag unpackers_lock = ATOMIC_FLAG_INIT;
void CountUnpacker(std::size_t slot) noexcept;
std::atomic<std::uint64_t> pack_keep_compared{0}, pack_keep_differed{0};
std::atomic<std::uint64_t> packed_count{0}, packed_bytes{0}, packs{0}, unpacks{0}, pack_skips{0};

// The packed store: packed data lives in 2 MiB blocks of direct memory of its own, filled one after
// another, outside Eden's heap. Packing then takes no heap memory, so it can run where the heap
// itself found no memory (eden_memory_recover_try), and leaves no slack in the heap. A block whose
// data all went back is given back by the scanner (StoreReclaim). When the pool has no block for
// it, the slot being packed gives its own. Taken and filled under pack_mutex; StoreRelease (the
// fault handler) only counts.
constexpr std::size_t StoreBlock = SparseSlot, StoreBlocks = 2048; // up to 4 GiB of packed data
std::uintptr_t store_base = 0;
std::int64_t store_physical[StoreBlocks];
std::uint32_t store_used[StoreBlocks];
std::atomic<std::uint32_t> store_live[StoreBlocks];
std::size_t store_current = StoreBlocks;
std::atomic<std::size_t> store_held{0};

#ifdef PS5_NATIVE
// EDEN_UP_PACK_SPARE_BLOCKS=<n> (0 to 32, read once at start, default off): 2 MiB blocks kept for
// the packed store. StoreAlloc takes one only after the pool refuses a destination block, and
// the packed slot's source block replaces the spare it used. ServiceStop gives the bank back.
constexpr std::size_t PackSpareBlocks = 32;
std::int64_t pack_spares[PackSpareBlocks];
std::size_t pack_spares_held = 0;
std::size_t PackSpareGoal() noexcept {
    static const std::size_t goal = [] {
        const char* value = std::getenv("EDEN_UP_PACK_SPARE_BLOCKS");
        if (value == nullptr || value[0] == '\0') return std::size_t{0};
        char* end = nullptr;
        const unsigned long asked = std::strtoul(value, &end, 10);
        if (end == nullptr || *end != '\0') return std::size_t{0};
        return std::min<std::size_t>(static_cast<std::size_t>(asked), PackSpareBlocks);
    }();
    return goal;
}
void FillPackSpares() noexcept {
    const std::size_t goal = PackSpareGoal();
    while (pack_spares_held < goal) {
        std::int64_t block = -1;
        if (eden_direct_low(StoreBlock, StoreBlock, 12, &block) != 0) break;
        pack_spares[pack_spares_held++] = block;
    }
    if (goal != 0) {
        char line[128];
        const int length = std::snprintf(line, sizeof(line),
            "EDEN_UP_PACK_SPARE_BLOCKS target=%zu held=%zu block_bytes=%zu\n",
            goal, pack_spares_held, StoreBlock);
        if (length > 0) Report(line);
    }
}
void EmptyPackSpares() noexcept {
    while (pack_spares_held != 0) {
        const std::int64_t block = pack_spares[--pack_spares_held];
        if (sceKernelReleaseDirectMemory(block, StoreBlock) != 0) std::abort();
    }
}
bool StoreStart() noexcept {
    if (store_base != 0) return true;
    void* address = reinterpret_cast<void*>(cpu_mapping_hint);
    if (sceKernelReserveVirtualRange(&address, StoreBlock * StoreBlocks, 0, StoreBlock) != 0) return false;
    store_base = reinterpret_cast<std::uintptr_t>(address);
    for (std::size_t i = 0; i < StoreBlocks; ++i) store_physical[i] = -1;
    return true;
}
// Room for `size` bytes (pack_mutex held). *donate: a block the caller gives up if the pool has
// none (-1 afterwards when it was taken).
void* StoreAlloc(std::size_t size, std::int64_t* donate) noexcept {
    if (store_current < StoreBlocks && store_used[store_current] + size <= StoreBlock) {
        void* at = reinterpret_cast<void*>(store_base + store_current * StoreBlock + store_used[store_current]);
        store_used[store_current] += static_cast<std::uint32_t>(size);
        store_live[store_current].fetch_add(static_cast<std::uint32_t>(size), std::memory_order_relaxed);
        return at;
    }
    std::size_t index = 0;
    while (index < StoreBlocks && store_physical[index] >= 0) ++index;
    if (index == StoreBlocks) return nullptr;
    std::int64_t physical = -1;
    bool spare_taken = false;
    std::int64_t swapped_source = -1;
    if (eden_direct_low(StoreBlock, StoreBlock, 12, &physical) != 0) {
        if (pack_spares_held != 0) {
            physical = pack_spares[--pack_spares_held];
            spare_taken = true;
            if (donate != nullptr && *donate >= 0) {
                // The packed slot's source block replaces the spare it used.
                swapped_source = *donate;
                pack_spares[pack_spares_held++] = std::exchange(*donate, -1);
            }
        } else if (donate == nullptr || *donate < 0) {
            return nullptr;
        } else {
            physical = std::exchange(*donate, -1);
        }
    }
    if (!MapSlot(store_base + index * StoreBlock, PROT_READ | PROT_WRITE, physical)) {
        if (spare_taken) {
            if (swapped_source >= 0) {
                pack_spares[pack_spares_held - 1] = physical;
                *donate = swapped_source;
            } else if (donate != nullptr && *donate < 0) {
                *donate = physical;
            } else if (donate == nullptr) {
                pack_spares[pack_spares_held++] = physical;
            } else {
                (void)sceKernelReleaseDirectMemory(physical, StoreBlock);
            }
        } else if (donate != nullptr && *donate < 0) {
            *donate = physical;
        } else {
            (void)sceKernelReleaseDirectMemory(physical, StoreBlock);
        }
        return nullptr;
    }
    store_physical[index] = physical;
    store_used[index] = static_cast<std::uint32_t>(size);
    store_live[index].store(static_cast<std::uint32_t>(size), std::memory_order_relaxed);
    store_current = index;
    store_held.fetch_add(StoreBlock, std::memory_order_relaxed);
    return reinterpret_cast<void*>(store_base + index * StoreBlock);
}
// Blocks whose data all went back (pack_mutex held).
void StoreReclaim() noexcept {
    // Nothing before the store has started: its tables are not set up (zero is not "no block"),
    // and mapping at store_base 0 would land on the app's own code (the self-test's range goes
    // back through here at start).
    if (store_base == 0) return;
    for (std::size_t i = 0; i < StoreBlocks; ++i) {
        if (store_physical[i] < 0 || i == store_current || store_live[i].load(std::memory_order_acquire) != 0) continue;
        if (!MapSlot(store_base + i * StoreBlock, PROT_NONE, zero_block)) continue;
        if (sceKernelReleaseDirectMemory(store_physical[i], StoreBlock) != 0) std::abort();
        store_physical[i] = -1;
        store_held.fetch_sub(StoreBlock, std::memory_order_relaxed);
    }
}
#endif
std::uint64_t StoreMoved() noexcept; // what StoreCompact moved so far (below)
void StoreRelease(void* data, std::uint32_t size) noexcept {
    const std::size_t index = (reinterpret_cast<std::uintptr_t>(data) - store_base) / StoreBlock;
    store_live[index].fetch_sub(size, std::memory_order_release);
}
// ---- Swap: slots that do not pack, in a store on the console's storage ----
// The packed store gives back what LZ4 saves, and nothing for a slot that does not compress: the
// textures, models and sound a game keeps in its own memory once the GPU has its copy. At a Mario
// Kart World race load thousands of such slots were looked at and left (skips=3456) while the pool
// ran out. With a store on the console's storage behind the packed store such a slot's block goes
// back too.
//
// The store is PS5_Lichii's (mihawk, codeberg.org/mihawk/PS5_Lichii: Ps5SwapOpen and Ps5SwapOut in
// src/common/host_memory.cpp there), and it is used as it is there, because the storage's flash
// wears with every byte written and this store writes few:
//   - <cache>/swap/store.bin is slots of 64 KiB, index.bin the hashes of their contents in slot
//     order. A slot is found by its contents: 64 KiB that are to go are hashed, looked up, and
//     compared byte for byte with the slot the hash names. What the store holds already costs no
//     write.
//   - Both files stay between sessions. A game's own data, loaded as it was the last time, is found
//     there again in every later session.
//   - A slot is never written twice while the session that placed it runs, and the store only grows,
//     up to EDEN_SWAP_MIB (16 GiB). What a session writes is what the store grew by. (With
//     EDEN_SWAP_REUSE a full store writes a new unit into a slot an earlier session left and that no
//     page of this session holds: the store then neither grows nor rewrites a slot this session
//     found, and its format does not change.)
//   - Writes are kept under 8 GiB an hour, with 1 GiB to start (EDEN_SWAP_RATE_MIB_HOUR,
//     EDEN_SWAP_BURST_MIB), and the store leaves EDEN_SWAP_KEEP_FREE_MIB of the storage free.
// Three things are not as there. A store with less than a quarter of its size left starts over at
// the next launch, once a day at most (SwapStart), where Lichii's takes nothing new once it is
// full. Slots go to it when an allocation has failed, not before (PackPass has why). And the budget
// is twice Lichii's (SwapStart has why).
// A slot of the guest's memory is 2 MiB here, where a unit is 64 KiB there. It goes as 32 units,
// each found or appended on its own, and a unit of zeroes takes no slot of the store. The new units
// of a slot go in one write; with EDEN_SWAP_DATA_BATCH the bytes of several slots one call appends
// go in one write too, because the store only appends and they land side by side (SwapDataBatch).
// A request for memory after a failed allocation sends the slots nothing touches and that will not
// pack there (RecoverMemory); the scanner's pass can do so ahead of any, as Lichii's does (PackPass,
// EDEN_SWAP_PASS).
// A unit is found by its hash: the index that index.bin fills at the start names the slot, and only
// that slot is read and compared. With EDEN_SWAP_HASH_RESOLVE=1 the resolve happens before the read,
// so a hash the index does not name costs no read of store.bin and one it names costs one.
// Safe: a lookup compares bytes, so neither two contents with one hash nor an index that a power
// cut left ahead of its store can pass for a slot's data. A slot of the guest's memory is hashed
// whole when it goes and checked when it comes back (Lichii trusts the store there); data that does
// not come back as it was ends the session rather than reaching the game. A failed write leaves
// the slot as it was and ends swapping. No slot of the store is rewritten while a page of the
// session holds it: without EDEN_SWAP_REUSE no slot is rewritten at all, and with it only a slot
// that no page of this session holds (SwapReuseFind), which no fault handler reads. So a fault
// handler reads a slot without any lock against the one writer (the holder of pack_mutex).
// EDEN_SWAP=0 turns it off; it is off without storage access (no EDEN_SWAP_DIR).
constexpr std::size_t SwapUnit = 64 * 1024;                              // a slot of the store
constexpr std::size_t SwapUnits = SparseSlot / SwapUnit;                 // of them in a slot of the guest's memory
constexpr std::size_t SwapMaxSlots = (std::size_t{16} << 30) / SwapUnit; // the store: 16 GiB at most
constexpr std::size_t SwapTableSize = SwapMaxSlots * 2;                  // (a power of two)
constexpr std::uint32_t SwapZeroUnit = 0xFFFFFFFFu;                      // a unit of zeroes: no slot of the store
int swap_store_fd = -1, swap_index_fd = -1, swap_hits_fd = -1;
// EDEN_SWAP_LAST_HIT (default off, read when the store starts): last-hit.bin, next to index.bin,
// holds one uint32 per store slot: the number of the session that last found or appended the slot.
// It is metadata for the copy at launch; a lookup never reads it, so index.bin and store.bin keep
// Lichii's format and a store written by either side still opens in the other. 0 is a slot that no
// session with the switch on has found or appended yet.
bool swap_last_hit_on = false;
bool swap_hot_copy_on = false; // EDEN_SWAP_HOT_COPY (read when the store starts; SwapHotCopy)
bool swap_copy_report_on = false; // EDEN_SWAP_COPY_REPORT (read when the store starts): copy_bytes and copy_ms on the copy line
bool swap_hit_report_on = false;  // EDEN_SWAP_HIT_REPORT (read when the store starts): hash_hit_pct and store_growth_mib on the EDEN_SWAP line
std::uint32_t swap_session = 0;     // this session's number (1 at the first start; 0 when off)
std::uint32_t* swap_hits = nullptr; // one marker per store slot
std::atomic<std::uint64_t> swap_last_hit_writes{0}; // markers written this session
std::atomic<int> swap_state{0}; // 0 not started, 1 on, 2 off
// Whether this session's game may use the store (Settings > Performance > Swap file, or the game's
// own: eden_swap_session at each launch). Not allowed, the store is neither opened nor written, and
// the session is as one with the store off; the next game may use it again.
std::atomic<bool> swap_session_allowed{true};
// True when eden_swap_session(0) ended a store the game before had opened. The next game, allowed,
// forgets it: the store is then as one not started, so SwapStart opens it again (eden_swap_session).
std::atomic<bool> swap_session_refused{false};
// EDEN_NX2_PORT_PERF_COMMON=1 (the #3166 port, ticket #55): the per-game session gate above. The
// value is Eden::Nx2PerfCommon (src/nx2_perf_common.h), read once for the process and shared with
// the launcher and the settings store. Off, a session may always use the store, as before, and
// the report keeps its fields; EDEN_SWAP=0 still switches the store off for the whole run.
bool SwapSessionGateOn() noexcept {
    return ::Eden::Nx2PerfCommon();
}
// The store's slots (pack_mutex held: one writer).
std::uint32_t swap_count = 0, swap_carried = 0; // held now; left by earlier sessions
std::uint32_t swap_cap = 0, swap_limit = 0;     // most it may hold (EDEN_SWAP_MIB); and with the storage's free space as it is
std::uint32_t* swap_table = nullptr;                            // slot + 1 by content hash, open addressing
std::uint64_t* swap_hashes = nullptr;                           // each slot's content hash
// EDEN_SWAP_REUSE (default off, read when the store starts): a slot that an earlier session left and
// that no page of this session holds counts as free. When the store has no room for a new unit, the
// unit takes such a slot and the slot's bytes and hash are written again; store.bin and index.bin
// keep their format and their size. A slot kept only for content reuse therefore goes to the new
// unit before the store refuses it, and the content an earlier session left stays found until a
// reuse writes over its slot.
bool swap_reuse_on = false;
std::uint8_t* swap_held = nullptr;     // per store slot: 1 when this session found it (a page may hold it)
std::uint32_t swap_reuse_free = 0;     // the start line's free_slots: earlier slots no page holds
// Slots read back to be compared (SwapHeld): one, or the run after it once a second in a row is asked for.
std::uint8_t* swap_check = nullptr;
// A slot's new units, side by side for their one write (SwapOutSlot).
std::uint8_t* swap_gather = nullptr;
// EDEN_SWAP_DATA_BATCH: the data of the slots one call appends, side by side in store.bin, for its
// one write (SwapDataBatch, below). Made on the store's first use; null leaves each append its own.
// 8 MiB is one write's share: when the buffer fills in a call, it goes out and the call gathers
// more in it for the next write (the store only appends, so each run lands side by side).
constexpr std::size_t SwapBatchBytes = 8 << 20;                  // gathered at once: one write
constexpr std::uint32_t SwapBatchSlots = SwapBatchBytes / SwapUnit;
// (One append is one slot of the guest's memory at most, so an append always fits a run.)
static_assert(SwapUnits <= SwapBatchSlots, "the buffer holds at least one append");
std::uint8_t* swap_batch_gather = nullptr;
std::atomic<std::uint32_t> swap_data_first{0};  // the first store slot whose bytes are in the buffer
std::atomic<std::uint32_t> swap_data_slots{0};  // how many, side by side from swap_data_first
std::uint32_t swap_check_first = 0, swap_check_slots = 0, swap_check_last = 0xFFFFFFFFu;
// The budget (pack_mutex held).
std::int64_t swap_tokens = 0, swap_burst = 0, swap_rate = 0; // bytes; bytes a second
std::uint64_t swap_token_ns = 0, swap_keep_free = 0;
char swap_folder[448];
// (bytes appended this session; units appended, found in the store and of zeroes; 2 MiB slots read back)
std::atomic<std::uint64_t> swap_written{0}, swap_appended{0}, swap_found{0}, swap_zero_units{0}, swap_write_ns{0};
std::atomic<std::uint64_t> swap_appends{0}; // the writes those bytes went in (one for a slot's new units)
std::atomic<std::uint64_t> swap_reads{0}, swap_read_ns{0}, swap_read_max_ns{0};
// (slots of the guest's memory whose bytes the store has now, given up again without a write, dropped by a write)
std::atomic<std::uint64_t> swap_slots{0}, swap_reused{0}, swap_dirtied{0};
std::atomic<std::uint64_t> swap_denied_rate{0}, swap_full{0}, swap_missed{0};
// The EDEN_SWAP_TIME line (EDEN_SWAP_TIMERS=1): each stage's time and count, why each keeper call
// ended, and the longest wait for pack_mutex by a thread that is not the keeper.
std::atomic<std::uint64_t> swap_data_write_ns{0}, swap_data_writes{0}, swap_index_write_ns{0}, swap_index_writes{0};
// The store slots (64 KiB each) those data writes carried: data_write_ms per slot is
// data_write_ms / data_slots, which EDEN_SWAP_DATA_BATCH lowers for the same bytes. A failed write
// carries none of its slots to the storage, so data_slots counts only the slots of a successful
// write; data_slots_failed counts the others.
std::atomic<std::uint64_t> swap_data_slots_written{0};
std::atomic<std::uint64_t> swap_data_slots_failed{0};
std::atomic<std::uint64_t> swap_compress_hash_ns{0}, swap_compress_hashes{0};
// The hash's share of that stage, on its own: the stage's time less this is Zstd's.
std::atomic<std::uint64_t> swap_hash_stage_ns{0}, swap_hash_stage_count{0};
std::atomic<std::uint64_t> swap_compare_read_ns{0}, swap_compare_reads{0};
// EDEN_SWAP_HASH_RESOLVE: units the index named (one compare read at most) and units it did not
// (no read). Kept whether or not the timers are on.
std::atomic<std::uint64_t> swap_resolve_hits{0}, swap_resolve_absent{0};
// EDEN_SWAP_SECOND_HASH: units a verified slot matched on both hashes, with no compare read.
std::atomic<std::uint64_t> swap_second_hash_skips{0};
// The memo (EDEN_SWAP_MEMO): zstd calls, hashes and lookups it saved, and units whose memo did not
// agree with their bytes (EDEN_SWAP_MEMO=2 compares each one; with 1, only a unit of zeroes shows).
std::atomic<std::uint64_t> swap_memo_compress_skips{0}, swap_memo_hash_skips{0}, swap_memo_find_skips{0}, swap_memo_stale{0};
// (EDEN_SWAP_MEMO_PACK) Units whose zstd was put off because the memo had their packed size, and
// those of them that were packed after all because their slot or their units went.
std::atomic<std::uint64_t> swap_memo_pack_defers{0}, swap_memo_pack_late{0};
// The per-unit map (EDEN_SWAP_UNIT_MAP): units that went out again from the store slot the map
// remembered, with no compression call, hash, lookup or write (map_reused), units a guest wrote
// after the map recorded them (map_written), and places the map dropped because the store no longer
// held them (map_stale: the store started over or copied a slot to a new number, and the unit was
// worked out again). All three on the EDEN_SWAP_TIME line, counted whether or not the timers are
// on. They are session-monotonic, like the byte counters: nothing on the line resets them.
std::atomic<std::uint64_t> swap_map_reused{0}, swap_map_written{0}, swap_map_stale{0};
// The store's epoch (EDEN_SWAP_UNIT_MAP): a number that changes when the store's slot numbers stop
// meaning what they meant. Every map records the epoch it last saw; the service drops a map of
// another epoch (its places name bytes the store no longer holds there), and the pack works those
// units out again.
std::atomic<std::uint32_t> swap_map_epoch{0};
std::atomic<std::uint64_t> keeper_end_target{0}, keeper_end_budget{0}, keeper_end_waiter{0}, keeper_end_room{0};
std::atomic<std::uint64_t> keeper_end_none_idle{0}, keeper_end_yield{0};
// Requests for memory that ended early (RecoverMemory), counted with or without EDEN_SWAP_TIMERS.
// recover_deadline_cuts: the deadline (EDEN_RECOVER_DEADLINE_MS) passed with pack_mutex held, and
// no further slot was taken. recover_lock_cuts: the deadline passed while the call waited for
// pack_mutex. recover_try_timeouts: a call that never waits without end (the heap, a fault
// handler) tried the lock for its half second and did not get it.
std::atomic<std::uint64_t> recover_deadline_cuts{0}, recover_lock_cuts{0}, recover_try_timeouts{0};
// The EDEN_SWAP_TIME line's attribution (EDEN_SWAP_TIMERS): units the store path decided (found,
// appended or zero), fsync and write calls, and the burst refusals, since the last line. The frame
// maxima and the refusal counters are reset by that line; the byte counters only grow.
std::atomic<std::uint64_t> swap_hashed_units{0}, swap_fsyncs{0}, swap_write_calls{0};
std::atomic<std::uint64_t> swap_frame_pack_wait_max_ns{0}, swap_frame_fault_read_max_ns{0}, swap_frame_alloc_wait_max_ns{0};
std::atomic<std::uint64_t> swap_denied_interval{0}, swap_denied_bytes{0}, swap_denied_wait_ns{0};
std::atomic<std::uint64_t> swap_refused_since_ns{0}, swap_time_line_ns{0};
// EDEN_SWAP_INDEX_BATCH (default off, read when the store starts): the call that holds pack_mutex
// gathers the hashes of every slot it appends, and writes them to index.bin in one write when it
// lets the lock go, instead of one write for each slot. The data write of each slot still
// completes before the index write that names it. A crash between the data writes and the index
// write loses only those slots' index entries: SwapStart counts the slots index.bin names, so a
// slot with no entry there is never read, and the store stays consistent.
bool swap_index_batch_on = false;
// EDEN_SWAP_HASH_RESOLVE (default off, read when the store starts): a unit's hash is resolved in
// the index before store.bin is read. A hash the index does not name costs no read; one it names
// costs one read, and the bytes are compared before the slot is reused (SwapFind).
bool swap_hash_resolve_on = false;
// EDEN_SWAP_SECOND_HASH (default off, read when the store starts): a slot whose bytes the swap read
// back this session and matched keeps a second hash in RAM (swap_second, Eden::SwapVerify::SecondHash).
// A unit that matches such a slot on both hashes is equal to it with no compare read (SwapFind).
// Neither array is written to disk, and a slot appended this session is not verified until it is read.
bool swap_second_hash_on = false;
std::uint64_t* swap_second = nullptr; // each slot's second hash, made with the switch on
std::uint8_t* swap_verified = nullptr; // 1: the slot's bytes matched a unit this session
// The batch the call holds (SwapIndexBatch, below). All of it is pack_mutex held.
unsigned swap_batch_depth = 0;
bool swap_batch_pending = false;      // hashes from swap_batch_first on are not in index.bin yet
std::uint32_t swap_batch_first = 0;   // the first store slot whose index entry is still pending
bool SwapIndexBatchOpen() noexcept { return swap_batch_depth != 0; }
// EDEN_SWAP_DATA_BATCH (default off, read when the store starts): the call that holds pack_mutex
// gathers the bytes of every store slot it appends and writes them to store.bin in one pwrite when
// it lets the lock go, instead of one for each append. The store only appends, so those slots land
// side by side and one write carries them all: a write costs about 5 ms whatever its size. The
// data write still completes before the index write that names its slots (with this switch on the
// call's index entries wait for it even with EDEN_SWAP_INDEX_BATCH off), so the crash rule holds.
bool swap_data_batch_on = false;
unsigned swap_data_batch_depth = 0;   // (the call's outermost batch does the write)
bool swap_data_kept = false;          // a write failed: the buffer's slots stay there for readers
// EDEN_SWAP_PLAN (default off, read when the store starts): the swap-out of a slot's new units takes
// the victim, the offset and each unit's place from the pure planner (src/swap_plan.h). Those three
// are the plan the lock keeps; the planner itself makes no console call, reads no guest's memory
// and touches no store, so the host test tools/test_swap_plan.py checks it alone (issue #25).
// `swap_plan_slots`, `swap_plan_hits` and `swap_plan_new_units` are behind plan_slots, plan_hit_units
// and plan_new_units of the EDEN_SWAP_TIME line.
bool swap_plan_on = false;
std::atomic<std::uint64_t> swap_plan_slots{0}, swap_plan_hits{0}, swap_plan_new_units{0};
// EDEN_SWAP_VICTIM (default off, read when the store starts): the pack pass takes first the slots
// whose bytes the store holds (a hit writes no data), then the Idle rule's order, then the slots
// woken least (a refault count). hit_victims and cold_victims of the EDEN_SWAP_TIME line count the
// slots the pass packed with and without such a hit, per interval.
bool swap_victim_on = false;
std::atomic<std::uint64_t> swap_hit_victims{0}, swap_cold_victims{0};
// EDEN_SWAP_UNIT_MAP (default off, read when the store starts): the per-unit map ("Units";
// src/swap_unit_map.h). A unit that no guest write has reached since it went to the store goes out
// again from the store slot it is in, with no compression call, no hash, no lookup and no write. A
// write that reaches the unit before it goes out marks it, so the pack works it out as before.
bool swap_unit_map_on = false;
// Readers of the buffer (a fault handler: no lock) count themselves here while they copy a slot
// out; the writer waits for them before it writes over the buffer. Once an append has published a
// slot, no one writes that slot's bytes again: the writer appends after it.
std::atomic<unsigned> swap_batch_readers{0};
std::atomic<bool> swap_batch_writing{false};
bool SwapDataBatchOpen() noexcept { return swap_data_batch_depth != 0; }
// EDEN_SWAP_WRITER (default off, read when the store starts): the data write and the index write of
// a slot's append go to one writer thread, and the thread that needed the memory gives its slot up
// and goes back to its work instead of waiting for the storage. The block a slot gives up goes back
// only after both writes are done (AC 2), and the data write always comes first (AC 3). The writer
// takes the appends in the order they were published (Job::publish_seq), so an index entry never
// reaches index.bin before the data write of an earlier append; an append that writes its own index
// (the synchronous path, or a batch) waits below itself first (WaitBelow). The queue itself is
// src/swap_writer.h, checked on the host by tools/check-swap-writer.cpp.
constexpr std::size_t SwapWriterJobs = 4; // appends in flight at most (8 MiB of copies)
std::atomic<bool> swap_writer_on{false};
EdenSwapWriter::Writer* swap_writer = nullptr; // made when the store starts (the host's check stops it)
std::uint8_t* swap_writer_bytes = nullptr;     // each job's units, side by side
std::uint64_t* swap_writer_hashes = nullptr;
// The wait for a free job, the only wait the append has left (EDEN_SWAP_TIME): its count, its time,
// and the longest of them.
std::atomic<std::uint64_t> swap_queue_waits{0}, swap_queue_wait_ns{0}, swap_queue_wait_max_ns{0};
// A slot whose append went to the writer: its block, and how to put the slot back if a write fails.
struct SwapSlotRestore {
    SparseRange* range = nullptr;
    std::uintptr_t at = 0;
    std::size_t slot = 0;
    std::uint8_t before = 0;
    int access = 0;
    std::int64_t physical = -1; // the slot's block before it was given up
};
SwapSlotRestore swap_restores[SwapWriterJobs]; // by job index
// What a swap-out gives the writer to finish, and what it learns of it.
struct SwapDeferred {
    std::int64_t release = -1;             // the block to give back after both writes (-1: none)
    bool keep = false;                     // it may be kept for a later unpack
    const SwapSlotRestore* restore = nullptr;
    bool queued = false;                   // (set) the append went to the writer
};
bool SwapTimersOn() noexcept;
enum class KeeperEnd { Target, Budget, Waiter, Room, NoneIdle, Yield };
void KeeperEnded(KeeperEnd end) noexcept {
    if (!SwapTimersOn()) return;
    switch (end) {
        case KeeperEnd::Target: keeper_end_target.fetch_add(1, std::memory_order_relaxed); break;
        case KeeperEnd::Budget: keeper_end_budget.fetch_add(1, std::memory_order_relaxed); break;
        case KeeperEnd::Waiter: keeper_end_waiter.fetch_add(1, std::memory_order_relaxed); break;
        case KeeperEnd::Yield: // (a kind of end_waiter, told apart by end_yield: EDEN_SWAP_KEEPER_YIELD)
            keeper_end_waiter.fetch_add(1, std::memory_order_relaxed);
            keeper_end_yield.fetch_add(1, std::memory_order_relaxed);
            break;
        case KeeperEnd::Room: keeper_end_room.fetch_add(1, std::memory_order_relaxed); break;
        case KeeperEnd::NoneIdle: keeper_end_none_idle.fetch_add(1, std::memory_order_relaxed); break;
    }
}

std::uint64_t FullHash(std::uintptr_t at, std::size_t bytes) noexcept;
std::size_t EnvOr(const char* name, std::size_t fallback) noexcept;
bool PackKeep() noexcept;
#ifdef PS5_NATIVE
bool KeepForUnpack(std::int64_t physical) noexcept;
#endif

std::uint64_t SwapNow() noexcept {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(now.tv_nsec);
}
bool SwapOn() noexcept {
    return swap_state.load(std::memory_order_acquire) == 1 &&
           (!SwapSessionGateOn() || swap_session_allowed.load(std::memory_order_acquire));
}
// Off for this session: switched off, failed, or (EDEN_NX2_PORT_PERF_COMMON=1) not allowed for
// this game.
bool SwapOffNow() noexcept {
    return swap_state.load(std::memory_order_acquire) == 2 ||
           (SwapSessionGateOn() && !swap_session_allowed.load(std::memory_order_acquire));
}
// EDEN_SWAP_TIMERS (default off): the stage timers and the keeper end reasons behind the
// EDEN_SWAP_TIME line. Read once, when the service first asks.
bool SwapTimersOn() noexcept {
    static const bool on = EnvOr("EDEN_SWAP_TIMERS", 0) != 0;
    return on;
}
// EDEN_SWAP_MEMO (default 0, off; "The memo" above). 1: a unit the memo knows is not given to zstd,
// hashed or looked up again. 2: the memo is kept and every unit is worked out as without it, and
// compared: memo_stale of the EDEN_SWAP_TIME line counts the units that differed. Read once.
std::size_t UnitMemoMode() noexcept {
    static const std::size_t mode = EnvOr("EDEN_SWAP_MEMO", 0);
    return mode == 1 || mode == 2 ? mode : 0;
}
// EDEN_SWAP_MEMO_SLOT (default 0, off): with EDEN_SWAP_MEMO at 1 or 2, an Idle slot that is looked
// at to go to the store whole (SwapOutSlot) uses the memo too, in the mode EDEN_SWAP_MEMO says.
[[maybe_unused]] bool UnitMemoSlot() noexcept {
    static const bool on = EnvOr("EDEN_SWAP_MEMO_SLOT", 0) != 0;
    return on && UnitMemoMode() != 0;
}
// EDEN_SWAP_MEMO_PACK (default 0, off): with EDEN_SWAP_MEMO at 1 or 2, the memo keeps the packed
// size of a unit zstd packs (2 bytes would do; it shares the unit's 8 of unit_memo_values). With 1,
// such a unit is not given to zstd while it is only looked at: its size stands for it, and zstd
// packs it from its bytes when the slot or the unit does go (UnitsPackLate). The packed bytes are
// not kept (up to 48 KiB a unit, where memory is short). With 2 the size is only compared.
[[maybe_unused]] bool UnitMemoPack() noexcept {
    static const bool on = EnvOr("EDEN_SWAP_MEMO_PACK", 0) != 0;
    return on && UnitMemoMode() != 0;
}
// A stage of the EDEN_SWAP_TIME line: its time in nanoseconds and the count of what it timed.
void SwapStageAdd(std::atomic<std::uint64_t>& nanoseconds, std::atomic<std::uint64_t>& count,
                  std::uint64_t took) noexcept {
    nanoseconds.fetch_add(took, std::memory_order_relaxed);
    count.fetch_add(1, std::memory_order_relaxed);
}
void RaiseMax(std::atomic<std::uint64_t>& most, std::uint64_t took) noexcept {
    std::uint64_t seen = most.load(std::memory_order_relaxed);
    while (took > seen && !most.compare_exchange_weak(seen, took, std::memory_order_relaxed)) {}
}
// The longest wait for pack_mutex seen by a thread that is not the keeper (EDEN_SWAP_TIMERS only).
// `frame`: the wait of a call a frame thread made, which the EDEN_SWAP_TIME line reports per interval.
std::atomic<std::uint64_t> pack_wait_max_ns{0};
void PackWaitTook(std::uint64_t start, bool frame = false) noexcept {
    if (start == 0) return;
    const std::uint64_t took = SwapNow() - start;
    RaiseMax(pack_wait_max_ns, took);
    if (frame) RaiseMax(swap_frame_pack_wait_max_ns, took);
}
std::uint64_t PackWaitStart() noexcept { return SwapTimersOn() ? SwapNow() : 0; }
// The hold of pack_mutex, the other side of the wait: the longest one, and a histogram whose p99
// the EDEN_SWAP_TIME line reports as pack_hold_p99_us (an upper bound, in µs). Both are measured
// from the lock to its release by PackHold, where the lock is taken (ColdPass, RecoverMemory).
// `swap_plan_on` is not part of the measure: the hold is what it is, whatever produced the plan.
std::atomic<std::uint64_t> pack_hold_max_ns{0};
constexpr std::uint64_t PackHoldEdgeMs[11] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024};
std::atomic<std::uint64_t> pack_hold_buckets[12]; // the last: above 1024 ms
std::atomic<std::uint64_t> pack_hold_count{0};
void PackHoldTook(std::uint64_t start) noexcept {
    if (start == 0) return;
    const std::uint64_t took = SwapNow() - start;
    std::uint64_t most = pack_hold_max_ns.load(std::memory_order_relaxed);
    while (took > most && !pack_hold_max_ns.compare_exchange_weak(most, took, std::memory_order_relaxed)) {}
    std::size_t bucket = 0;
    while (bucket < 11 && took > PackHoldEdgeMs[bucket] * 1000000ull) ++bucket;
    pack_hold_buckets[bucket].fetch_add(1, std::memory_order_relaxed);
    pack_hold_count.fetch_add(1, std::memory_order_relaxed);
}
std::uint64_t PackHoldP99Us() noexcept {
    const std::uint64_t count = pack_hold_count.load(std::memory_order_relaxed);
    if (count == 0) return 0;
    const std::uint64_t target = (count * 99 + 99) / 100;
    std::uint64_t seen = 0;
    for (std::size_t bucket = 0; bucket < 12; ++bucket) {
        seen += pack_hold_buckets[bucket].load(std::memory_order_relaxed);
        if (seen < target) continue;
        return bucket < 11 ? PackHoldEdgeMs[bucket] * 1000
                           : pack_hold_max_ns.load(std::memory_order_relaxed) / 1000;
    }
    return pack_hold_max_ns.load(std::memory_order_relaxed) / 1000;
}
// Made right after pack_mutex is held: its destructor records the hold (EDEN_SWAP_TIMERS only).
class PackHold {
public:
    PackHold() noexcept : start_(SwapTimersOn() ? SwapNow() : 0) {}
    ~PackHold() { PackHoldTook(start_); }
    PackHold(const PackHold&) = delete;
    PackHold& operator=(const PackHold&) = delete;

private:
    std::uint64_t start_;
};
// EDEN_SWAP_KEEPER_YIELD (default off): the keeper gives pack_mutex up between two slots when a
// thread waits for it. Read once, when the service first asks.
bool SwapKeeperYield() noexcept {
    static const bool on = EnvOr("EDEN_SWAP_KEEPER_YIELD", 0) != 0;
    return on;
}
// Threads that ask for pack_mutex and do not hold it yet (EDEN_SWAP_KEEPER_YIELD only), blocking on
// it or trying it: the keeper reads this between two slots and gives the lock up when it is above zero.
std::atomic<std::uint32_t> pack_waiters{0};
// A thread that asks for pack_mutex shows itself in pack_waiters until it holds the lock: made
// before the lock is asked for, then Held() once it is held. `keeper`: this call is the keeper's
// own, and it never shows itself. Were it to, the keeper could read its own count between two
// slots and give the lock up for a thread that is not there.
class PackWaiter {
public:
    explicit PackWaiter(bool keeper) noexcept : raised(SwapKeeperYield() && !keeper) {
        if (raised) pack_waiters.fetch_add(1, std::memory_order_relaxed);
    }
    ~PackWaiter() { Drop(); }
    PackWaiter(const PackWaiter&) = delete;
    PackWaiter& operator=(const PackWaiter&) = delete;
    void Held() noexcept { Drop(); }

private:
    void Drop() noexcept {
        if (!raised) return;
        raised = false;
        pack_waiters.fetch_sub(1, std::memory_order_relaxed);
    }
    bool raised;
};
// Why it is off, for the report (SwapOff may run in a fault handler: no stdio there).
std::atomic<const char*> swap_off_why{"not needed yet"};
std::atomic<int> swap_off_errno{0};
void SwapOff(const char* why) noexcept {
    const int error = errno;
    if (swap_state.exchange(2, std::memory_order_acq_rel) == 2) return;
    swap_off_errno.store(error, std::memory_order_relaxed);
    swap_off_why.store(why, std::memory_order_release);
    Note("EDEN_SWAP off\n");
}
// Whole, or not at all.
bool SwapWriteAt(int fd, const void* from, std::size_t size, std::uint64_t offset) noexcept {
    swap_write_calls.fetch_add(1, std::memory_order_relaxed);
    const auto* bytes = static_cast<const char*>(from);
    std::size_t done = 0;
    while (done < size) {
        const ssize_t wrote = pwrite(fd, bytes + done, size - done, static_cast<off_t>(offset + done));
        if (wrote < 0 && errno == EINTR) continue;
        if (wrote <= 0) break;
        done += static_cast<std::size_t>(wrote);
    }
    return done == size;
}
int SwapSync(int fd) noexcept {
    swap_fsyncs.fetch_add(1, std::memory_order_relaxed);
    return fsync(fd);
}
// In a fault handler too.
bool SwapReadAt(int fd, void* to, std::size_t size, std::uint64_t offset) noexcept {
    auto* bytes = static_cast<char*>(to);
    std::size_t done = 0;
    while (done < size) {
        const ssize_t got = pread(fd, bytes + done, size - done, static_cast<off_t>(offset + done));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        done += static_cast<std::size_t>(got);
    }
    return done == size;
}

// EDEN_SWAP_DATA_BATCH: `swap_batch_gather` holds the bytes of the `swap_data_slots` store slots
// that start at `swap_data_first`; they are not in store.bin yet. A reader (a fault handler: no
// lock) takes one from there, so a slot's bytes are readable from the moment the call that took it
// lets its block go. False when the slot's bytes are not in the buffer.
//
// The writer appends every new slot after the ones already in the buffer, so the bytes of a
// published slot are never rewritten. It does write over the buffer when it starts a run at its
// start again, after a write; swap_batch_writing says so, and the writer waits for the readers
// already in there. A reader that sees the flag goes back for the slot in store.bin instead.
bool SwapPendingRead(void* to, std::uint32_t slot) noexcept {
    // (No run published: every slot a caller can name is on the storage. A slot of a run that is
    // being gathered cannot be named yet.)
    if (swap_data_slots.load(std::memory_order_seq_cst) == 0) return false;
    for (;;) {
        swap_batch_readers.fetch_add(1, std::memory_order_seq_cst);
        if (swap_batch_writing.load(std::memory_order_seq_cst)) {
            swap_batch_readers.fetch_sub(1, std::memory_order_seq_cst);
            sched_yield();
            continue;
        }
        const std::uint32_t first = swap_data_first.load(std::memory_order_seq_cst);
        const std::uint32_t slots = swap_data_slots.load(std::memory_order_seq_cst);
        // (slot < first: the unsigned subtraction wraps far above slots, so the range check stays false.)
        const bool pending = slots != 0 && slot >= first && slot - first < slots;
        if (pending) std::memcpy(to, swap_batch_gather + std::size_t{slot - first} * SwapUnit, SwapUnit);
        swap_batch_readers.fetch_sub(1, std::memory_order_seq_cst);
        return pending;
    }
}
// Whether the slot's bytes are still in the buffer (EDEN_SWAP_DATA_BATCH): a run of slots read from
// the storage must stop before them. While the writer is at the buffer's start, it answers true for
// any slot (the caller then reads them one by one through SwapPendingRead), so no run takes bytes
// that are about to move.
bool SwapDataPending(std::uint32_t slot) noexcept {
    if (swap_data_slots.load(std::memory_order_seq_cst) == 0) return false;
    swap_batch_readers.fetch_add(1, std::memory_order_seq_cst);
    if (swap_batch_writing.load(std::memory_order_seq_cst)) {
        swap_batch_readers.fetch_sub(1, std::memory_order_seq_cst);
        return true;
    }
    const std::uint32_t first = swap_data_first.load(std::memory_order_seq_cst);
    const std::uint32_t slots = swap_data_slots.load(std::memory_order_seq_cst);
    swap_batch_readers.fetch_sub(1, std::memory_order_seq_cst);
    return slots != 0 && slot >= first && slot - first < slots;
}
// The writer's side of that rule (pack_mutex held): no reader is in the buffer, and none starts
// until SwapBatchEndWrite. The readers are fault handlers on other threads: they take no lock, so
// they finish the copy they are in.
void SwapBatchBeginWrite() noexcept {
    swap_batch_writing.store(true, std::memory_order_seq_cst);
    while (swap_batch_readers.load(std::memory_order_seq_cst) != 0) sched_yield();
}
void SwapBatchEndWrite() noexcept { swap_batch_writing.store(false, std::memory_order_seq_cst); }
// The one write the call's gathered slots wait for (pack_mutex held). On a failed write the buffer
// stays as it is: the slots were already given up in memory, and their bytes stay readable there for
// the rest of the session (EDEN_SWAP off).
void SwapWritePending() noexcept {
    const std::uint32_t slots = swap_data_slots.load(std::memory_order_acquire);
    if (slots == 0) return;
    const std::uint32_t first = swap_data_first.load(std::memory_order_relaxed);
    const std::uint64_t start = SwapNow();
    const bool wrote = SwapWriteAt(swap_store_fd, swap_batch_gather, std::size_t{slots} * SwapUnit,
                                   std::uint64_t{first} * SwapUnit);
    const std::uint64_t took = SwapNow() - start;
    swap_data_writes.fetch_add(1, std::memory_order_relaxed);
    if (SwapTimersOn()) swap_data_write_ns.fetch_add(took, std::memory_order_relaxed);
    swap_write_ns.fetch_add(took, std::memory_order_relaxed);
    if (!wrote) {
        swap_data_slots_failed.fetch_add(slots, std::memory_order_relaxed);
        swap_data_kept = true;
        // (What was read to compare is from before this write; a read of it now says nothing.)
        swap_check_first = 0;
        swap_check_slots = 0;
        swap_check_last = 0xFFFFFFFFu;
        SwapOff("a write failed");
        return;
    }
    swap_data_slots_written.fetch_add(slots, std::memory_order_relaxed);
    swap_data_first.store(first + slots, std::memory_order_seq_cst);
    // (No reader is in the buffer now: each of them took the slots it read before this call's
    // appends went in, and the bytes of those slots stay where they are until the next run.)
    swap_data_slots.store(0, std::memory_order_seq_cst);
}

// ---- The writer thread (EDEN_SWAP_WRITER): the store's writes off the urgent path ----
// The writer's one write. The counters are the ones the synchronous append keeps, from the writer's
// own thread: a data write always counts, an index write the data write let through.
bool SwapWriterWrite(void*, const void* from, std::size_t size, std::uint64_t offset, bool index) noexcept {
    const std::uint64_t start = SwapNow();
    const bool wrote = SwapWriteAt(index ? swap_index_fd : swap_store_fd, from, size, offset);
    const std::uint64_t took = SwapNow() - start;
    if (index) {
        swap_index_writes.fetch_add(1, std::memory_order_relaxed);
        if (SwapTimersOn()) swap_index_write_ns.fetch_add(took, std::memory_order_relaxed);
    } else {
        swap_data_writes.fetch_add(1, std::memory_order_relaxed);
        if (SwapTimersOn()) swap_data_write_ns.fetch_add(took, std::memory_order_relaxed);
    }
    swap_write_ns.fetch_add(took, std::memory_order_relaxed);
    return wrote;
}
#ifndef PS5_NATIVE
// The host's check records a release: no block of the console's direct memory is there to give back.
void (*swap_release_hook)(std::int64_t physical) noexcept = nullptr;
#endif
// The block of a slot whose bytes are in the store goes back to the pool. The writer calls this
// after both writes (AC 2), so the guest's memory is never given up while its only copy is not on
// the storage yet.
void SwapReleaseBlock(std::int64_t physical) noexcept {
#ifdef PS5_NATIVE
    if (sceKernelReleaseDirectMemory(physical, SparseSlot) != 0) std::abort();
#else
    if (swap_release_hook != nullptr) swap_release_hook(physical);
#endif
}
void SwapWriterRelease(void*, const EdenSwapWriter::Job& job) noexcept {
    if (job.release < 0) return;
    // The scanner's packs may keep a block for a later unpack, as they do on their own thread; a
    // recovery never does (it must free the memory now). Only the console packs (the host's check
    // never sets keep): a host build has no block to keep.
#ifdef PS5_NATIVE
    if (job.keep && KeepForUnpack(job.release)) return;
#endif
    SwapReleaseBlock(job.release);
}
// A queued append's write failed: the slot's bytes never reached the store, and its block is still
// the service's (nothing was released). The slot goes back as it was, its block mapped at it again.
// A slot the guest has touched since is left to its own state, and its block is kept: releasing it
// could free memory the slot now uses.
void SwapWriterFailed(void*, const EdenSwapWriter::Job& job) noexcept {
    // (A synchronous failed append stops the store too: the storage is not taking the writes.)
    SwapOff("a write failed");
#ifdef PS5_NATIVE
    const SwapSlotRestore restore = swap_restores[job.index];
    if (restore.range == nullptr) return;
    swap_restores[job.index] = {};
    if (!TryLockSlot(*restore.range, restore.slot)) return;
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    const std::uint8_t state = SlotState(*restore.range, restore.slot);
    if (table == nullptr || state != SlotPacked || table[restore.slot].swap == 0) {
        UnlockSlot(*restore.range, restore.slot, state);
        return;
    }
    table[restore.slot] = {};
    swap_slots.fetch_sub(1, std::memory_order_relaxed);
    DropSlotAliases(*restore.range, restore.slot);
    if (!MapSlot(restore.at, restore.access, restore.physical)) std::abort();
    restore.range->physical[restore.slot] = restore.physical;
    guest_committed.fetch_add(SparseSlot, std::memory_order_relaxed);
    UnlockSlot(*restore.range, restore.slot, restore.before);
#else
    (void)job;
#endif
}
// The writer thread, made once when the store starts with the switch on. Off (and the append then
// writes as it always did) when its buffers or its thread cannot be had.
bool SwapWriterStart() noexcept {
    if (!swap_writer_on.load(std::memory_order_acquire) || swap_writer != nullptr) return swap_writer_on.load();
    if (swap_writer_bytes == nullptr) swap_writer_bytes = new (std::nothrow) std::uint8_t[SwapWriterJobs * SparseSlot];
    if (swap_writer_hashes == nullptr) swap_writer_hashes = new (std::nothrow) std::uint64_t[SwapWriterJobs * SwapUnits];
    if (swap_writer_bytes != nullptr && swap_writer_hashes != nullptr) {
        try {
            swap_writer =
                new EdenSwapWriter::Writer(SwapWriterJobs, SwapWriterWrite, SwapWriterRelease, SwapWriterFailed, nullptr);
        } catch (...) { // (no thread or no memory for it: the store still works, synchronously)
            swap_writer = nullptr;
        }
    }
    if (swap_writer == nullptr) {
        swap_writer_on.store(false, std::memory_order_release);
        Note("EDEN_SWAP_WRITER off: no memory for the writer thread\n");
    }
    return swap_writer != nullptr;
}
// True when the store's writes are the writer thread's. Read under pack_mutex, where the store's
// appends run: the two are set once, when the store starts.
bool SwapWriterOn() noexcept { return swap_writer_on.load(std::memory_order_acquire) && swap_writer != nullptr; }
// A reader of a slot whose data the writer may not have written yet waits for that write, as a
// fault handler waits for a block (WaitForBlock): 1 ms at a time, up to 2 s.
bool SwapWriterDataWritten(std::uint32_t store_slot) noexcept {
    if (!SwapWriterOn()) return true;
    return swap_writer->WaitData(store_slot, 2000);
}

// A unit's content hash: Lichii's Ps5Hash, so that a store reads the same there and here.
std::uint64_t SwapUnitHash(const std::uint8_t* bytes) noexcept {
    std::uint64_t hash = 0x9E3779B97F4A7C15ull;
    for (std::size_t at = 0; at < SwapUnit; at += 8) {
        std::uint64_t word;
        std::memcpy(&word, bytes + at, 8);
        hash = (hash ^ word) * 0xFF51AFD7ED558CCDull;
        hash ^= hash >> 29;
    }
    return hash;
}
bool SwapUnitZero(const std::uint8_t* bytes) noexcept {
    for (std::size_t at = 0; at < SwapUnit; at += 64) {
        std::uint64_t words[8];
        std::memcpy(words, bytes + at, 64);
        if (words[0] | words[1] | words[2] | words[3] | words[4] | words[5] | words[6] | words[7]) return false;
    }
    return true;
}
// The hash of a unit that may leave, timed for the compression-and-hash stage (EDEN_SWAP_TIMERS).
std::uint64_t SwapTimedHash(const std::uint8_t* bytes) noexcept {
    if (!SwapTimersOn()) return SwapUnitHash(bytes);
    const std::uint64_t start = SwapNow();
    const std::uint64_t hash = SwapUnitHash(bytes);
    const std::uint64_t took = SwapNow() - start;
    SwapStageAdd(swap_compress_hash_ns, swap_compress_hashes, took);
    SwapStageAdd(swap_hash_stage_ns, swap_hash_stage_count, took);
    return hash;
}
// (The table is half empty at most, so a place is a few steps away. An index gone wrong, with one
// hash thousands of times over, would make it thousands for each: such a slot is left out, and is
// then one the store holds and no longer finds.)
void SwapTableInsert(std::uint64_t hash, std::uint32_t slot) noexcept {
    std::size_t at = hash & (SwapTableSize - 1);
    for (unsigned steps = 0; swap_table[at] != 0; at = (at + 1) & (SwapTableSize - 1))
        if (++steps == 4096) return;
    swap_table[at] = slot + 1;
}
// Deletes `slot`'s entry for `hash` and closes the gap, so that a probe for a slot after it still
// finds it (pack_mutex held). Only EDEN_SWAP_REUSE deletes: it writes over a slot of an earlier
// session, and the hash that named the slot before names no slot then. Without the close the
// table would keep one dead entry for each such write.
void SwapTableRemove(std::uint64_t hash, std::uint32_t slot) noexcept {
    const std::size_t mask = SwapTableSize - 1;
    std::size_t at = hash & mask;
    for (unsigned steps = 0; swap_table[at] != 0; at = (at + 1) & mask) {
        if (swap_table[at] == slot + 1) break;
        if (++steps == 4096) return;
    }
    if (swap_table[at] != slot + 1) return;
    std::size_t hole = at;
    for (std::size_t probe = (hole + 1) & mask; swap_table[probe] != 0; probe = (probe + 1) & mask) {
        const std::size_t home = swap_hashes[swap_table[probe] - 1] & mask;
        // (The entry can take the hole when its own place is not before the hole in its probe run:
        // the hole then lies between its home and the entry, so a probe reaches it the same way.)
        if (((probe - hole) & mask) < ((probe - home) & mask)) {
            swap_table[hole] = swap_table[probe];
            hole = probe;
        }
    }
    swap_table[hole] = 0;
}
// EDEN_SWAP_REUSE: the store slot this session found (a page may hold it then, so it is never
// reused). pack_mutex held.
void SwapHeldMark(std::uint32_t slot) noexcept {
    if (swap_held != nullptr) swap_held[slot] = 1;
}

// How many slots the store may hold now: its limit, and what the storage has free beyond
// EDEN_SWAP_KEEP_FREE_MIB (looked at when it opens and once a pass).
void SwapRoom() noexcept {
    swap_cap = static_cast<std::uint32_t>(
        std::min<std::size_t>(EnvOr("EDEN_SWAP_MIB", 8192), SwapMaxSlots * SwapUnit >> 20) * ((std::size_t{1} << 20) / SwapUnit));
    // What the storage has free: not known (the folder is gone, say) is none, and the store does
    // not grow. (A file system inside its reserve has less than none, which FreeBSD hands through
    // as a huge count.)
    struct statvfs space {};
    std::uint64_t room = 0;
    if (statvfs(swap_folder, &space) == 0 && space.f_frsize != 0 && space.f_bavail <= space.f_bfree) {
        const std::uint64_t free_bytes = static_cast<std::uint64_t>(space.f_bavail) * static_cast<std::uint64_t>(space.f_frsize);
        room = free_bytes > swap_keep_free ? (free_bytes - swap_keep_free) / SwapUnit : 0;
    }
    swap_limit = static_cast<std::uint32_t>(std::min<std::uint64_t>(swap_cap, swap_count + std::min<std::uint64_t>(room, swap_cap)));
}

// EDEN_SWAP_HOT_COPY (default off, read when the store starts; it needs EDEN_SWAP_LAST_HIT): a full
// store that is due starts over by copying the units hit most recently, in last-hit order and up to
// EDEN_SWAP_MIB, into a new pair beside its own (store.copy, index.copy, last-hit.copy), instead of
// emptying it. Each unit's marker is 0 when no session has hit it; those units are left out. The pair
// is synced, then renamed into place: index and markers first, store last. The rename replaces each
// old file, so the old pair goes with it. A rename after the first one that fails leaves an index that
// may not name its store's bytes; a lookup compares bytes, so no wrong data is returned, and the
// caller ends swapping. Returns "" when the new pair is in place, else the step that failed. `renamed`
// says whether the old pair was already replaced.
const char* SwapHotCopy(int& hits, std::uint32_t& copied, std::uint32_t& zero, bool& renamed) noexcept {
    renamed = false;
    char store_path[sizeof(swap_folder) + 16], index_path[sizeof(swap_folder) + 16], hits_path[sizeof(swap_folder) + 16];
    char store_new[sizeof(swap_folder) + 16], index_new[sizeof(swap_folder) + 16], hits_new[sizeof(swap_folder) + 16];
    std::snprintf(store_path, sizeof(store_path), "%s/store.bin", swap_folder);
    std::snprintf(index_path, sizeof(index_path), "%s/index.bin", swap_folder);
    std::snprintf(hits_path, sizeof(hits_path), "%s/last-hit.bin", swap_folder);
    std::snprintf(store_new, sizeof(store_new), "%s/store.copy", swap_folder);
    std::snprintf(index_new, sizeof(index_new), "%s/index.copy", swap_folder);
    std::snprintf(hits_new, sizeof(hits_new), "%s/last-hit.copy", swap_folder);
    std::memset(swap_hits, 0, sizeof(std::uint32_t) * SwapMaxSlots);
    (void)SwapReadAt(hits, swap_hits, sizeof(std::uint32_t) * swap_count, 0); // (a short file: zeros for the rest)
    std::uint32_t hot = 0;
    for (std::uint32_t slot = 0; slot < swap_count; ++slot) hot += swap_hits[slot] != 0;
    zero = swap_count - hot;
    copied = std::min(hot, swap_cap);
    const std::unique_ptr<std::uint32_t[]> order(new (std::nothrow) std::uint32_t[hot + 1]);
    const std::unique_ptr<std::uint64_t[]> hashes(new (std::nothrow) std::uint64_t[copied + 1]);
    const std::unique_ptr<std::uint32_t[]> marks(new (std::nothrow) std::uint32_t[copied + 1]);
    const std::unique_ptr<std::uint8_t[]> unit(new (std::nothrow) std::uint8_t[SwapUnit]);
    if (!order || !hashes || !marks || !unit) return "create";
    std::uint32_t listed = 0;
    for (std::uint32_t slot = 0; slot < swap_count; ++slot)
        if (swap_hits[slot] != 0) order[listed++] = slot;
    std::sort(order.get(), order.get() + listed, [](std::uint32_t a, std::uint32_t b) noexcept {
        return swap_hits[a] != swap_hits[b] ? swap_hits[a] > swap_hits[b] : a < b;
    });
    const int store_out = open(store_new, O_RDWR | O_CREAT | O_TRUNC, 0666);
    const int index_out = open(index_new, O_RDWR | O_CREAT | O_TRUNC, 0666);
    const int hits_out = open(hits_new, O_RDWR | O_CREAT | O_TRUNC, 0666);
    const auto abandon = [&](const char* step) noexcept {
        for (const int fd : {store_out, index_out, hits_out})
            if (fd >= 0) close(fd);
        unlink(store_new);
        unlink(index_new);
        unlink(hits_new);
        return step;
    };
    if (store_out < 0 || index_out < 0 || hits_out < 0) return abandon("create");
    for (std::uint32_t i = 0; i < copied; ++i) {
        const std::uint32_t slot = order[i];
        if (!SwapReadAt(swap_store_fd, unit.get(), SwapUnit, static_cast<std::uint64_t>(slot) * SwapUnit)) return abandon("read");
        if (!SwapWriteAt(store_out, unit.get(), SwapUnit, static_cast<std::uint64_t>(i) * SwapUnit)) return abandon("write");
        hashes[i] = swap_hashes[slot];
        marks[i] = swap_hits[slot];
    }
    if (!SwapWriteAt(index_out, hashes.get(), copied * sizeof(std::uint64_t), 0) ||
        !SwapWriteAt(hits_out, marks.get(), copied * sizeof(std::uint32_t), 0))
        return abandon("write");
    if (fsync(store_out) != 0 || fsync(index_out) != 0 || fsync(hits_out) != 0) return abandon("sync");
    if (rename(index_new, index_path) != 0) return abandon("rename");
    renamed = true;
    if (rename(hits_new, hits_path) != 0) return abandon("rename");
    if (rename(store_new, store_path) != 0) return abandon("rename");
    close(swap_store_fd);
    close(swap_index_fd);
    close(hits);
    swap_store_fd = store_out;
    swap_index_fd = index_out;
    hits = hits_out;
    std::memcpy(swap_hashes, hashes.get(), copied * sizeof(std::uint64_t));
    return "";
}

// The store's files, and the slots earlier sessions left in them: opened when the pool is first
// short (the scanner), or when memory is first asked back by the driver (pack_mutex held; never in
// a fault handler or under the heap's lock: it allocates).
bool SwapStart() noexcept {
    // (EDEN_NX2_PORT_PERF_COMMON=1, not allowed for this game: nothing changes, so a later game may
    // still open the store.)
    if (SwapSessionGateOn() && !swap_session_allowed.load(std::memory_order_acquire)) return false;
    if (const int state = swap_state.load(std::memory_order_acquire); state != 0) return state == 1;
    errno = 0;
    const char* const off = std::getenv("EDEN_SWAP");
    const char* const folder = std::getenv("EDEN_SWAP_DIR");
    if (off != nullptr && off[0] == '0') return SwapOff("switched off"), false;
    if (folder == nullptr || folder[0] == 0 || std::strlen(folder) >= sizeof(swap_folder)) return SwapOff("no folder (no storage access)"), false;
    if (PackKeep()) return SwapOff("EDEN_CRAM_PACK_KEEP"), false;
    // (Read here, once for the store's life: EDEN_SWAP_INDEX_BATCH, EDEN_SWAP_HASH_RESOLVE,
    // EDEN_SWAP_SECOND_HASH and EDEN_SWAP_DATA_BATCH, default off.)
    swap_index_batch_on = EnvOr("EDEN_SWAP_INDEX_BATCH", 0) != 0;
    swap_hash_resolve_on = EnvOr("EDEN_SWAP_HASH_RESOLVE", 0) != 0;
    swap_second_hash_on = EnvOr("EDEN_SWAP_SECOND_HASH", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_WRITER, default off. The thread is made
    // below, when the store's files are open.)
    swap_writer_on.store(EnvOr("EDEN_SWAP_WRITER", 0) != 0, std::memory_order_release);
    swap_data_batch_on = EnvOr("EDEN_SWAP_DATA_BATCH", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_PLAN, default off. The pure planner then
    // gives the swap-out its victim, offset and unit places; the lock keeps those three steps.)
    swap_plan_on = EnvOr("EDEN_SWAP_PLAN", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_REUSE, default off. A full store then takes
    // the slots earlier sessions left and that no page of this session holds.)
    swap_reuse_on = EnvOr("EDEN_SWAP_REUSE", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_VICTIM, default off. The pack pass then orders
    // its victims as PackPass says.)
    swap_victim_on = EnvOr("EDEN_SWAP_VICTIM", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_UNIT_MAP, default off. The pack then takes the
    // place of a unit no write has reached from the map, instead of working the unit out.)
    swap_unit_map_on = EnvOr("EDEN_SWAP_UNIT_MAP", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_LAST_HIT, default off. last-hit.bin is
    // opened below, with the store's own two files.)
    swap_last_hit_on = EnvOr("EDEN_SWAP_LAST_HIT", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_HOT_COPY, default off. A full store starts over
    // with its hot units, and needs the markers of EDEN_SWAP_LAST_HIT.)
    swap_hot_copy_on = EnvOr("EDEN_SWAP_HOT_COPY", 0) != 0;
    // (Read here, once for the store's life, EDEN_SWAP_COPY_REPORT and EDEN_SWAP_HIT_REPORT, default off.)
    swap_copy_report_on = EnvOr("EDEN_SWAP_COPY_REPORT", 0) != 0;
    swap_hit_report_on = EnvOr("EDEN_SWAP_HIT_REPORT", 0) != 0;
    // (EDEN_SWAP_WRITER owns the write path while it is on: the data batch's gathered run and the
    // writer's queued jobs would share one index flush. The batch then stays off, and the log says so.)
    if (swap_writer_on.load(std::memory_order_acquire) && swap_data_batch_on) {
        swap_data_batch_on = false;
        Note("EDEN_SWAP_DATA_BATCH off: EDEN_SWAP_WRITER is on\n");
    }
    // (About 8 MiB of the heap, and 8 more with EDEN_SWAP_DATA_BATCH. A request for memory may be
    // the first to come here, with the pool empty and the heap unable to grow: not for good then,
    // the next pass or request tries again. If the batch's buffer cannot be made, each append is
    // written on its own and the switch does nothing. The writer's buffers are its own 8 MiB.)
    if (swap_table == nullptr) swap_table = new (std::nothrow) std::uint32_t[SwapTableSize];
    if (swap_hashes == nullptr) swap_hashes = new (std::nothrow) std::uint64_t[SwapMaxSlots];
    if (swap_check == nullptr) swap_check = new (std::nothrow) std::uint8_t[SparseSlot];
    if (swap_gather == nullptr) swap_gather = new (std::nothrow) std::uint8_t[SparseSlot];
    // (EDEN_SWAP_DATA_BATCH only. Without it every append is written as before, one write each.)
    if (swap_data_batch_on && swap_batch_gather == nullptr)
        swap_batch_gather = new (std::nothrow) std::uint8_t[SwapBatchBytes];
    // (1 MiB, only with EDEN_SWAP_LAST_HIT. It is metadata: without it the store runs as before,
    // and the switch turns off.)
    if (swap_last_hit_on && swap_hits == nullptr) swap_hits = new (std::nothrow) std::uint32_t[SwapMaxSlots];
    if (swap_last_hit_on && swap_hits == nullptr) {
        swap_last_hit_on = false;
        Note("EDEN_SWAP_LAST_HIT off: no memory for its markers\n");
    }
    // (About 2.25 MiB of the heap, only with EDEN_SWAP_SECOND_HASH. Without it the store runs as before.)
    if (swap_second_hash_on && swap_second == nullptr) swap_second = new (std::nothrow) std::uint64_t[SwapMaxSlots];
    if (swap_second_hash_on && swap_verified == nullptr) swap_verified = new (std::nothrow) std::uint8_t[SwapMaxSlots];
    if (swap_second_hash_on && (swap_second == nullptr || swap_verified == nullptr)) {
        swap_second_hash_on = false;
        Note("EDEN_SWAP_SECOND_HASH off: no memory for its hashes\n");
    }
    // (256 KiB, only with EDEN_SWAP_REUSE: one byte for each store slot this session found. Without
    // it the store runs as before, and the switch turns off.)
    if (swap_reuse_on && swap_held == nullptr) swap_held = new (std::nothrow) std::uint8_t[SwapMaxSlots];
    if (swap_reuse_on && swap_held == nullptr) {
        swap_reuse_on = false;
        Note("EDEN_SWAP_REUSE off: no memory for its free slots\n");
    }
    if (swap_table == nullptr || swap_hashes == nullptr || swap_check == nullptr || swap_gather == nullptr) return false;
    std::memset(swap_table, 0, SwapTableSize * sizeof(std::uint32_t));
    if (swap_second_hash_on) std::memset(swap_verified, 0, SwapMaxSlots);
    std::snprintf(swap_folder, sizeof(swap_folder), "%s", folder);
    (void)mkdir(swap_folder, 0777);
    char path[sizeof(swap_folder) + 16];
    std::snprintf(path, sizeof(path), "%s/store.bin", swap_folder);
    const int store = open(path, O_RDWR | O_CREAT, 0666);
    std::snprintf(path, sizeof(path), "%s/index.bin", swap_folder);
    const int index = open(path, O_RDWR | O_CREAT, 0666);
    std::snprintf(path, sizeof(path), "%s/last-hit.bin", swap_folder);
    int hits = swap_last_hit_on ? open(path, O_RDWR | O_CREAT, 0666) : -1;
    if (swap_last_hit_on && hits < 0) {
        // (The markers are metadata: the store runs without them, as before the switch.)
        swap_last_hit_on = false;
        Note("EDEN_SWAP_LAST_HIT off: last-hit.bin could not be opened\n");
    }
    struct stat status {};
    if (store < 0 || index < 0 || fstat(store, &status) != 0) {
        const int error = errno;
        if (store >= 0) close(store);
        if (index >= 0) close(index);
        if (hits >= 0) close(hits);
        swap_last_hit_on = false;
        // (Off for good at the fifth time only: the first may be a moment's lack of something.)
        static unsigned refused = 0;
        if (++refused < 5) return false;
        errno = error;
        return SwapOff("its files could not be opened"), false;
    }
    // A slot counts when both its hash and all of its bytes are there (a session may have ended
    // between the two).
    const std::size_t whole = std::min<std::size_t>(static_cast<std::size_t>(status.st_size) / SwapUnit, SwapMaxSlots);
    std::size_t hashes = 0;
    while (hashes < whole * sizeof(std::uint64_t)) {
        const ssize_t got = pread(index, reinterpret_cast<char*>(swap_hashes) + hashes, whole * sizeof(std::uint64_t) - hashes,
                                  static_cast<off_t>(hashes));
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        hashes += static_cast<std::size_t>(got);
    }
    swap_count = swap_carried = static_cast<std::uint32_t>(hashes / sizeof(std::uint64_t));
    swap_check_slots = 0;
    swap_check_last = 0xFFFFFFFFu;
    swap_store_fd = store;
    swap_index_fd = index;
    swap_keep_free = std::uint64_t{EnvOr("EDEN_SWAP_KEEP_FREE_MIB", 1024)} << 20;
    SwapRoom();
    // A store with less than a quarter of its size left (its size: not what the storage's free
    // space keeps it to) starts over, here, where no slot of the guest's memory is in it yet, and
    // not more often than every EDEN_SWAP_START_OVER_HOURS (24; `started` in its folder holds when
    // it last did). Lichii's stays as it is once it is full and takes only what it holds already
    // (EDEN_SWAP_START_OVER_HOURS=0 here). A game whose memory differs from one session to the next
    // (Mario Kart World: a third of what a session sends is found again in the next, a 30-minute
    // session adds about 2 GiB and an hour 7) fills 16 GiB in a couple of hours of play, and
    // would have no store left to send anything new to. A quarter, because a session that starts
    // with less room than that is one that ends at its next large need. So the storage takes at
    // most the store's size for each time it starts, and it starts once a day at most.
    //
    // That bound is only as good as `started`, so the time goes to the storage first, and for
    // good, and a store whose time cannot be written does not start over. A time from after now
    // (the clock was ahead then, or is behind now: a console that has lost its clock) is left as
    // it is, and the store waits for it to come: taken for a clock that was wrong then, a console
    // whose clock is wrong at every other launch would start over at every other launch. (Deleting
    // the folder is the way out of a time far ahead.)
    bool started_over = false;
    {
        std::snprintf(path, sizeof(path), "%s/started", swap_folder);
        const std::uint64_t now = static_cast<std::uint64_t>(time(nullptr));
        const std::uint64_t every = std::uint64_t{EnvOr("EDEN_SWAP_START_OVER_HOURS", 24)} * 3600;
        std::uint64_t started = 0;
        const int mark = open(path, O_RDWR | O_CREAT, 0666);
        if (mark >= 0 && pread(mark, &started, sizeof(started), 0) != static_cast<ssize_t>(sizeof(started))) started = 0;
        const auto note = [&]() noexcept {
            return mark >= 0 && SwapWriteAt(mark, &now, sizeof(now), 0) && SwapSync(mark) == 0;
        };
        const bool full = swap_count != 0 && swap_cap - std::min(swap_cap, swap_count) < std::max<std::uint32_t>(swap_cap / 4, 1);
        // (A store without a time, a new one or one from before there was one: its day starts now.)
        const bool due = every != 0 && started <= now && (started == 0 || now - started >= every);
        const bool hot = swap_hot_copy_on && swap_last_hit_on && hits >= 0 && swap_hits != nullptr;
        if (hot && full) {
            // (EDEN_SWAP_HOT_COPY: a `started` that cannot be trusted starts nothing. Missing or
            // malformed, it is written now, as one with no time is; ahead of now, it waits.)
            struct stat mark_status {};
            const char* skipped = nullptr;
            if (mark < 0 || fstat(mark, &mark_status) != 0 || mark_status.st_size == 0) skipped = "missing";
            else if (mark_status.st_size != static_cast<off_t>(sizeof(started)) || started == 0) skipped = "malformed";
            else if (started > now) skipped = "future";
            char line[200];
            if (skipped != nullptr) {
                if (std::strcmp(skipped, "future") != 0) (void)note();
                if (std::snprintf(line, sizeof(line), "EDEN_SWAP_COPY now result=skipped why=%s\n", skipped) > 0) Note(line);
            } else if (due) {
                if (!note()) {
                    if (std::snprintf(line, sizeof(line), "EDEN_SWAP_COPY now result=failed why=write copied=0 cap=%u\n",
                                      static_cast<unsigned>(swap_cap)) > 0) Note(line);
                } else {
                    std::uint32_t copied = 0, zero = 0;
                    bool renamed = false;
                    const std::uint64_t copy_start = SwapNow();
                    const char* failed = SwapHotCopy(hits, copied, zero, renamed);
                    const std::uint64_t copy_ms = (SwapNow() - copy_start) / 1000000;
                    if (failed == nullptr) {
                        swap_count = swap_carried = copied;
                        SwapRoom();
                        if (swap_copy_report_on) {
                            if (std::snprintf(line, sizeof(line), "EDEN_SWAP_COPY now result=copied copied=%u zero=%u cap=%u copy_bytes=%llu copy_ms=%llu\n",
                                              copied, zero, static_cast<unsigned>(swap_cap), (unsigned long long)copied * SwapUnit,
                                              (unsigned long long)copy_ms) > 0) Note(line);
                        } else if (std::snprintf(line, sizeof(line), "EDEN_SWAP_COPY now result=copied copied=%u zero=%u cap=%u\n",
                                                 copied, zero, static_cast<unsigned>(swap_cap)) > 0) Note(line);
                    } else if (renamed) {
                        close(swap_store_fd);
                        close(swap_index_fd);
                        close(hits);
                        close(mark);
                        swap_store_fd = swap_index_fd = hits = -1;
                        return SwapOff("a rename of the hot copy failed"), false;
                    } else if (std::snprintf(line, sizeof(line), "EDEN_SWAP_COPY now result=failed why=%s copied=0 cap=%u\n",
                                             failed, static_cast<unsigned>(swap_cap)) > 0) {
                        Note(line);
                    }
                }
            }
        } else if (full && due && !swap_hot_copy_on) {
            // The index first: without it the store is empty, whatever store.bin still holds (its
            // slots are then written over as the store grows).
            if (note() && ftruncate(index, 0) == 0) {
                (void)ftruncate(store, 0);
                if (hits >= 0) (void)ftruncate(hits, 0);
                swap_count = swap_carried = 0;
                started_over = true;
                SwapRoom();
            }
        } else if (started == 0) {
            (void)note();
        }
        if (mark >= 0) close(mark);
    }
    // (EDEN_SWAP_REUSE: the slots earlier sessions left are free at the start, because no page of
    // this session holds one yet. The count is what the start line reports.)
    swap_reuse_free = swap_reuse_on ? swap_carried : 0;
    if (swap_reuse_on && swap_held != nullptr) {
        std::memset(swap_held, 0, SwapMaxSlots);
        // (A memo entry that names a store slot is not this store's for certain: an earlier session
        // made it, and a reuse since may have written over that slot. The unit is looked up again;
        // its hash stays, as the bytes of the unit are what the memo is about.)
        if (unit_memo != nullptr)
            for (std::size_t slot = 0; slot < unit_memo_slots; ++slot) unit_memo[slot].found = 0;
    }
    // (EDEN_SWAP_LAST_HIT: this session's number, and the markers earlier sessions left. The file
    // gets one 4-byte marker for every slot index.bin names, so a store from before the switch gets
    // zeros for the slots no session with it has touched yet. A slot found or appended below takes
    // this session's number.)
    if (swap_last_hit_on) {
        swap_hits_fd = hits;
        std::uint32_t session = 0;
        std::snprintf(path, sizeof(path), "%s/session", swap_folder);
        const int mark = open(path, O_RDWR | O_CREAT, 0666);
        if (mark >= 0) {
            if (pread(mark, &session, sizeof(session), 0) != static_cast<ssize_t>(sizeof(session))) session = 0;
            session = session == 0xFFFFFFFFu ? 1 : session + 1; // (a full count starts again at 1)
            (void)SwapWriteAt(mark, &session, sizeof(session), 0);
            (void)SwapSync(mark);
            close(mark);
        } else {
            session = 1; // (the marker is still written; a session file that cannot open restarts the count)
        }
        swap_session = session;
        // (The buffer starts from the file. A store reopened in this process, after SwapCheckReset,
        // then starts from the markers on the storage and not from the ones of the session before.)
        std::memset(swap_hits, 0, sizeof(std::uint32_t) * SwapMaxSlots);
        const std::size_t wanted = static_cast<std::size_t>(swap_count) * sizeof(std::uint32_t);
        std::size_t got = 0;
        while (got < wanted) {
            const ssize_t taken = pread(hits, reinterpret_cast<char*>(swap_hits) + got, wanted - got, static_cast<off_t>(got));
            if (taken < 0 && errno == EINTR) continue;
            if (taken <= 0) break;
            got += static_cast<std::size_t>(taken);
        }
        struct stat hit_status {};
        if (fstat(hits, &hit_status) == 0 && hit_status.st_size < static_cast<off_t>(wanted))
            (void)ftruncate(hits, static_cast<off_t>(wanted)); // (zeros: no hit yet)
    }
    for (std::uint32_t slot = 0; slot < swap_count; ++slot) SwapTableInsert(swap_hashes[slot], slot);
    // 1 GiB at once and 8 GiB an hour, where Lichii has 512 MiB and 4 GiB: with those a Mario Kart
    // World session written to on request only ran out of budget at its second large load (a track's
    // textures took the 512 MiB at 22 minutes, and the next load, five minutes later, wanted more
    // than had been refilled) and ended after 29 minutes.
    swap_burst = static_cast<std::int64_t>(EnvOr("EDEN_SWAP_BURST_MIB", 1024)) << 20;
    swap_rate = (static_cast<std::int64_t>(EnvOr("EDEN_SWAP_RATE_MIB_HOUR", 8192)) << 20) / 3600;
    swap_tokens = swap_burst;
    swap_token_ns = SwapNow();
    swap_time_line_ns.store(swap_token_ns, std::memory_order_relaxed);
    // (EDEN_SWAP_UNIT_MAP) The store's slot numbers are this session's now: a store that started
    // over, or copied its hot slots to new numbers, has left every place a map recorded dead. The
    // maps that saw the old numbers are dropped by the first reader (UnitMapFor, UnitMapStore),
    // and the units they knew are worked out again.
    swap_map_epoch.fetch_add(1, std::memory_order_acq_rel);
    swap_state.store(1, std::memory_order_release);
    // (EDEN_SWAP_WRITER: the store's disk writes leave the urgent paths here. A failure to start it
    // leaves the store writing synchronously, as it did before there was a writer.)
    (void)SwapWriterStart();
    char line[400];
    const int n = std::snprintf(line, sizeof(line),
        "EDEN_SWAP on: %s holds %lluMiB from earlier sessions%s, may hold %lluMiB; burst=%lldMiB rate=%lldMiB/h writer=%d\n", swap_folder,
        (unsigned long long)(std::uint64_t{swap_carried} * SwapUnit >> 20), started_over ? " (it was full and starts over)" : "",
        (unsigned long long)(std::uint64_t{swap_limit} * SwapUnit >> 20), (long long)(swap_burst >> 20),
        (long long)((swap_rate * 3600 + (1 << 19)) >> 20), SwapWriterOn() ? 1 : 0);
    if (n > 0) Report(line);
    // (EDEN_SWAP_REUSE: what a swap-out may take when the store has no room: the slots earlier
    // sessions left that no page of this session holds, at the start all of them.)
    if (swap_reuse_on && swap_held != nullptr) {
        const int m = std::snprintf(line, sizeof(line), "EDEN_SWAP_REUSE on: free_slots=%u carried=%u cap=%u\n",
                                    static_cast<unsigned>(swap_reuse_free), static_cast<unsigned>(swap_carried),
                                    static_cast<unsigned>(swap_cap));
        if (m > 0) Report(line);
    }
    return true;
}

// May `bytes` more be written now (pack_mutex held)? `urgent`: memory was refused, not just short;
// a quarter of the burst is kept for that.
bool SwapBudget(std::size_t bytes, bool urgent) noexcept {
    const std::uint64_t now = SwapNow();
    const std::uint64_t elapsed_ms = (now - swap_token_ns) / 1000000ull;
    swap_tokens = std::min<std::int64_t>(swap_burst, swap_tokens + static_cast<std::int64_t>(elapsed_ms) * swap_rate / 1000);
    swap_token_ns += elapsed_ms * 1000000ull;
    if (swap_tokens < static_cast<std::int64_t>(bytes) + (urgent ? 0 : swap_burst / 4)) {
        swap_denied_rate.fetch_add(1, std::memory_order_relaxed);
        swap_denied_interval.fetch_add(1, std::memory_order_relaxed);
        swap_denied_bytes.fetch_add(bytes, std::memory_order_relaxed);
        std::uint64_t none = 0;
        swap_refused_since_ns.compare_exchange_strong(none, now, std::memory_order_relaxed);
        return false;
    }
    const std::uint64_t refused_since = swap_refused_since_ns.exchange(0, std::memory_order_relaxed);
    if (refused_since != 0) swap_denied_wait_ns.fetch_add(now - refused_since, std::memory_order_relaxed);
    return true;
}

// A slot of the store as it is on the storage, copied into `to` (SwapUnit bytes): false when it
// cannot be read. One slot is read, or the run that follows once the slot after the last one is
// asked for (the units of a slot of the guest's memory that went together lie in a row: the store
// only appends). `to` belongs to the caller: no later call writes it, so the bytes stay readable
// for as long as the caller keeps them.
bool SwapHeld(std::uint8_t* to, std::uint32_t slot) noexcept { // (a pending slot: copied out, a swap_batch_readers count held)
    // (EDEN_SWAP_DATA_BATCH: slots the call has not written yet are in the buffer, not on storage.
    // The copy takes a reader count, the way SwapPendingRead does, so the writer's new run cannot
    // write over the bytes while they are read; it goes straight into the caller's buffer.)
    const std::uint32_t pending_first = swap_data_first.load(std::memory_order_relaxed);
    const std::uint32_t pending_slots = swap_data_slots.load(std::memory_order_acquire);
    if (pending_slots != 0 && slot >= pending_first && slot - pending_first < pending_slots) {
        for (;;) {
            swap_batch_readers.fetch_add(1, std::memory_order_seq_cst);
            if (swap_batch_writing.load(std::memory_order_seq_cst)) {
                swap_batch_readers.fetch_sub(1, std::memory_order_seq_cst);
                sched_yield();
                continue;
            }
            // (The range read under the count: a run that a write took out of the buffer while
            // this thread waited is on the storage now.)
            const std::uint32_t first = swap_data_first.load(std::memory_order_seq_cst);
            const std::uint32_t slots = swap_data_slots.load(std::memory_order_seq_cst);
            const bool pending = slots != 0 && slot >= first && slot - first < slots;
            if (pending) std::memcpy(to, swap_batch_gather + std::size_t{slot - first} * SwapUnit, SwapUnit);
            swap_batch_readers.fetch_sub(1, std::memory_order_seq_cst);
            if (!pending) break;
            // (The copy is the caller's: the cached run in swap_check stays as it is.)
            return true;
        }
    }
    if (slot < swap_check_first || slot - swap_check_first >= swap_check_slots) {
        std::uint32_t slots =
            slot == swap_check_last + 1 ? std::min<std::uint32_t>(static_cast<std::uint32_t>(SwapUnits), swap_count - slot) : 1;
        // (A run that would reach the slots not yet on storage stops before them: the store.bin file
        // ends where they begin, and a read of them would come back short.)
        const bool truncated = pending_slots != 0 && pending_first > slot && pending_first - slot < slots;
        if (truncated) slots = pending_first - slot;
        swap_check_slots = 0;
        // (The storage read to compare against, one stage of the EDEN_SWAP_TIME line. Its count is
        // kept whether or not the timers are on, and it counts only a read that returned data: the
        // host's check reads it; only the time is conditional.)
        const std::uint64_t read_start = SwapTimersOn() ? SwapNow() : 0;
        const bool read = SwapReadAt(swap_store_fd, swap_check, std::size_t{slots} * SwapUnit, std::uint64_t{slot} * SwapUnit);
        if (read) swap_compare_reads.fetch_add(1, std::memory_order_relaxed);
        if (read_start != 0) swap_compare_read_ns.fetch_add(SwapNow() - read_start, std::memory_order_relaxed);
        if (!read) return false;
        if (truncated) {
            swap_check_slots = 0;
            swap_check_last = 0xFFFFFFFFu;
            // (No cached run for a span the buffer cut short: the next ask reads again. The bytes
            // asked for start at swap_check.)
            std::memcpy(to, swap_check, SwapUnit);
            return true;
        }
        swap_check_first = slot;
        swap_check_slots = slots;
    }
    swap_check_last = slot;
    std::memcpy(to, swap_check + std::size_t{slot - swap_check_first} * SwapUnit, SwapUnit);
    return true;
}
// One step of the index's probe from `hash`: the + 1 of a slot that names `hash`, or 0 when the
// probe ends. An empty entry ends it, and so does the table's size, so a table gone wrong (one
// hash thousands of times over, or a table with no empty entry) still ends the lookup. Both
// lookups below take this same bound (pack_mutex held).
std::uint32_t SwapProbeStep(std::uint64_t hash, std::size_t& at, std::size_t& steps) noexcept {
    while (steps < SwapTableSize && swap_table[at] != 0) {
        const std::uint32_t slot = swap_table[at];
        at = (at + 1) & (SwapTableSize - 1);
        ++steps;
        if (swap_hashes[slot - 1] == hash) return slot;
    }
    return 0;
}
// The store slot the index names for `hash`, + 1; 0 when it names none (pack_mutex held). It reads
// the index in memory only, never store.bin.
std::uint32_t SwapResolve(std::uint64_t hash) noexcept {
    std::size_t at = hash & (SwapTableSize - 1), steps = 0;
    return SwapProbeStep(hash, at, steps);
}
// EDEN_SWAP_LAST_HIT: the marker of a store slot this session found or appended (pack_mutex held).
// A slot is written once per session. A failed marker write leaves the old marker and does not end
// the session: the marker is metadata for the copy at launch, never for the lookup.
void SwapMarkHit(std::uint32_t slot) noexcept {
    if (!swap_last_hit_on || swap_hits == nullptr || swap_hits_fd < 0 || slot >= swap_count) return;
    if (swap_hits[slot] == swap_session) return;
    // (The buffer takes the marker only after the file does, so a failed write is tried again at
    // the next hit of this session and never looks like one last-hit.bin holds.)
    if (SwapWriteAt(swap_hits_fd, &swap_session, sizeof(swap_session), std::uint64_t{slot} * sizeof(swap_session))) {
        swap_hits[slot] = swap_session;
        swap_last_hit_writes.fetch_add(1, std::memory_order_relaxed);
    }
}
// The slot of the store that holds these 64 KiB, + 1; 0 when none does (pack_mutex held).
std::uint32_t SwapFind(const std::uint8_t* bytes, std::uint64_t hash) noexcept {
    std::uint8_t held[SwapUnit]; // (this call's copy: no other call writes it)
    std::uint64_t second = 0;    // the unit's second hash, made when a verified slot first asks for it
    bool have_second = false;
    // A slot verified this session whose second hash is the unit's: equal, with no read (EDEN_SWAP_SECOND_HASH).
    const auto matches_unread = [&](std::uint32_t slot) noexcept {
        if (!swap_second_hash_on || swap_verified[slot] == 0) return false;
        if (!have_second) {
            second = Eden::SwapVerify::SecondHash(bytes, SwapUnit);
            have_second = true;
        }
        return Eden::SwapVerify::SameWithoutRead(true, swap_second[slot], second);
    };
    // The slot's bytes were read and equal the unit's: its second hash is kept from now on.
    const auto mark_verified = [&](std::uint32_t slot) noexcept {
        if (!swap_second_hash_on) return;
        if (!have_second) {
            second = Eden::SwapVerify::SecondHash(bytes, SwapUnit);
            have_second = true;
        }
        swap_second[slot] = second;
        swap_verified[slot] = 1;
    };
    if (swap_hash_resolve_on) {
        // EDEN_SWAP_HASH_RESOLVE: the hash is resolved before the store is read. A hash the index
        // does not name costs no read; one it names costs one, and the bytes are compared before
        // the slot is reused.
        const std::uint32_t slot = SwapResolve(hash);
        if (slot == 0) {
            swap_resolve_absent.fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
        // (The first slot the hash names is the one read. Bytes that differ there end the lookup:
        // an index gone wrong leaves the unit to be appended anew, as SwapTableInsert's slots are.
        // That trades the reuse of a later slot that shares the hash for the one read: the switch
        // is a win only where the index names one hash for more than one slot.)
        if (matches_unread(slot - 1)) {
            swap_second_hash_skips.fetch_add(1, std::memory_order_relaxed);
        } else {
            if (!SwapHeld(held, slot - 1) || std::memcmp(held, bytes, SwapUnit) != 0) return 0;
            mark_verified(slot - 1);
        }
        swap_resolve_hits.fetch_add(1, std::memory_order_relaxed);
        SwapHeldMark(slot - 1); // (EDEN_SWAP_REUSE: a page of this session may hold it now)
        return slot;
    }
    unsigned others = 0;
    std::size_t at = hash & (SwapTableSize - 1), steps = 0;
    while (const std::uint32_t slot = SwapProbeStep(hash, at, steps)) {
        if (matches_unread(slot - 1)) {
            swap_second_hash_skips.fetch_add(1, std::memory_order_relaxed);
            SwapHeldMark(slot - 1);
            return slot;
        }
        if (SwapHeld(held, slot - 1) && std::memcmp(held, bytes, SwapUnit) == 0) {
            mark_verified(slot - 1);
            SwapHeldMark(slot - 1);
            return slot;
        }
        // (Each of those is a read of the storage. A hash that many slots have and none matches
        // says nothing: an index gone wrong, see SwapTableInsert.)
        if (++others == 8) break;
    }
    return 0;
}
// The call's index entries, in one write (pack_mutex held; the caller is the outer batch). Every
// data write the call made comes before it, so a slot's bytes are on the storage before index.bin
// names it; a crash between the two loses only those entries, and no slot is read without one.
void SwapFlushIndex() noexcept {
    if (!swap_batch_pending) return;
    swap_batch_pending = false;
    // (EDEN_SWAP_DATA_BATCH: a failed data write leaves its slots' bytes out of store.bin. The
    // index does not name them then: a slot with no entry is never read.)
    if (swap_data_kept) return;
    const std::uint32_t count = swap_count - swap_batch_first;
    if (count == 0) return;
    // AC 3: an index entry goes to index.bin only after the data of every slot below it is in
    // store.bin. An append of this call may be queued at the writer (EDEN_SWAP_WRITER), under
    // these entries: its data write finishes before they are written.
    if (SwapWriterOn() && !swap_writer->WaitBelow(swap_count, 2000)) {
        SwapOff("a queued write did not finish");
        return;
    }
    const std::uint64_t start = SwapNow();
    const bool wrote = SwapWriteAt(swap_index_fd, swap_hashes + swap_batch_first, std::size_t{count} * sizeof(std::uint64_t),
                                   std::uint64_t{swap_batch_first} * sizeof(std::uint64_t));
    const std::uint64_t took = SwapNow() - start;
    // (The count is kept whether or not the timers are on: the check reads it.)
    swap_write_ns.fetch_add(took, std::memory_order_relaxed);
    swap_index_write_ns.fetch_add(took, std::memory_order_relaxed);
    swap_index_writes.fetch_add(1, std::memory_order_relaxed);
    if (!wrote) SwapOff("a write failed");
}
// One call's batch (EDEN_SWAP_INDEX_BATCH): closed, and so flushed, before the lock it was opened
// under is released.
class SwapIndexBatch {
public:
    SwapIndexBatch() noexcept {
        if (!swap_index_batch_on) return;
        ++swap_batch_depth;
        open = true;
    }
    ~SwapIndexBatch() noexcept { Finish(); }
    SwapIndexBatch(const SwapIndexBatch&) = delete;
    SwapIndexBatch& operator=(const SwapIndexBatch&) = delete;

private:
    void Finish() noexcept {
        if (!open) return;
        open = false;
        if (--swap_batch_depth != 0) return; // (an outer batch writes the entries)
        SwapFlushIndex();
    }
    bool open = false;
};
// One call's data batch (EDEN_SWAP_DATA_BATCH): the bytes of every store slot the call appends are
// gathered and written to store.bin in one pwrite when the outermost batch closes, before the lock
// it was opened under is released. It is opened after SwapIndexBatch where both are used, so its
// write comes before the index write (destruction is in reverse order). With EDEN_SWAP_INDEX_BATCH
// off the entries still wait for this write: a slot's data comes before the index that names it.
class SwapDataBatch {
public:
    SwapDataBatch() noexcept {
        if (!swap_data_batch_on) return;
        ++swap_data_batch_depth;
        open = true;
    }
    ~SwapDataBatch() noexcept { Finish(); }
    SwapDataBatch(const SwapDataBatch&) = delete;
    SwapDataBatch& operator=(const SwapDataBatch&) = delete;

private:
    void Finish() noexcept {
        if (!open) return;
        open = false;
        if (--swap_data_batch_depth != 0) return; // (an outer batch writes the data)
        SwapWritePending();
        if (!SwapIndexBatchOpen()) SwapFlushIndex();
    }
    bool open = false;
};

// `count` units in a row, appended as as many slots: the first slot + 1, or 0 when the write failed
// (pack_mutex held; the budget and the store's room were asked before). With EDEN_SWAP_WRITER and a
// `deferred` (a swap-out that gives its block up), the writes go to the writer thread and this
// returns before they are done: `deferred->queued` says so.
std::uint32_t SwapAppend(const std::uint8_t* bytes, const std::uint64_t* hashes, std::size_t count,
                         SwapDeferred* deferred = nullptr) noexcept {
    const std::uint32_t first = swap_count;
    // The bytes, then their hashes: a slot counts when both are there. With a batch open the hashes
    // wait for the call's one index write (SwapIndexBatch), which comes after every data write of
    // the call and before the lock is released. A data batch (EDEN_SWAP_DATA_BATCH) writes the bytes
    // at the call's end, so it defers the index entries too, even with EDEN_SWAP_INDEX_BATCH off.
    const bool timers = SwapTimersOn();
    const bool data_batch = SwapDataBatchOpen();
    bool written = false;
    bool batch = false;
    bool bytes_written = true, index_written = true;
    if (deferred != nullptr && SwapWriterOn()) {
        // The block goes up before the writes: what comes back waits for the data write (AC 3), and
        // the writer gives the block back only after the data write and the index write (AC 2). The
        // data first, so a crash between the two leaves the index shorter than the store, which
        // SwapStart already ignores: the tail is found again from the store's own size.
        std::uint64_t waited = 0;
        EdenSwapWriter::Job* const job = swap_writer->Claim(&waited);
        if (job != nullptr) {
            swap_queue_waits.fetch_add(1, std::memory_order_relaxed);
            swap_queue_wait_ns.fetch_add(waited, std::memory_order_relaxed);
            std::uint64_t most = swap_queue_wait_max_ns.load(std::memory_order_relaxed);
            while (waited > most && !swap_queue_wait_max_ns.compare_exchange_weak(most, waited, std::memory_order_relaxed)) {}
            std::uint8_t* const copy = swap_writer_bytes + job->index * SparseSlot;
            std::memcpy(copy, bytes, count * SwapUnit);
            std::memcpy(swap_writer_hashes + job->index * SwapUnits, hashes, count * sizeof(std::uint64_t));
            job->first = first;
            job->count = static_cast<std::uint32_t>(count);
            job->bytes = copy;
            job->data_size = count * SwapUnit;
            job->data_offset = std::uint64_t{first} * SwapUnit;
            job->hashes = swap_writer_hashes + job->index * SwapUnits;
            job->index_size = count * sizeof(std::uint64_t);
            job->index_offset = std::uint64_t{first} * sizeof(std::uint64_t);
            job->release = deferred->release;
            job->keep = deferred->keep;
            swap_restores[job->index] = deferred->restore != nullptr ? *deferred->restore : SwapSlotRestore{};
            deferred->queued = true;
            swap_writer->Publish(job);
            written = true;
        }
        // (No job: the ring was stopped. The synchronous write below stands in.)
    }
    if (!written) {
        batch = SwapIndexBatchOpen() || data_batch;
    // (EDEN_SWAP_DATA_BATCH: a failed data write keeps the buffer for readers and ends swapping.
    // No append writes again then: its bytes would reach store.bin with no index entry. Without
    // the switch this does not apply: a direct write that failed leaves the next append to try
    // its own, as it did before the switch.)
    if (data_batch && swap_data_kept) return 0;
    // The slots the call appends land side by side: gather this append's bytes for the call's one
    // write (EDEN_SWAP_DATA_BATCH). When the buffer fills before this append, its slots go out in
    // their write, and the call gathers this append (and those after it) as the next run.
    bool gathered = false;
    if (data_batch && !swap_data_kept && swap_batch_gather != nullptr) {
        std::uint32_t held = swap_data_slots.load(std::memory_order_acquire);
        if (held + count > SwapBatchSlots) {
            // (The append does not fit what the buffer has left: its gathered slots go out now.)
            char line[160];
            const int length = std::snprintf(line, sizeof(line),
                "EDEN_SWAP_DATA_BATCH: an append of %zu slot(s) does not fit the buffer's %u (%u held); it goes out now\n",
                count, static_cast<unsigned>(SwapBatchSlots), static_cast<unsigned>(held));
            if (length > 0) Report(line);
            SwapWritePending(); // (the buffer is full: its slots go out now)
            held = swap_data_slots.load(std::memory_order_acquire); // (0 once written)
        }
        if (!swap_data_kept && count <= SwapBatchSlots) {
            held = swap_data_slots.load(std::memory_order_acquire);
            // (A run at the buffer's start writes over slots the last run published, so no reader
            // may be in the buffer while it does. A run after them leaves their bytes alone.)
            const bool at_start = held == 0;
            if (at_start) {
                SwapBatchBeginWrite();
                swap_data_first.store(first, std::memory_order_seq_cst);
            }
            std::memcpy(swap_batch_gather + std::size_t{held} * SwapUnit, bytes, count * SwapUnit);
            swap_data_slots.store(held + static_cast<std::uint32_t>(count), std::memory_order_seq_cst);
            if (at_start) SwapBatchEndWrite();
            gathered = true;
        }
    }
    if (!gathered) {
        if (data_batch && !swap_data_kept && swap_batch_gather != nullptr) SwapWritePending(); // (the buffer is full)
        const std::uint64_t start = SwapNow();
        bytes_written = SwapWriteAt(swap_store_fd, bytes, count * SwapUnit, std::uint64_t{first} * SwapUnit);
        const std::uint64_t bytes_done = SwapNow();
        // (The counts are kept whether or not the timers are on: the check reads them; only the times
        // are conditional.)
        swap_data_writes.fetch_add(1, std::memory_order_relaxed);
        if (bytes_written) swap_data_slots_written.fetch_add(count, std::memory_order_relaxed);
        else swap_data_slots_failed.fetch_add(count, std::memory_order_relaxed);
        if (timers) swap_data_write_ns.fetch_add(bytes_done - start, std::memory_order_relaxed);
        bool index_written = true;
        if (bytes_written && !batch && SwapWriterOn()) {
            // AC 3: an earlier append may still be queued at the writer, below this slot: this
            // thread writes the index itself, so it waits for that data write first. (A batch
            // waits in SwapIndexBatch::Finish, where its one index write happens.)
            index_written = swap_writer->WaitBelow(first, 2000);
        }
        const std::uint64_t index_start = SwapNow(); // (the wait above is no write: no stage time)
        if (bytes_written && index_written && !batch) {
            index_written = SwapWriteAt(swap_index_fd, hashes, count * sizeof(std::uint64_t),
                                        std::uint64_t{first} * sizeof(std::uint64_t));
            const std::uint64_t end = SwapNow();
            swap_index_writes.fetch_add(1, std::memory_order_relaxed);
            if (timers) swap_index_write_ns.fetch_add(end - index_start, std::memory_order_relaxed);
            swap_write_ns.fetch_add(end - start, std::memory_order_relaxed);
        } else {
            swap_write_ns.fetch_add(bytes_done - start, std::memory_order_relaxed);
        }
        if (!(bytes_written && index_written)) return 0;
    }
    }
    if (batch && !swap_batch_pending) {
        swap_batch_pending = true;
        swap_batch_first = first;
    }
    for (std::size_t i = 0; i < count; ++i) {
        swap_hashes[first + i] = hashes[i];
        if (swap_second_hash_on) swap_verified[first + i] = 0;
        SwapTableInsert(hashes[i], first + static_cast<std::uint32_t>(i));
    }
    swap_count += static_cast<std::uint32_t>(count);
    swap_tokens -= static_cast<std::int64_t>(count * SwapUnit);
    swap_written.fetch_add(count * SwapUnit, std::memory_order_relaxed);
    swap_appended.fetch_add(count, std::memory_order_relaxed);
    swap_hashed_units.fetch_add(count, std::memory_order_relaxed);
    swap_appends.fetch_add(1, std::memory_order_relaxed);
    return first + 1;
}

// EDEN_SWAP_REUSE: `count` store slots of earlier sessions, side by side, that no page of this
// session holds: the first + 1, or 0 when there is no such run (pack_mutex held). A slot this
// session found ends a run: a page may hold it, and its bytes are its own. The search reads the
// held bytes of the slots earlier sessions left (at most 256 KiB), and the write that follows marks
// the ones it took, so the next search skips them.
std::uint32_t SwapReuseFind(std::uint32_t count) noexcept {
    if (!swap_reuse_on || swap_held == nullptr || count == 0) return 0;
    for (std::uint32_t at = 0; at + count <= swap_carried; ++at) {
        std::uint32_t free_run = 0;
        while (free_run < count && swap_held[at + free_run] == 0) ++free_run;
        if (free_run == count) return at + 1;
        at += free_run; // (the slot that ended the run is held: the loop's ++ goes past it)
    }
    return 0;
}

// EDEN_SWAP_REUSE: `count` units into the store slots of an earlier session that begin at `first`
// (0-based), the data in one write and then the index, as an append does (pack_mutex held). The
// slots' old hashes go, so their content is no longer found, and their bytes and hash are the new
// ones now. store.bin and index.bin keep their size and their format. Returns the first slot + 1,
// or 0 when a write failed.
std::uint32_t SwapWriteReused(const std::uint8_t* bytes, const std::uint64_t* hashes, std::size_t count,
                              std::uint32_t first) noexcept {
    if (!swap_reuse_on || swap_held == nullptr || count == 0) return 0;
    if (static_cast<std::uint64_t>(first) + count > swap_carried) return 0; // (only an earlier slot goes)
    const bool timers = SwapTimersOn();
    const std::uint64_t start = SwapNow();
    const bool bytes_written = SwapWriteAt(swap_store_fd, bytes, count * SwapUnit, std::uint64_t{first} * SwapUnit);
    const std::uint64_t bytes_done = SwapNow();
    swap_data_writes.fetch_add(1, std::memory_order_relaxed);
    if (bytes_written) swap_data_slots_written.fetch_add(count, std::memory_order_relaxed);
    else swap_data_slots_failed.fetch_add(count, std::memory_order_relaxed);
    if (timers) swap_data_write_ns.fetch_add(bytes_done - start, std::memory_order_relaxed);
    // (The data comes before the index that names it, as for an append: a crash between the two
    // leaves the old entry, and a lookup compares bytes, so it never takes the new ones for the
    // old content. With EDEN_SWAP_WRITER an append below this slot may still be queued.)
    bool index_written = bytes_written;
    if (bytes_written && SwapWriterOn()) index_written = swap_writer->WaitBelow(first, 2000);
    if (index_written) {
        index_written = SwapWriteAt(swap_index_fd, hashes, count * sizeof(std::uint64_t),
                                    std::uint64_t{first} * sizeof(std::uint64_t));
        swap_index_writes.fetch_add(1, std::memory_order_relaxed);
    }
    const std::uint64_t end = SwapNow();
    swap_write_ns.fetch_add(end - start, std::memory_order_relaxed);
    if (!bytes_written || !index_written) return 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t slot = first + static_cast<std::uint32_t>(i);
        SwapTableRemove(swap_hashes[slot], slot);
        swap_hashes[slot] = hashes[i];
        if (swap_second_hash_on) swap_verified[slot] = 0;
        SwapTableInsert(hashes[i], slot);
        swap_held[slot] = 1; // (a page of this session holds it now)
    }
    swap_tokens -= static_cast<std::int64_t>(count * SwapUnit);
    swap_written.fetch_add(count * SwapUnit, std::memory_order_relaxed);
    swap_appended.fetch_add(count, std::memory_order_relaxed);
    swap_hashed_units.fetch_add(count, std::memory_order_relaxed);
    swap_appends.fetch_add(1, std::memory_order_relaxed);
    return first + 1;
}

// (pack_mutex held) The budget or the store's room refused a slot's writes: the caller stops asking for more.
bool swap_refused = false;
// Which of the two said no last (pack_mutex held): the store's room, or its budget. The keeper
// reports it as end=room or end=budget.
bool swap_refused_room = false;
// How a slot may go to the store: only if that writes nothing (all of it is there already); with
// writes while the budget keeps its part for failed allocations; with writes down to its last byte.
enum class SwapWrites { None, Budget, Urgent };
// Slots in 64 KiB units ("Units", further down; the host's check below uses these): what a unit's
// record in swap_units says besides a slot of the store + 1.
constexpr std::uint32_t UnitZero = SwapZeroUnit, UnitHere = 0x40000000u, UnitPacked = 0x80000000u, UnitIndex = 0x3FFFFFFFu;
constexpr std::size_t UnitPackMax = SwapUnit * 3 / 4; // (Lichii's: 48 of 64 KiB)
bool UnitZstdStart() noexcept;
std::size_t UnitsOut(const std::uint8_t* bytes, std::uint32_t mask, std::uint32_t* units, std::uint16_t* sizes,
                     std::uint8_t* packed, std::size_t used, SwapWrites writes, bool* wrote, UnitMemo* memo = nullptr,
                     std::uint64_t* memo_values = nullptr, std::uint32_t* late = nullptr,
                     std::uint32_t map_epoch = 0, Eden::SwapUnitMap::Map* map = nullptr) noexcept;
// What the store holds of the slot after a pack, for the units in `mask` (EDEN_SWAP_UNIT_MAP).
// `epoch`: the store's epoch the caller read before it planned the units (the value UnitsOut took).
// False when that value names no store that is here now, or the map's epoch is not it: nothing is
// recorded, and the map was dropped and stamped for the store that is here.
bool UnitMapStore(Eden::SwapUnitMap::Map* map, const std::uint32_t* records, std::uint32_t mask,
                  std::uint32_t epoch) noexcept;
// The slot's per-unit map, or null (EDEN_SWAP_UNIT_MAP; "Units" further down), and the map table
// itself (made by a pack pass, freed when the service stops and by the host's check). A map taken
// from UnitMapFor is held until UnitMapLeave, which the caller makes when it is done with the map.
Eden::SwapUnitMap::Map* UnitMapFor(std::size_t slot) noexcept;
void UnitMapLeave() noexcept;
// A map taken from UnitMapFor, released when the reader is done with it (the caller's scope: the
// slot's locked region). A replaced table waits for the reader count to fall to 0; the reader that
// leaves last only marks a reclaim as due, and the next point that may free frees the table.
struct UnitMapScope {
    Eden::SwapUnitMap::Map* const map;
    explicit UnitMapScope(Eden::SwapUnitMap::Map* taken) noexcept : map(taken) {}
    ~UnitMapScope() noexcept {
        if (map != nullptr) UnitMapLeave();
    }
    UnitMapScope(const UnitMapScope&) = delete;
    UnitMapScope& operator=(const UnitMapScope&) = delete;
};
bool UnitMapMake(std::size_t slots) noexcept;
// (EDEN_SWAP_UNIT_MAP) The store started over after `epoch` was read: every place the map holds
// names bytes of a store that is gone. The map is dropped and stamped with the store's epoch, and
// the places it knew are counted (unit_map_stale). True when it was dropped. The caller holds the
// slot's lock and pack_mutex (PackSlotUnits, UnitsEvict); the host check drives it as well.
bool UnitMapAbandon(Eden::SwapUnitMap::Map* map, std::uint32_t epoch) noexcept;
void UnitMapReclaim() noexcept;
void UnitMapFree() noexcept;
// (Declared with the map table, further down. The host check runs before that and reads both: the
// reclaim the last reader marked, and how many tables were freed, which it counts.)
extern std::atomic<bool> unit_map_reclaim_due;
extern std::atomic<std::uint64_t> unit_map_tables_freed;
bool UnitFill(std::uint8_t* to, std::uint32_t record, std::uint16_t size, const std::uint8_t* piece) noexcept;
// The 2 MiB at `at` (readable, and written by no one meanwhile) into the store: `units` gets the
// slot + 1 of each of its 64 KiB, SwapZeroUnit for those of zeroes. False when the slot stays as
// it is: it needs writes that `writes`, the budget or the store's room do not allow, or one failed
// (swapping then ends). pack_mutex held. `deferred`: the append may go to the writer thread (see
// SwapAppend); its `queued` says whether it did.
// `memo`, `memo_values` (EDEN_SWAP_MEMO with EDEN_SWAP_MEMO_SLOT; null without them): the memo of the
// slot at `at` and its 32 values, as UnitsOut has them. The caller holds the slot's lock and the
// slot is Idle: it was Idle, under that memo's rules, since the memo was made. Only `hashed` and
// `found` are made and used here (zstd is not asked); a unit of zeroes loses its memo.
bool SwapOutSlot(std::uintptr_t at, std::uint32_t* units, SwapWrites writes, SwapDeferred* deferred = nullptr,
                 UnitMemo* memo = nullptr, std::uint64_t* memo_values = nullptr) noexcept {
    const auto* const bytes = reinterpret_cast<const std::uint8_t*>(at);
    std::uint64_t hashes[SwapUnits];
    std::size_t fresh = 0, found = 0, zeroes = 0;
    if (memo_values == nullptr) memo = nullptr;
    const bool trust = memo != nullptr && UnitMemoMode() == 1;
    const bool check = memo != nullptr && UnitMemoMode() == 2;
    std::uint64_t hash_skips = 0, find_skips = 0, stale = 0;
    const auto count_memo = [&]() noexcept {
        if (memo == nullptr) return;
        swap_memo_hash_skips.fetch_add(hash_skips, std::memory_order_relaxed);
        swap_memo_find_skips.fetch_add(find_skips, std::memory_order_relaxed);
        swap_memo_stale.fetch_add(stale, std::memory_order_relaxed);
    };
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        const std::uint32_t bit = 1u << unit;
        const std::uint8_t* const here = bytes + unit * SwapUnit;
        const bool known_hash = memo != nullptr && (memo->hashed & bit) != 0;
        const bool known_found = memo != nullptr && (memo->found & bit) != 0;
        // (EDEN_SWAP_MEMO_PACK: the unit's value may become a hash or a store slot below, never a size.)
        if (memo != nullptr) memo->packs &= ~bit;
        if (SwapUnitZero(here)) {
            units[unit] = SwapZeroUnit;
            ++zeroes;
            if (memo != nullptr) {
                // (The memo never knows a unit of zeroes: one that it knows has been written.)
                if (known_hash || known_found || (memo->raw & bit) != 0) ++stale;
                memo->raw &= ~bit;
                memo->hashed &= ~bit;
                memo->found &= ~bit;
            }
            continue;
        }
        const std::uint64_t value = known_hash || known_found ? memo_values[unit] : 0;
        const bool value_is_slot = known_found && value != 0 && value <= swap_count;
        if (trust && value_is_slot) {
            // The store holds these bytes there: they were compared, or appended, when the memo was made.
            units[unit] = static_cast<std::uint32_t>(value);
            ++found;
            ++hash_skips;
            ++find_skips;
            continue;
        }
        if (trust && known_hash) {
            hashes[unit] = value;
            ++hash_skips;
        } else {
            hashes[unit] = SwapTimedHash(here);
        }
        units[unit] = SwapFind(here, hashes[unit]);
        if (check) {
            if (known_hash && value != hashes[unit]) ++stale;
            if (known_found) {
                // (By its bytes: the store may hold them in two slots, and the lookup names the other.)
                std::uint8_t held[SwapUnit];
                const bool held_ok = value_is_slot && SwapHeld(held, static_cast<std::uint32_t>(value - 1));
                if (!held_ok || std::memcmp(held, here, SwapUnit) != 0) ++stale;
            }
        }
        if (memo != nullptr) {
            if (units[unit] != 0) {
                memo_values[unit] = units[unit];
                memo->found |= bit;
                memo->hashed &= ~bit;
            } else {
                memo_values[unit] = hashes[unit];
                memo->hashed |= bit;
                memo->found &= ~bit;
            }
        }
        if (units[unit] != 0) {
            ++found;
            continue;
        }
        if (writes == SwapWrites::None) {
            swap_missed.fetch_add(1, std::memory_order_relaxed);
            count_memo();
            return false;
        }
        ++fresh;
    }
    count_memo();
    if (fresh != 0) {
        // (EDEN_SWAP_REUSE: a store with no room for the new units takes the slots earlier sessions
        // left and that no page of this session holds. They are found once the units are gathered.)
        const bool room = swap_count + fresh <= swap_limit;
        if (!room && !swap_reuse_on) {
            swap_full.fetch_add(1, std::memory_order_relaxed);
            swap_refused = true;
            swap_refused_room = true;
            return false;
        }
        // The new units go in one write, side by side in the slot's order. Each run of them used to
        // be a write of its own, and a write costs 5 ms whatever its size: late in an hour of Mario
        // Kart World, when the store has most units of a slot and the new ones lie scattered
        // between them, 971 MiB took 85 s to write (11 MiB a second, where whole slots go at 190),
        // with frames of 10 to 29 s while a load waited for them.
        std::uint64_t gathered[SwapUnits];
        std::uint8_t place[SwapUnits], twin[SwapUnits]; // of a new unit: its place in the write; the unit it repeats
        std::size_t count = 0;
        for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
            twin[unit] = 0xFF;
            if (units[unit] != 0) continue;
            // Two units of this slot with the same bytes: the second is the first's slot.
            for (std::size_t earlier = 0; earlier < unit; ++earlier) {
                if (units[earlier] != 0 || twin[earlier] != 0xFF || hashes[earlier] != hashes[unit] ||
                    std::memcmp(bytes + earlier * SwapUnit, bytes + unit * SwapUnit, SwapUnit) != 0)
                    continue;
                twin[unit] = static_cast<std::uint8_t>(earlier);
                break;
            }
            if (twin[unit] != 0xFF) continue;
            place[unit] = static_cast<std::uint8_t>(count);
            gathered[count] = hashes[unit];
            std::memcpy(swap_gather + count * SwapUnit, bytes + unit * SwapUnit, SwapUnit);
            ++count;
        }
        // (EDEN_SWAP_REUSE) With no room, the units go into a run of slots that earlier sessions
        // left and that no page of this session holds; the planner is not asked then, because the
        // offset is not the store's count.
        const std::uint32_t reused = room ? 0 : SwapReuseFind(static_cast<std::uint32_t>(count));
        if (!room && reused == 0) {
            swap_full.fetch_add(1, std::memory_order_relaxed);
            swap_refused = true;
            swap_refused_room = true;
            return false;
        }
        // (The budget comes after the room: a store with no room and no slot to reuse is refused by
        // its size, and takes no budget token for a write it does not make.)
        if (!SwapBudget(fresh * SwapUnit, writes == SwapWrites::Urgent)) {
            swap_refused = true;
            swap_refused_room = false;
            return false;
        }
        // EDEN_SWAP_PLAN: the slot table goes to the pure planner (src/swap_plan.h), which gives the
        // plan back: this slot as the victim, the store's offset for its new units, and each unit's
        // place. The planner runs here, under pack_mutex, and makes no console call, reads no guest's
        // memory and touches no store; the lock keeps the three steps the plan needs (issue #25).
        Eden::SwapPlan::WritePlan plan;
        if (swap_plan_on && reused == 0) {
            Eden::SwapPlan::SlotEntry slot_entry;
            slot_entry.may_swap = true;
            for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
                if (units[unit] == SwapZeroUnit) slot_entry.unit[unit] = {Eden::SwapPlan::Unit::Zero, 0};
                else if (units[unit] != 0) slot_entry.unit[unit] = {Eden::SwapPlan::Unit::Hit, units[unit]};
                else if (twin[unit] != 0xFF) slot_entry.unit[unit] = {Eden::SwapPlan::Unit::Twin, twin[unit]};
                else slot_entry.unit[unit] = {Eden::SwapPlan::Unit::New, 0};
            }
            const Eden::SwapPlan::SlotTable table{&slot_entry, 1};
            plan = Eden::SwapPlan::Plan(table, swap_count);
            swap_plan_slots.fetch_add(1, std::memory_order_relaxed);
            swap_plan_hits.fetch_add(plan.hits, std::memory_order_relaxed);
            swap_plan_new_units.fetch_add(plan.new_units, std::memory_order_relaxed);
        }
        const std::uint32_t first = reused != 0 ? SwapWriteReused(swap_gather, gathered, count, reused - 1)
                                                : SwapAppend(swap_gather, gathered, count, deferred);
        if (first == 0) {
            SwapOff("a write failed");
            return false;
        }
        if (swap_plan_on && reused == 0) {
            // The plan reserved the offset, and the lock did not move the store's count between the
            // plan and the append: the append's first slot is the plan's own. A difference is a defect.
            if (plan.empty() || plan.offset + 1 != first || plan.new_units != count) {
                SwapOff("the plan and the append disagree");
                return false;
            }
            std::uint32_t appended = 0;
            for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
                if (units[unit] == 0) appended |= 1u << unit;
                units[unit] = plan.units[unit];
            }
            // (The units the plan placed are in the store now: for the memo below.)
            for (std::size_t unit = 0; unit < SwapUnits; ++unit)
                if ((appended >> unit & 1) != 0) twin[unit] = 0xFE;
        } else {
            for (std::size_t unit = 0; unit < SwapUnits; ++unit)
                if (units[unit] == 0 && twin[unit] == 0xFF) {
                    units[unit] = first + place[unit];
                    twin[unit] = 0xFE; // (appended now: for the memo below)
                }
            for (std::size_t unit = 0; unit < SwapUnits; ++unit)
                if (twin[unit] < SwapUnits) units[unit] = units[twin[unit]];
        }
        if (memo != nullptr) {
            // The store holds them now: appended, or the same bytes as one that was (compared above).
            for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
                if (twin[unit] == 0xFF) continue;
                memo_values[unit] = units[unit];
                memo->found |= 1u << unit;
                memo->hashed &= ~(1u << unit);
            }
        }
    }
    // (EDEN_SWAP_LAST_HIT: every unit that ended in the store this call, found, taken from the memo
    // or appended, takes this session's marker.)
    if (swap_last_hit_on)
        for (std::size_t unit = 0; unit < SwapUnits; ++unit)
            if (units[unit] != 0 && units[unit] <= swap_count) SwapMarkHit(units[unit] - 1);
    swap_found.fetch_add(found, std::memory_order_relaxed);
    swap_zero_units.fetch_add(zeroes, std::memory_order_relaxed);
    swap_hashed_units.fetch_add(found + zeroes, std::memory_order_relaxed);
    return true;
}

// A slot's 2 MiB from the store into `view` (a fault handler: no lock, the store's slots never
// change): false when they did not come back as they went.
bool SwapReadSlot(void* view, const std::uint32_t* units, std::uint64_t hash) noexcept {
    const std::uint64_t start = SwapNow();
    auto* const to = static_cast<std::uint8_t*>(view);
    bool ok = true;
    for (std::size_t unit = 0; unit < SwapUnits && ok;) {
        if (units[unit] == SwapZeroUnit) {
            std::memset(to + unit * SwapUnit, 0, SwapUnit);
            ++unit;
            continue;
        }
        ok = units[unit] != 0;
        // (EDEN_SWAP_DATA_BATCH: a slot the call has not written yet is in the buffer.)
        if (ok && SwapPendingRead(to + unit * SwapUnit, units[unit] - 1)) {
            ++unit;
            continue;
        }
        // Units that went together lie in a row in the store: read in one call. (A run stops where
        // the slots the call has not written start.) A unit whose write the writer still holds
        // (EDEN_SWAP_WRITER) comes first: this is a fault handler, and it waits there.
        std::size_t end = unit + 1;
        while (end < SwapUnits && units[end] != SwapZeroUnit && units[end] == units[end - 1] + 1 &&
               !SwapDataPending(units[end] - 1))
            ++end;
        bool written = ok;
        for (std::size_t each = unit; each < end && written; ++each) written = SwapWriterDataWritten(units[each] - 1);
        ok = written &&
             SwapReadAt(swap_store_fd, to + unit * SwapUnit, (end - unit) * SwapUnit, std::uint64_t{units[unit] - 1} * SwapUnit);
        unit = end;
    }
    ok = ok && FullHash(reinterpret_cast<std::uintptr_t>(view), SparseSlot) == hash;
    const std::uint64_t took = SwapNow() - start;
    swap_reads.fetch_add(1, std::memory_order_relaxed);
    swap_read_ns.fetch_add(took, std::memory_order_relaxed);
    std::uint64_t most = swap_read_max_ns.load(std::memory_order_relaxed);
    while (took > most && !swap_read_max_ns.compare_exchange_weak(most, took, std::memory_order_relaxed)) {}
    RaiseMax(swap_frame_fault_read_max_ns, took);
    return ok;
}

// Per slot of the guest's range, the store's slot + 1 of each of its units while the store has its
// bytes (PackedSlot::swap; made with the packed table, under the slot's lock afterwards).
std::uint32_t* swap_units = nullptr;

// Forgets a slot's packed data, in the packed store or in the swap store (the slot is locked).
void UnitForget(std::size_t slot) noexcept;
void ForgetPacked(std::size_t slot) noexcept {
    UnitMemoForget(slot); // (EDEN_SWAP_MEMO)
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    if (table == nullptr) return;
    if (table[slot].units) {
        UnitForget(slot);
        return;
    }
    if (table[slot].swap != 0) { // (its units stay where they are: the store is found by contents)
        swap_slots.fetch_sub(1, std::memory_order_relaxed);
    } else if (table[slot].data != nullptr) {
        packed_count.fetch_sub(1, std::memory_order_relaxed);
        packed_bytes.fetch_sub(table[slot].size, std::memory_order_relaxed);
        StoreRelease(table[slot].data, table[slot].size);
    }
    table[slot] = {};
}
// The swap store holds the slot's bytes (a Packed slot's only copy, or a Clean or Idle slot's second).
bool InSwap(std::size_t slot) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    return table != nullptr && table[slot].swap != 0;
}

#ifndef PS5_NATIVE
extern std::mutex pack_mutex;
// The host's check: a block the writer gave back (EDEN_SWAP_WRITER), and the one it gave back last.
std::atomic<std::int64_t> swap_check_released{-1};
void SwapCheckRelease(std::int64_t physical) noexcept { swap_check_released.store(physical); }
// The host's check (below): the store as a session that has not started finds it.
void SwapCheckReset() noexcept {
    // (The writer first: its thread writes through these files' descriptors.)
    if (swap_writer != nullptr) {
        swap_writer->Stop();
        delete swap_writer;
        swap_writer = nullptr;
    }
    swap_writer_on.store(false, std::memory_order_release);
    if (swap_store_fd >= 0) close(swap_store_fd);
    if (swap_index_fd >= 0) close(swap_index_fd);
    if (swap_hits_fd >= 0) close(swap_hits_fd);
    swap_store_fd = swap_index_fd = swap_hits_fd = -1;
    // (The markers are this session's view of last-hit.bin. A reset ends the session, so the view
    // goes too: a later start reads the file back into it, and no marker of this session survives
    // to look like a hit that last-hit.bin does not hold.)
    if (swap_hits != nullptr) std::memset(swap_hits, 0, sizeof(std::uint32_t) * SwapMaxSlots);
    swap_last_hit_on = false;
    swap_session = 0;
    swap_last_hit_writes.store(0, std::memory_order_relaxed);
    swap_count = swap_limit = swap_cap = swap_carried = 0;
    // (EDEN_SWAP_UNIT_MAP) The store is as one that has not started finds it: every place a map
    // recorded names a slot number of the session that is gone.
    swap_map_epoch.fetch_add(1, std::memory_order_acq_rel);
    swap_batch_pending = false;
    swap_data_first.store(0, std::memory_order_relaxed);
    swap_data_slots.store(0, std::memory_order_relaxed);
    swap_batch_depth = swap_data_batch_depth = 0;
    swap_data_kept = false;
    swap_batch_readers.store(0, std::memory_order_relaxed);
    swap_batch_writing.store(false, std::memory_order_relaxed);
    swap_hash_resolve_on = false;
    swap_second_hash_on = false;
    swap_plan_on = false;
    swap_reuse_on = false;
    swap_reuse_free = 0;
    if (swap_held != nullptr) std::memset(swap_held, 0, SwapMaxSlots);
    swap_hot_copy_on = false;
    swap_copy_report_on = swap_hit_report_on = false;
    swap_state.store(0, std::memory_order_release);
    swap_session_refused.store(false, std::memory_order_release);
    swap_off_why.store("not needed yet", std::memory_order_release);
    for (auto* counter : {&swap_written, &swap_appended, &swap_found, &swap_zero_units, &swap_compare_reads, &swap_resolve_hits,
                          &swap_resolve_absent, &swap_data_slots_written, &swap_data_slots_failed, &swap_second_hash_skips})
        counter->store(0, std::memory_order_relaxed);
    // (EDEN_SWAP_UNIT_MAP) A reset ends the session, so a table a later one replaced may go now:
    // the check holds pack_mutex, the only lock a table is made under, and no map reader is left
    // between two sessions.
    UnitMapReclaim();
}
} // namespace

// The number of the last step eden_swap_check ran (0 before it runs). Its caller prints it after a
// pass, so the count comes from the run and never from a literal that a new step can leave behind.
extern "C" int eden_swap_check_last_step = 0;

// The host's check of the swap store's own parts (headless/memory_check.cpp): a slot there and back,
// its units found again without a write (in the same session and in the next), units of zeroes and
// twins, a changed byte in the store, the budget and its refill, the store's limit and the
// storage's, an index ahead of its store, when the store starts over, the index batch, the writer
// thread (EDEN_SWAP_WRITER: the append queued, the reader's wait, the block given back after both
// writes), and the per-unit map (EDEN_SWAP_UNIT_MAP: a write on a second thread between the pack's
// lookup and its store, and a place the store no longer holds). `folder`: where the store may be
// made. Returns 0, or the number of the step that failed.
extern "C" void eden_swap_session(int allowed) noexcept;
extern "C" int eden_swap_numbers(unsigned long long numbers[5]) noexcept;
extern "C" int eden_swap_check(const char* folder) noexcept {
    eden_swap_check_last_step = 0;
    // The per-game gate (EDEN_NX2_PORT_PERF_COMMON) is read once, on the first swap call: turn it
    // on before that, so the steps below check the refusal and the next game's session.
    setenv("EDEN_NX2_PORT_PERF_COMMON", "1", 1);
    char path[400], store[420], index[420];
    if (std::snprintf(path, sizeof(path), "%s/swap", folder) >= static_cast<int>(sizeof(path))) return 1;
    std::snprintf(store, sizeof(store), "%s/store.bin", path);
    std::snprintf(index, sizeof(index), "%s/index.bin", path);
    const auto session = [&](const char* limit_mib, const char* burst_mib, const char* start_over_hours = "0",
                             const char* rate_mib_hour = "0", const char* keep_free_mib = "0") noexcept {
        SwapCheckReset();
        setenv("EDEN_SWAP_START_OVER_HOURS", start_over_hours, 1);
        setenv("EDEN_SWAP_DIR", path, 1);
        setenv("EDEN_SWAP_MIB", limit_mib, 1);
        setenv("EDEN_SWAP_KEEP_FREE_MIB", keep_free_mib, 1);
        setenv("EDEN_SWAP_RATE_MIB_HOUR", rate_mib_hour, 1);
        setenv("EDEN_SWAP_BURST_MIB", burst_mib, 1);
        return SwapStart();
    };
    std::unique_lock pack_lock{pack_mutex};
    unsetenv("EDEN_SWAP_INDEX_BATCH"); // (default off: the steps before its own set it themselves)
    unsetenv("EDEN_SWAP_HASH_RESOLVE"); // (likewise)
    unsetenv("EDEN_SWAP_DATA_BATCH");  // (the same)
    unsetenv("EDEN_SWAP_LAST_HIT");    // (the last-hit markers are metadata of their own)
    unsetenv("EDEN_SWAP_UNIT_MAP");    // (default off: the steps after 107 make their own map)
    int failed = 0;
    auto expect = [&failed, step = 1](bool value) mutable noexcept {
        ++step;
        eden_swap_check_last_step = step;
        if (!value && failed == 0) failed = step;
        return value;
    };
    const auto file_size = [](const char* name) noexcept -> long long {
        struct stat status {};
        return stat(name, &status) == 0 ? static_cast<long long>(status.st_size) : -1;
    };
    // A slot of the guest's memory: unit 0 of zeroes, unit 5 the same bytes as unit 4, the rest random.
    std::vector<std::uint8_t> slot(SparseSlot), back(SparseSlot);
    std::uint64_t seed = 0x9e3779b97f4a7c15ull;
    for (std::uint8_t& byte : slot) byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
    std::memset(slot.data(), 0, SwapUnit);
    std::memcpy(slot.data() + 5 * SwapUnit, slot.data() + 4 * SwapUnit, SwapUnit);
    const auto at = reinterpret_cast<std::uintptr_t>(slot.data());
    const std::uint64_t whole = FullHash(at, SparseSlot);
    std::uint32_t units[SwapUnits], again[SwapUnits];

    // Session 1: an empty store, 8 MiB at once and no refill.
    if (!expect(session("64", "8"))) return failed;                                               // 2
    expect(swap_count == 0 && file_size(store) == 0 && file_size(index) == 0);                    // 3
    // Nothing of it is there yet: it does not go without a write, and goes with 30 of them.
    expect(!SwapOutSlot(at, units, SwapWrites::None) && swap_count == 0);                         // 4
    expect(SwapOutSlot(at, units, SwapWrites::Urgent) && swap_count == 30 && units[0] == SwapZeroUnit &&
           units[5] == units[4] && swap_written.load() == 30 * SwapUnit);                         // 5
    expect(file_size(store) == static_cast<long long>(30 * SwapUnit) && file_size(index) == 30 * 8);  // 6
    expect(SwapReadSlot(back.data(), units, whole) && std::memcmp(slot.data(), back.data(), SparseSlot) == 0); // 7
    // The same bytes again: found, nothing written, the same slots (the twin's too).
    expect(SwapOutSlot(at, again, SwapWrites::None) && swap_count == 30 && std::memcmp(units, again, sizeof(units)) == 0 &&
           swap_found.load() == 31);                                                              // 8
    // One unit changed: one slot more; the old unit's slot stays as it was.
    slot[7 * SwapUnit + 100] ^= 0xff;
    expect(SwapOutSlot(at, again, SwapWrites::Urgent) && swap_count == 31 && again[7] == 31 && again[8] == units[8]); // 9
    expect(SwapReadSlot(back.data(), again, FullHash(at, SparseSlot)) && std::memcmp(slot.data(), back.data(), SparseSlot) == 0); // 10
    slot[7 * SwapUnit + 100] ^= 0xff;
    expect(SwapReadSlot(back.data(), units, whole) && std::memcmp(slot.data(), back.data(), SparseSlot) == 0); // 11
    // The budget: 128 units, of which 31 are gone and a quarter (32) is kept for failed allocations.
    std::vector<std::uint8_t> other(SparseSlot);
    for (std::uint8_t& byte : other) byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
    const auto other_at = reinterpret_cast<std::uintptr_t>(other.data());
    const auto change = [&other]() noexcept {
        for (std::uint8_t& byte : other) byte = static_cast<std::uint8_t>(byte + 1);
    };
    expect(SwapOutSlot(other_at, again, SwapWrites::Budget) && swap_count == 63);                 // 12
    change();
    expect(SwapOutSlot(other_at, again, SwapWrites::Budget) && swap_count == 95);                 // 13
    change();
    expect(!SwapOutSlot(other_at, again, SwapWrites::Budget) && swap_count == 95 && swap_denied_rate.load() != 0); // 14
    expect(SwapOutSlot(other_at, again, SwapWrites::Urgent) && swap_count == 127);                // 15
    change();
    expect(!SwapOutSlot(other_at, again, SwapWrites::Urgent) && swap_count == 127);               // 16

    // Session 2 finds session 1's slots: the first slot goes again without a write.
    if (!expect(session("64", "8"))) return failed;                                               // 17
    expect(swap_count == 127 && swap_carried == 127);                                             // 18
    expect(SwapOutSlot(at, again, SwapWrites::None) && swap_count == 127 && std::memcmp(units, again, sizeof(units)) == 0 &&
           swap_written.load() == 0);                                                             // 19
    // A byte of the store changed behind its back: a slot read back with it is refused, and the
    // unit no longer passes for the slot's (it is appended anew).
    const std::uint8_t wrong = static_cast<std::uint8_t>(~slot[9 * SwapUnit + 10]);
    expect(pwrite(swap_store_fd, &wrong, 1, static_cast<off_t>(std::uint64_t{units[9] - 1} * SwapUnit + 10)) == 1); // 20
    swap_check_slots = 0; // (what was read to compare is from before the change)
    expect(!SwapReadSlot(back.data(), units, whole));                                             // 21
    expect(SwapOutSlot(at, again, SwapWrites::Urgent) && swap_count == 128 && again[9] == 128 && again[10] == units[10]); // 22
    expect(SwapReadSlot(back.data(), again, whole) && std::memcmp(slot.data(), back.data(), SparseSlot) == 0); // 23

    // Session 3: the store may hold 8 MiB and holds as much. What is there is found, nothing new goes.
    if (!expect(session("8", "64"))) return failed;                                               // 24
    expect(swap_count == 128 && swap_limit == 128 && swap_cap == 128);                            // 25
    expect(SwapOutSlot(at, again, SwapWrites::None));                                             // 26
    change();
    expect(!SwapOutSlot(other_at, again, SwapWrites::Urgent) && swap_count == 128 && swap_full.load() != 0); // 27

    // An index a power cut left ahead of its store (a hash more than the store has slots): the slot
    // does not count.
    SwapCheckReset();
    const std::uint64_t stray = 0x1234;
    const int fd = open(index, O_WRONLY);
    expect(fd >= 0 && pwrite(fd, &stray, sizeof(stray), 128 * 8) == sizeof(stray));                // 28
    if (fd >= 0) close(fd);
    if (!expect(session("64", "64"))) return failed;                                              // 29
    expect(swap_count == 128);                                                                    // 30
    // A store that has reached its size starts over, once a day at most; one with room left does not.
    char mark[420];
    std::snprintf(mark, sizeof(mark), "%s/started", path);
    // (`started`: set to so many seconds from now, and how far from now it is.)
    const auto set_started = [&](long long from_now) noexcept {
        const std::uint64_t then = static_cast<std::uint64_t>(static_cast<long long>(time(nullptr)) + from_now);
        const int file = open(mark, O_WRONLY);
        const bool done = file >= 0 && pwrite(file, &then, sizeof(then), 0) == sizeof(then);
        if (file >= 0) close(file);
        return done;
    };
    const auto started_from_now = [&]() noexcept -> long long {
        std::uint64_t then = 0;
        const int file = open(mark, O_RDONLY);
        const bool got = file >= 0 && pread(file, &then, sizeof(then), 0) == sizeof(then);
        if (file >= 0) close(file);
        return got ? static_cast<long long>(then) - static_cast<long long>(time(nullptr)) : 1ll << 40;
    };
    if (!expect(session("64", "64", "24"))) return failed;                                        // 31
    expect(swap_count == 128 && started_from_now() <= 0 && started_from_now() >= -5);             // 32 (its day starts with it)
    if (!expect(session("8", "64", "24"))) return failed;                                         // 33
    expect(swap_count == 128 && file_size(mark) == 8);                                            // 34 (its day is not over)
    expect(set_started(-25 * 3600));                                                              // 35
    if (!expect(session("8", "64", "24"))) return failed;                                         // 36
    expect(swap_count == 0 && file_size(store) == 0 && file_size(index) == 0);                    // 37
    expect(started_from_now() <= 0 && started_from_now() >= -5);                                  // 38 (and when is on the storage)
    expect(SwapOutSlot(at, again, SwapWrites::Urgent) && swap_count == 30 &&
           SwapReadSlot(back.data(), again, whole) && std::memcmp(slot.data(), back.data(), SparseSlot) == 0); // 39
    // Less than a quarter of its size left is what starts over: 30 slots of 64 stay, 30 of 32 do not.
    expect(set_started(-25 * 3600));                                                              // 40
    if (!expect(session("4", "64", "24"))) return failed;                                         // 41
    expect(swap_count == 30 && SwapOutSlot(at, again, SwapWrites::None));                         // 42
    if (!expect(session("2", "64", "24"))) return failed;                                         // 43
    expect(swap_count == 0 && file_size(store) == 0 && file_size(index) == 0);                    // 44
    // Never, with EDEN_SWAP_START_OVER_HOURS=0 (the store then takes only what it holds, as Lichii's does).
    expect(SwapOutSlot(at, again, SwapWrites::Urgent) && swap_count == 30 && set_started(-25 * 3600)); // 45
    if (!expect(session("2", "64", "0"))) return failed;                                          // 46
    expect(swap_count == 30 && SwapOutSlot(at, again, SwapWrites::None));                         // 47
    // Nor with a time from after now (a clock that was ahead, or is behind): the store waits, and the time stays.
    expect(set_started(3600));                                                                    // 48
    if (!expect(session("2", "64", "24"))) return failed;                                         // 49
    expect(swap_count == 30 && started_from_now() > 3500);                                        // 50
    // Nor without a time that can be written: `started` is a folder here.
    expect(unlink(mark) == 0 && mkdir(mark, 0777) == 0);                                          // 51
    if (!expect(session("2", "64", "24"))) return failed;                                         // 52
    expect(swap_count == 30 && rmdir(mark) == 0);                                                 // 53
    // A storage with nothing free beyond what is kept free: the store does not grow, and what it holds is found.
    if (!expect(session("64", "64", "0", "0", "1000000000"))) return failed;                      // 54
    const std::uint64_t full_before = swap_full.load();
    change();
    expect(swap_limit == 30 && SwapOutSlot(at, again, SwapWrites::None) &&
           !SwapOutSlot(other_at, again, SwapWrites::Urgent) && swap_count == 30 && swap_full.load() > full_before); // 55
    // The budget fills up again: 2 MiB at once, 10 MiB a second.
    if (!expect(session("64", "2", "0", "36000"))) return failed;                                 // 56
    change();
    const std::uint64_t spent_at = SwapNow();
    expect(SwapOutSlot(other_at, again, SwapWrites::Urgent) && swap_count == 62);                 // 57
    change();
    const bool at_once = SwapOutSlot(other_at, again, SwapWrites::Urgent);
    expect(!at_once || SwapNow() - spent_at >= 150'000'000ull);                                   // 58 (2 MiB more take 200 ms)
    usleep(400'000);
    change();
    expect(SwapOutSlot(other_at, again, SwapWrites::Urgent));                                     // 59
    // New units that do not lie side by side go in one write all the same, in the slot's order.
    if (!expect(session("64", "64"))) return failed;                                              // 60
    expect(SwapOutSlot(at, units, SwapWrites::None));                                             // 61
    for (const std::size_t unit : {std::size_t{3}, std::size_t{12}, std::size_t{25}}) slot[unit * SwapUnit + 7] ^= 0x55;
    const std::uint32_t count_before = swap_count;
    const std::uint64_t appends_before = swap_appends.load();
    expect(SwapOutSlot(at, again, SwapWrites::Urgent) && swap_count == count_before + 3 &&
           swap_appends.load() == appends_before + 1 && again[3] == count_before + 1 && again[12] == count_before + 2 &&
           again[25] == count_before + 3 && again[4] == units[4]);                                // 62
    expect(SwapReadSlot(back.data(), again, FullHash(at, SparseSlot)) && std::memcmp(slot.data(), back.data(), SparseSlot) == 0); // 63
    // A slot in units ("Units", below): zeroes keep nothing, what zstd brings to three quarters stays
    // in memory, what the store holds is found there, and the rest stays unless a write is allowed.
    // Every unit comes back as it went. (Only where zstd is linked in.)
    if (UnitZstdStart()) {
        std::vector<std::uint8_t> mixed(SparseSlot), packed(SparseSlot), unit(SwapUnit);
        for (std::uint8_t& byte : mixed) byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
        std::memset(mixed.data(), 0, SwapUnit);                                   // unit 0: zeroes
        for (std::size_t i = 0; i < SwapUnit; ++i) mixed[2 * SwapUnit + i] = static_cast<std::uint8_t>(i / 64); // unit 2: packs
        std::memcpy(mixed.data() + 3 * SwapUnit, slot.data() + 20 * SwapUnit, SwapUnit); // unit 3: the store has it
        std::uint16_t sizes[SwapUnits];
        bool wrote = false;
        const std::uint32_t held = swap_count;
        std::size_t used = UnitsOut(mixed.data(), 0xFFFFFFFFu, units, sizes, packed.data(), 0, SwapWrites::None, &wrote);
        bool stays = true;
        for (std::size_t i = 4; i < SwapUnits; ++i) stays = stays && units[i] == 0;
        expect(units[0] == UnitZero && units[2] != UnitZero && (units[2] & UnitPacked) && sizes[2] == used && used != 0 &&
               used <= UnitPackMax && units[3] == again[20] && units[1] == 0 && stays && !wrote && swap_count == held); // 64
        used = UnitsOut(mixed.data(), 0xFFFFFFFFu, units, sizes, packed.data(), 0, SwapWrites::Urgent, &wrote);
        bool same = wrote && swap_count == held + 29 && units[1] == held + 1 && units[31] == held + 29;
        for (std::size_t i = 0; i < SwapUnits && same; ++i)
            same = UnitFill(unit.data(), units[i], sizes[i], packed.data()) &&
                   std::memcmp(unit.data(), mixed.data() + i * SwapUnit, SwapUnit) == 0;
        expect(same);                                                                             // 65
        // A unit that is not what its record says is refused: a packed one cut short, one of the store changed.
        expect(!UnitFill(unit.data(), units[2], static_cast<std::uint16_t>(sizes[2] - 1), packed.data()) &&
               !UnitFill(unit.data(), UnitHere | 5, 0, packed.data()));                           // 66
        const std::uint8_t flipped = static_cast<std::uint8_t>(~mixed[SwapUnit + 9]);
        expect(pwrite(swap_store_fd, &flipped, 1, static_cast<off_t>(std::uint64_t{units[1] - 1} * SwapUnit + 9)) == 1 &&
               !UnitFill(unit.data(), units[1], 0, packed.data()));                               // 67
    } else {
        for (int skipped = 0; skipped < 4; ++skipped) expect(true);                               // 64-67
    }
    // EDEN_SWAP_INDEX_BATCH (default off): one call that appends two slots makes one index.bin
    // write, and the store it leaves reads back with the switch off. With the switch off each
    // slot's append makes its own index write, as before.
    std::vector<std::uint8_t> batched_one(SparseSlot), batched_two(SparseSlot);
    for (std::uint8_t& byte : batched_one) byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
    for (std::uint8_t& byte : batched_two) byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
    const auto batched_one_at = reinterpret_cast<std::uintptr_t>(batched_one.data());
    const auto batched_two_at = reinterpret_cast<std::uintptr_t>(batched_two.data());
    const std::uint64_t batched_one_hash = FullHash(batched_one_at, SparseSlot);
    const std::uint64_t batched_two_hash = FullHash(batched_two_at, SparseSlot);
    setenv("EDEN_SWAP_INDEX_BATCH", "1", 1);
    if (!expect(session("128", "64"))) return failed;                                             // 68
    {
        const std::uint64_t data_before = swap_data_writes.load();
        const std::uint64_t index_before = swap_index_writes.load();
        bool one = false, two = false;
        {
            SwapIndexBatch batch;
            one = SwapOutSlot(batched_one_at, units, SwapWrites::Urgent);
            two = SwapOutSlot(batched_two_at, units, SwapWrites::Urgent);
        }
        expect(one && two && swap_data_writes.load() == data_before + 2 &&
               swap_index_writes.load() == index_before + 1 &&
               file_size(index) == static_cast<long long>(swap_count) * 8);                          // 69
    }
    // The store the batched call wrote reads back with the switch off.
    setenv("EDEN_SWAP_INDEX_BATCH", "0", 1);
    if (!expect(session("128", "64"))) return failed;                                             // 70
    expect(SwapOutSlot(batched_one_at, units, SwapWrites::None) && SwapReadSlot(back.data(), units, batched_one_hash) &&
           std::memcmp(batched_one.data(), back.data(), SparseSlot) == 0);                         // 71
    expect(SwapOutSlot(batched_two_at, units, SwapWrites::None) && SwapReadSlot(back.data(), units, batched_two_hash) &&
           std::memcmp(batched_two.data(), back.data(), SparseSlot) == 0);                         // 72
    // Off (its default): one index write for each slot's append, as before.
    unsetenv("EDEN_SWAP_INDEX_BATCH");
    if (!expect(session("128", "64"))) return failed;                                             // 73
    {
        const std::uint64_t data_before = swap_data_writes.load();
        const std::uint64_t index_before = swap_index_writes.load();
        batched_one[SparseSlot - 1] ^= 0x01;
        batched_two[SparseSlot - 1] ^= 0x01;
        const bool one = SwapOutSlot(batched_one_at, units, SwapWrites::Urgent);
        const bool two = SwapOutSlot(batched_two_at, units, SwapWrites::Urgent);
        expect(one && two && swap_data_writes.load() == data_before + 2 &&
               swap_index_writes.load() == index_before + 2);                                      // 74
    }
    // EDEN_SWAP_HASH_RESOLVE (default off): the unit's hash is resolved in the index that
    // index.bin fills at the start, before store.bin is read. A hash the index does not name
    // costs no compare read; a hash it names costs one, and the bytes are compared before the
    // slot is reused. Two slots that claim one hash stand for a bad index: the switch reads one
    // of them, the default reads both.
    const auto one_unit = [&](std::vector<std::uint8_t>& slot_bytes) noexcept {
        for (std::uint8_t& byte : slot_bytes)
            byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
        std::memset(slot_bytes.data(), 0, SwapUnit * (SwapUnits - 1));
        slot_bytes[SparseSlot - 1] |= 1; // (one unit that is not zeroes: no twins to follow)
    };
    std::vector<std::uint8_t> unseen(SparseSlot), seen(SparseSlot), liar(SparseSlot);
    one_unit(unseen);
    const auto unseen_at = reinterpret_cast<std::uintptr_t>(unseen.data());
    setenv("EDEN_SWAP_HASH_RESOLVE", "1", 1);
    if (!expect(session("1024", "64"))) return failed;                                            // 75
    // A unit the index does not name: no compare read, and it goes in with a write.
    const std::uint32_t first = swap_count;
    expect(SwapOutSlot(unseen_at, units, SwapWrites::Urgent) && swap_count == first + 1 &&
           swap_compare_reads.load() == 0);                                                       // 76
    // The same bytes again: the index names them, one compare read, and the bytes are compared.
    expect(SwapOutSlot(unseen_at, again, SwapWrites::None) && swap_count == first + 1 &&
           again[SwapUnits - 1] == units[SwapUnits - 1] && swap_compare_reads.load() == 1);        // 77
    // Two more slots. The index entry of the first is then made to name the second's hash, so
    // that both name it while only the second holds those bytes.
    one_unit(liar);
    one_unit(seen);
    const auto liar_at = reinterpret_cast<std::uintptr_t>(liar.data());
    const auto seen_at = reinterpret_cast<std::uintptr_t>(seen.data());
    expect(SwapOutSlot(liar_at, units, SwapWrites::Urgent) && SwapOutSlot(seen_at, again, SwapWrites::Urgent) &&
           swap_count == first + 3);                                                              // 78
    const std::uint64_t seen_hash = SwapUnitHash(seen.data() + (SwapUnits - 1) * SwapUnit);
    const int bad = open(index, O_WRONLY);
    expect(bad >= 0 && pwrite(bad, &seen_hash, sizeof(seen_hash), static_cast<off_t>((first + 1) * sizeof(std::uint64_t))) ==
           static_cast<ssize_t>(sizeof(seen_hash)));                                              // 79
    if (bad >= 0) close(bad);
    if (!expect(session("1024", "64"))) return failed;                                            // 80
    // The hash resolves to the first slot the index names: one read, the bytes differ, no reuse.
    expect(swap_count == first + 3 && !SwapOutSlot(seen_at, again, SwapWrites::None) &&
           swap_compare_reads.load() == 1);                                                       // 81
    expect(SwapOutSlot(seen_at, again, SwapWrites::Urgent) && swap_count == first + 4 &&
           again[SwapUnits - 1] == first + 4);                                                    // 82
    // Off (its default): the lookup reads both slots the hash names, and the second matches.
    unsetenv("EDEN_SWAP_HASH_RESOLVE");
    if (!expect(session("1024", "64"))) return failed;                                            // 83
    expect(SwapOutSlot(seen_at, again, SwapWrites::None) && again[SwapUnits - 1] == first + 3 &&
           swap_compare_reads.load() == 2);                                                       // 84
    // EDEN_SWAP_DATA_BATCH (default off): the slots one call appends side by side go to store.bin
    // in one data write, and each slot's bytes are on the storage before index.bin names them. Off
    // (its default) a SwapDataBatch changes nothing: each append is its own write. The store the
    // batched call wrote reads back with the switch off, so the on-disk format did not change.
    unsetenv("EDEN_SWAP_INDEX_BATCH");
    unsetenv("EDEN_SWAP_DATA_BATCH");
    if (!expect(session("128", "64"))) return failed;                                             // 85
    {
        // (The switch is off: a batch scope is inert, so each slot's append writes as before.)
        const std::uint64_t data_before = swap_data_writes.load();
        const std::uint64_t index_before = swap_index_writes.load();
        batched_one[3 * SwapUnit + 6] ^= 0x01; // (a unit the store does not have yet)
        batched_two[3 * SwapUnit + 6] ^= 0x01;
        bool one = false, two = false;
        {
            SwapDataBatch batch;
            one = SwapOutSlot(batched_one_at, units, SwapWrites::Urgent);
            two = SwapOutSlot(batched_two_at, units, SwapWrites::Urgent);
        }
        expect(one && two && swap_data_writes.load() == data_before + 2 &&
               swap_index_writes.load() == index_before + 2);                                      // 86
    }
    setenv("EDEN_SWAP_DATA_BATCH", "1", 1);
    if (!expect(session("128", "64"))) return failed;                                             // 87
    std::uint32_t units_one[SwapUnits], units_two[SwapUnits];
    {
        const std::uint64_t data_before = swap_data_writes.load();
        const std::uint64_t index_before = swap_index_writes.load();
        const std::uint64_t slots_before = swap_data_slots_written.load();
        const long long store_before = file_size(store);
        const long long index_size_before = file_size(index);
        const std::uint32_t count_before = swap_count;
        batched_one[3 * SwapUnit + 7] ^= 0x01; // (another byte of the same unit: one fresh unit)
        batched_two[3 * SwapUnit + 7] ^= 0x01;
        const std::uint64_t one_hash = FullHash(batched_one_at, SparseSlot);
        const std::uint64_t two_hash = FullHash(batched_two_at, SparseSlot);
        bool one = false, two = false;
        {
            SwapDataBatch batch;
            one = SwapOutSlot(batched_one_at, units_one, SwapWrites::Urgent);
            two = SwapOutSlot(batched_two_at, units_two, SwapWrites::Urgent);
            // (Nothing is on the storage yet: the call's one write comes at the batch's end. A unit
            // the call had not written yet is readable from the buffer all the same, and the
            // pending slot is found again without a write.)
            expect(file_size(store) == store_before && file_size(index) == index_size_before);         // 88
            expect(swap_data_writes.load() == data_before && swap_index_writes.load() == index_before); // 89
            std::uint32_t probe[SwapUnits];
            expect(SwapReadSlot(back.data(), units_one, one_hash) && std::memcmp(batched_one.data(), back.data(), SparseSlot) == 0 &&
                   SwapReadSlot(back.data(), units_two, two_hash) && std::memcmp(batched_two.data(), back.data(), SparseSlot) == 0 &&
                   SwapOutSlot(batched_one_at, probe, SwapWrites::None) && std::memcmp(probe, units_one, sizeof(probe)) == 0 &&
                   swap_count == count_before + 2);                                                   // 90
        }
        // (One write carried the two slots' new units; its entries came after it, in one write.)
        expect(swap_data_writes.load() == data_before + 1 &&
               swap_data_slots_written.load() == slots_before + 2 &&
               swap_index_writes.load() == index_before + 1 &&
               file_size(store) == static_cast<long long>(swap_count) * static_cast<long long>(SwapUnit) &&
               file_size(index) == static_cast<long long>(swap_count) * 8);                          // 91
        // (The same bytes from the storage, now that the call's write is there.)
        expect(SwapReadSlot(back.data(), units_one, one_hash) && std::memcmp(batched_one.data(), back.data(), SparseSlot) == 0 &&
               SwapReadSlot(back.data(), units_two, two_hash) && std::memcmp(batched_two.data(), back.data(), SparseSlot) == 0); // 92
    }
    // The store the data-batched call wrote reads back with the switch off.
    setenv("EDEN_SWAP_DATA_BATCH", "0", 1);
    if (!expect(session("128", "64"))) return failed;                                             // 93
    const std::uint64_t batched_one_now = FullHash(batched_one_at, SparseSlot);
    const std::uint64_t batched_two_now = FullHash(batched_two_at, SparseSlot);
    expect(SwapOutSlot(batched_one_at, units, SwapWrites::None) && SwapReadSlot(back.data(), units, batched_one_now) &&
           std::memcmp(batched_one.data(), back.data(), SparseSlot) == 0 &&
           SwapOutSlot(batched_two_at, units, SwapWrites::None) && SwapReadSlot(back.data(), units, batched_two_now) &&
           std::memcmp(batched_two.data(), back.data(), SparseSlot) == 0);                         // 94 (the format did not change)
    // EDEN_SWAP_DATA_BATCH: a pointer SwapHeld hands out outlives the writer's next run. A slot
    // that is still in the buffer is copied out while a reader count is held, so the new run's
    // bytes cannot reach it. A reader on another thread reads the slot while the writer starts
    // the new run, and every copy it compares is the first run's.
    // EDEN_SWAP_DATA_BATCH: the bytes SwapHeld copies out belong to the caller and outlive the
    // writer's next run. A slot that is still in the buffer is copied into that caller buffer while
    // a reader count is held, so the new run's bytes cannot reach it. A reader on another thread
    // reads the slot while the writer starts the new run, and every copy it compares is the first
    // run's.
    setenv("EDEN_SWAP_DATA_BATCH", "1", 1);
    if (!expect(session("128", "64"))) return failed;                                             // 95
    {
        std::vector<std::uint8_t> run_a(SwapUnit, 0x11), run_b(SwapUnit, 0x22);
        const std::uint64_t hash_a = SwapUnitHash(run_a.data());
        const std::uint64_t hash_b = SwapUnitHash(run_b.data());
        // (One append is pending in the buffer; the caller's copy must outlive the next run, which
        // writes over the start of the buffer.)
        std::uint32_t pending_slot = 0;
        std::uint8_t held_bytes[SwapUnit];
        bool held = false;
        {
            SwapDataBatch batch;
            const std::uint32_t first = SwapAppend(run_a.data(), &hash_a, 1);
            expect(first != 0);                                                                    // 96
            pending_slot = first - 1;
            held = SwapHeld(held_bytes, pending_slot);
            SwapWritePending(); // (run_a to the storage: the buffer's start is free again)
            expect(SwapAppend(run_b.data(), &hash_b, 1) != 0);                                     // 97
        }
        // (The bytes were copied before either call: the compare reads the caller's buffer.)
        expect(held && std::memcmp(held_bytes, run_a.data(), SwapUnit) == 0);                      // 98
        // (The same while a reader on another thread asks for the slot, a pause in hand, as the
        // writer starts a new run over the buffer.)
        std::atomic<std::uint32_t> target{0xFFFFFFFFu};
        std::atomic<bool> stop{false};
        std::atomic<unsigned> torn{0}, reads{0};
        std::thread reader([&]() noexcept {
            std::uint8_t copy[SwapUnit]; // (this thread's copy: the writer's next run cannot touch it)
            while (!stop.load(std::memory_order_acquire)) {
                const std::uint32_t slot = target.load(std::memory_order_acquire);
                if (slot == 0xFFFFFFFFu) {
                    std::this_thread::yield();
                    continue;
                }
                if (!SwapHeld(copy, slot)) {
                    std::this_thread::yield();
                    continue;
                }
                // (No reader count is held while the caller uses the copy: it must stay out of the
                // writer's way.)
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                if (std::memcmp(copy, run_a.data(), SwapUnit) != 0) torn.fetch_add(1, std::memory_order_relaxed);
                reads.fetch_add(1, std::memory_order_relaxed);
            }
        });
        for (unsigned round = 0; round < 100 && torn.load(std::memory_order_relaxed) == 0; ++round) {
            SwapDataBatch batch;
            const std::uint32_t first = SwapAppend(run_a.data(), &hash_a, 1);
            if (first == 0) break;
            target.store(first - 1, std::memory_order_release);
            std::this_thread::sleep_for(std::chrono::microseconds(200)); // (the reader reads the pending slot)
            SwapWritePending();                                          // (run_a to the storage)
            if (SwapAppend(run_b.data(), &hash_b, 1) == 0) break;        // (a new run at the buffer's start)
        }
        stop.store(true, std::memory_order_release);
        reader.join();
        expect(torn.load() == 0 && reads.load() != 0);                                             // 99
    }
    // EDEN_SWAP_WRITER (default off): a swap-out's append goes to the writer thread, and the block
    // the slot gives up goes back only after both writes (AC 2). A reader of a queued slot waits
    // for its data write (AC 3).
    setenv("EDEN_SWAP_WRITER", "1", 1);
    if (!expect(session("512", "64"))) return failed;                                             // 100
    expect(SwapWriterOn());                                                                       // 101
    {
        batched_one[SparseSlot - 2] ^= 0x02;
        swap_release_hook = SwapCheckRelease;
        swap_check_released.store(-1);
        const std::uint64_t data_before = swap_data_writes.load();
        const std::uint64_t index_before = swap_index_writes.load();
        SwapDeferred deferred;
        deferred.release = 4096;
        const bool queued = SwapOutSlot(batched_one_at, units, SwapWrites::Urgent, &deferred);
        expect(queued && deferred.queued);                                                        // 102
        // The reader waits for the data write the writer may still hold.
        expect(SwapReadSlot(back.data(), units, FullHash(batched_one_at, SparseSlot)) &&
               std::memcmp(batched_one.data(), back.data(), SparseSlot) == 0);                    // 103
        swap_writer->Drain();
        expect(swap_data_writes.load() == data_before + 1 && swap_index_writes.load() == index_before + 1 &&
               file_size(store) >= static_cast<long long>(swap_count) * SwapUnit &&
               file_size(index) == static_cast<long long>(swap_count) * 8);                       // 104
        expect(swap_check_released.load() == 4096);                                               // 105
        swap_release_hook = nullptr;
    }
    // Off (its default): the append writes in the caller's thread, as it always did, and the block
    // is the caller's to give back.
    unsetenv("EDEN_SWAP_WRITER");
    if (!expect(session("512", "64"))) return failed;                                             // 106
    {
        batched_one[SparseSlot - 3] ^= 0x04;
        swap_check_released.store(-1);
        const std::uint64_t data_before = swap_data_writes.load();
        const std::uint64_t index_before = swap_index_writes.load();
        SwapDeferred deferred;
        deferred.release = 4097;
        const bool wrote = SwapOutSlot(batched_one_at, units, SwapWrites::Urgent, &deferred);
        expect(wrote && !deferred.queued && swap_data_writes.load() == data_before + 1 &&
               swap_index_writes.load() == index_before + 1 && swap_check_released.load() == -1); // 107
    }
    // EDEN_SWAP_UNIT_MAP (default off; read once): the swap keeps, for each unit, the store slot
    // its bytes are in. A slot whose units the map knows a clean place for goes out again with no
    // compression call, no hash, no lookup and no data write; a unit a guest wrote goes out as
    // before. (The map is made by hand here: the check runs on the host, where no slot goes in
    // units.)
    expect(!swap_unit_map_on);                                                                    // 108
    {
        std::vector<std::uint8_t> mapped_slot(SparseSlot), mapped_packed(SparseSlot);
        for (std::uint8_t& byte : mapped_slot)
            byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
        Eden::SwapUnitMap::Map map;
        map.on = true;
        // (The store's epoch the check plans against: UnitsOut reuses a place only while the map's
        // epoch is this value, and UnitMapStore records against the same one.)
        const std::uint32_t map_epoch = swap_map_epoch.load(std::memory_order_seq_cst);
        map.epoch = map_epoch;
        std::uint32_t mapped_units[SwapUnits], clean_units[SwapUnits], one_units[SwapUnits];
        std::uint16_t mapped_sizes[SwapUnits], clean_sizes[SwapUnits], one_sizes[SwapUnits];
        bool mapped_wrote = false;
        const std::uint64_t held = swap_count;
        const std::uint64_t appends = swap_appends.load();
        UnitsOut(mapped_slot.data(), 0xFFFFFFFFu, mapped_units, mapped_sizes, mapped_packed.data(), 0, SwapWrites::Urgent,
                 &mapped_wrote);
        expect(mapped_wrote && swap_count == held + SwapUnits);                                    // 109
        UnitMapStore(&map, mapped_units, 0xFFFFFFFFu, map_epoch);
        // (The map keeps the store's own number, as UnitBack records it. Only what a store writes
        // is taken: a unit of zeroes stays Zero, a store slot + 1 stays as it is, and a "here in
        // memory" or "packed in the slot's piece" record is recorded as nowhere.)
        std::uint32_t sample[SwapUnits] = {};
        sample[0] = UnitZero;
        sample[1] = UnitHere | 5;
        sample[2] = UnitPacked | 7;
        sample[3] = 77; // (a store slot + 1)
        Eden::SwapUnitMap::Map sample_map;
        sample_map.on = true;
        sample_map.epoch = map_epoch;
        UnitMapStore(&sample_map, sample, 0xFu, map_epoch);
        const bool sample_exact = sample_map.known[0] == Eden::SwapUnitMap::Zero &&
                                  sample_map.known[1] == Eden::SwapUnitMap::None &&
                                  sample_map.known[2] == Eden::SwapUnitMap::None && sample_map.known[3] == 77 &&
                                  map.known[5] == mapped_units[5] && map.known[31] == mapped_units[31] &&
                                  mapped_units[5] != 0;
        const std::uint64_t reused_before = swap_map_reused.load();
        bool clean_wrote = true;
        UnitsOut(mapped_slot.data(), 0xFFFFFFFFu, clean_units, clean_sizes, mapped_packed.data(), 0, SwapWrites::Urgent,
                 &clean_wrote, nullptr, nullptr, nullptr, map_epoch, &map);
        expect(sample_exact && !clean_wrote && swap_count == held + SwapUnits && swap_appends.load() == appends + 1 &&
               swap_map_reused.load() == reused_before + SwapUnits &&
               std::memcmp(clean_units, mapped_units, sizeof(clean_units)) == 0);                  // 110
        // The store the map path produced reads with the switch off: the base path finds all 32
        // units where the map put them and writes nothing. The on-disk format did not change.
        std::uint32_t base_units[SwapUnits];
        expect(SwapOutSlot(reinterpret_cast<std::uintptr_t>(mapped_slot.data()), base_units, SwapWrites::None) &&
               swap_count == held + SwapUnits && swap_appends.load() == appends + 1 &&
               std::memcmp(base_units, mapped_units, sizeof(base_units)) == 0);                    // 111
        mapped_slot[5 * SwapUnit + 17] ^= 0x81;
        map.Written(5); // (as UnitBack does when a guest write faults on the unit)
        bool one_wrote = false;
        UnitsOut(mapped_slot.data(), 0xFFFFFFFFu, one_units, one_sizes, mapped_packed.data(), 0, SwapWrites::Urgent,
                 &one_wrote, nullptr, nullptr, nullptr, map_epoch, &map);
        std::size_t changes = 0;
        bool kept = true;
        for (std::size_t i = 0; i < SwapUnits; ++i) {
            changes += one_units[i] != mapped_units[i] ? 1 : 0;
            // (A clean unit keeps the store slot the earlier pack gave it: the pack writes no
            // unit but the one the guest wrote, so the record's number never moves.)
            if (i != 5) kept = kept && one_units[i] == mapped_units[i];
        }
        expect(one_wrote && swap_count == held + SwapUnits + 1 && changes == 1 &&
               one_units[5] == held + SwapUnits + 1 && kept);                                       // 112
    }
    // EDEN_SWAP_UNIT_MAP, the race of AC 4 at the service's own seam: a guest write between the
    // pack's lookup of a unit's place and the store that records it. In the console path the pack
    // holds the slot's lock from UnitMapFor to UnitMapStore, and the fault handler takes the same
    // lock to mark a unit, so a write cannot fall between them. Here pack_mutex is that lock: the
    // pack's steps run under it, and a write on a second thread waits for it. Whichever order the
    // lock gives them, the write is not lost: the unit is due after them, so the pack rewrote it
    // or the next pack does. A place past what the store holds now is dropped, and counted.
    pack_lock.unlock();
    std::uint64_t freed_before = 0; // (the tables freed before this block, for steps 122 to 127)
    {
        swap_unit_map_on = true;
        if (!expect(UnitMapMake(8))) {                                                         // 113
            Note("EDEN_SWAP_UNIT_MAP the map's memory was not to be had\n");
        } else {
            // (The pack's own two steps: the lookup of the unit's place, then the record of it.)
            {
                const std::lock_guard lock{pack_mutex};
                const UnitMapScope scope{UnitMapFor(7)};
                Eden::SwapUnitMap::Map* const map = scope.map;
                if (map != nullptr) map->Stored(7, 900); // (the pack's own record: its store slot 899, + 1)
                std::uint32_t place = 0;
                expect(map != nullptr && map->Reuse(7, &place) && place == 900);                   // 114
            }
            // (The guest's write, on another thread. It keeps pack_mutex from the mark until the
            // check lets it go, and the check's try_lock fails meanwhile: the mark is inside the
            // pack's own lock, not before it and not after it.)
            std::atomic<bool> marked{false}, release_writer{false};
            {
                std::thread writer([&] {
                    const std::lock_guard lock{pack_mutex};
                    const UnitMapScope scope{UnitMapFor(7)};
                    if (scope.map != nullptr) scope.map->Written(7);
                    marked.store(true);
                    while (!release_writer.load()) std::this_thread::yield();
                });
                while (!marked.load()) std::this_thread::yield();
                expect(!pack_mutex.try_lock());                                                    // 115
                release_writer.store(true);
                writer.join();
            }
            {
                const UnitMapScope scope{UnitMapFor(7)};
                Eden::SwapUnitMap::Map* const map = scope.map;
                std::uint32_t place = 0;
                expect(map != nullptr && map->Due(7) && !map->Reuse(7, &place));                   // 116
            }
            // (A place the store no longer holds: the store started over or copied a slot to a
            // new number, so a place past swap_count names no bytes here. UnitsOut drops it from
            // the map, counts it, and works the unit out.)
            std::vector<std::uint8_t> dead_slot(SparseSlot, 0x5A), dead_packed(SparseSlot);
            std::uint32_t dead_units[SwapUnits];
            std::uint16_t dead_sizes[SwapUnits];
            {
                const std::lock_guard lock{pack_mutex};
                const UnitMapScope scope{UnitMapFor(7)};
                Eden::SwapUnitMap::Map* const map = scope.map;
                const std::uint32_t dead_place = swap_count + 2;
                if (map != nullptr) map->Stored(7, dead_place);
                const std::uint32_t dead_epoch = swap_map_epoch.load(std::memory_order_seq_cst);
                const std::uint64_t stale_before = swap_map_stale.load();
                bool dead_wrote = false;
                if (map != nullptr)
                    UnitsOut(dead_slot.data(), 1u << 7, dead_units, dead_sizes, dead_packed.data(), 0,
                             SwapWrites::Urgent, &dead_wrote, nullptr, nullptr, nullptr, dead_epoch, map);
                std::uint32_t place = 0;
                expect(map != nullptr && swap_map_stale.load() == stale_before + 1 &&
                       !map->Reuse(7, &place) && dead_units[7] != dead_place);                     // 117
            }
            // (The store starts over between the pack's read of its epoch and its store: the
            // records it planned name a store that is gone. The pack abandons them: the map is
            // dropped and stamped for the store that is here, the places it held are counted, and
            // the slot is not written. The check starts the store over by hand, as SwapStart does
            // under pack_mutex.)
            std::vector<std::uint8_t> gone_slot(SparseSlot, 0x3C), gone_packed(SparseSlot);
            std::uint32_t gone_units[SwapUnits];
            std::uint16_t gone_sizes[SwapUnits];
            {
                const std::lock_guard lock{pack_mutex};
                {
                    const UnitMapScope scope{UnitMapFor(7)};
                    Eden::SwapUnitMap::Map* const map = scope.map;
                    if (map != nullptr) {
                        map->Stored(7, 1);  // (a place of this store's epoch: the store's first slot)
                        map->Written(9);    // (a unit the last store marked written)
                        const std::uint32_t planned = swap_map_epoch.load(std::memory_order_seq_cst);
                        const std::uint64_t stale_before = swap_map_stale.load();
                        swap_map_epoch.fetch_add(1, std::memory_order_acq_rel); // (the store starts over)
                        bool gone_wrote = false;
                        UnitsOut(gone_slot.data(), 1u << 7, gone_units, gone_sizes, gone_packed.data(), 0,
                                 SwapWrites::Urgent, &gone_wrote, nullptr, nullptr, nullptr, planned, map);
                        expect(UnitMapAbandon(map, planned) && swap_map_stale.load() == stale_before + 1); // 118
                        // (A record of the store that is gone is refused as well: the map is now
                        // stamped for the store that is here, and no record is taken.)
                        expect(!UnitMapStore(map, gone_units, 1u << 7, planned));                  // 119
                    }
                }
                // (A map of another store starts over with no dirty bit and no known place: every
                // unit is due for the new store.)
                const UnitMapScope scope{UnitMapFor(7)};
                Eden::SwapUnitMap::Map* const map = scope.map;
                std::uint32_t place = 0;
                expect(map != nullptr && map->dirty == 0 && map->DueMask() == 0xFFFFFFFFu &&
                       !map->Reuse(7, &place));                                                    // 120
            }
            // (A table a later one replaces: a reader that holds the old table keeps it until it
            // leaves, and the reader that leaves last only marks the reclaim. The next point that
            // may free, here with no reader left, frees the table once.)
            freed_before = unit_map_tables_freed.load();
            {
                const std::lock_guard lock{pack_mutex};
                const UnitMapScope reader{UnitMapFor(7)};
                expect(reader.map != nullptr && UnitMapMake(9));                                   // 121
                expect(unit_map_tables_freed.load() == freed_before);                              // 122
                const UnitMapScope newest{UnitMapFor(7)};
                expect(newest.map != nullptr && newest.map != reader.map);                         // 123
            }
            expect(unit_map_reclaim_due.load());                                                   // 124
            UnitMapReclaim(); // (no reader is left)
            expect(unit_map_tables_freed.load() == freed_before + 1);                              // 125
        }
        swap_unit_map_on = false;
    }
    // (EDEN_SWAP_UNIT_MAP) The reset and the free are the writer's: pack_mutex is the lock a table
    // is made under, and the check dropped it for the second-thread case above. The lock is taken
    // again only when this thread does not hold it: a later change that keeps it would make an
    // unconditional lock() a deadlock of one thread on itself.
    if (!pack_lock.owns_lock()) pack_lock.lock();
    expect(pack_lock.owns_lock());                                                            // 126
    // A game whose Swap file is off: the store is neither opened nor counted on, the numbers say
    // off, and nothing is left behind, so the next game, allowed, opens it as usual.
    {
        SwapCheckReset();
        eden_swap_session(0);
        const bool refused = !session("64", "16") && swap_state.load(std::memory_order_acquire) == 0 &&
                             swap_store_fd < 0 && !SwapOn() && SwapOffNow();
        unsigned long long numbers[5]{};
        expect(refused && eden_swap_numbers(numbers) == 2);                                       // 127
        eden_swap_session(1);
        expect(session("64", "16") && SwapOn() && !SwapOffNow() && eden_swap_numbers(numbers) == 1); // 128
    }
    // Issue #122: a store that an earlier run filled gives a new swap-out a slot that no page of
    // this run holds (EDEN_SWAP_REUSE). The slots an earlier run left are free at the start, a
    // slot kept only for content reuse goes first, the units that go there are found again, and
    // store.bin and index.bin keep their size. A run after them still finds what they left.
    {
        SwapCheckReset();
        unlink(store);
        unlink(index);
        unlink(mark);
        unsetenv("EDEN_SWAP_REUSE");
        unsetenv("EDEN_SWAP_DATA_BATCH"); // (default off: the steps before its own set it themselves)
        // The earlier run: 62 slots of the store's 64, from two slots of the guest's memory.
        if (!expect(session("4", "64", "0"))) return failed;                                  // 129
        expect(SwapOutSlot(at, units, SwapWrites::Urgent) && swap_count == 30);               // 130
        change(); // (`other` differs from every slot of the store)
        expect(SwapOutSlot(other_at, units, SwapWrites::Urgent) && swap_count == 62);         // 131
        // This run: the store starts full, and what the earlier run wrote is still found.
        setenv("EDEN_SWAP_REUSE", "1", 1);
        if (!expect(session("4", "64", "0"))) return failed;                                  // 132
        expect(swap_count == 62 && swap_carried == 62);                                       // 133
        expect(SwapOutSlot(at, again, SwapWrites::None) && swap_written.load() == 0);         // 134
        change();
        // (No slot is free: the units go into slots of the earlier run that no page holds now.)
        expect(SwapOutSlot(other_at, again, SwapWrites::Urgent) && swap_count == 62 &&
               swap_full.load() == 0);                                                        // 135
        expect(SwapReadSlot(back.data(), again, FullHash(other_at, SparseSlot)) &&
               std::memcmp(other.data(), back.data(), SparseSlot) == 0);                      // 136
        expect(file_size(store) == static_cast<long long>(62 * SwapUnit) &&
               file_size(index) == 62 * 8);                                                   // 137
        // The run after it finds the slot the reuse left alone, without a write.
        unsetenv("EDEN_SWAP_REUSE");
        if (!expect(session("4", "64", "0"))) return failed;                                  // 138
        expect(swap_count == 62 && swap_carried == 62 &&
               SwapOutSlot(at, again, SwapWrites::None) && swap_written.load() == 0);         // 139
        // The pack's units path (EDEN_CRAM_UNITS, the way a recovery gives a slot up) takes the
        // slots the earlier run left in the same way when the store has no room.
        setenv("EDEN_SWAP_REUSE", "1", 1);
        if (!expect(session("4", "64", "0"))) return failed;                                  // 140
        const std::uint32_t units_count = swap_count;
        const std::uint64_t units_full = swap_full.load();
        std::vector<std::uint8_t> units_slot(SparseSlot);
        for (std::uint8_t& byte : units_slot)
            byte = static_cast<std::uint8_t>((seed = seed * 6364136223846793005ull + 1442695040888963407ull) >> 56);
        const auto units_at = reinterpret_cast<std::uintptr_t>(units_slot.data());
        std::uint32_t units_units[SwapUnits];
        std::uint16_t units_sizes[SwapUnits];
        bool units_wrote = false;
        UnitsOut(units_slot.data(), 0xFFFFFFFFu, units_units, units_sizes, back.data(), 0, SwapWrites::Urgent,
                 &units_wrote);
        expect(units_wrote && swap_count == units_count && swap_full.load() == units_full &&
               file_size(store) == static_cast<long long>(62 * SwapUnit) &&
               file_size(index) == 62 * 8);                                                   // 141
        expect(SwapReadSlot(back.data(), units_units, FullHash(units_at, SparseSlot)) &&
               std::memcmp(units_slot.data(), back.data(), SparseSlot) == 0);                  // 142
    }
    unlink(mark);
    SwapCheckReset();
    UnitMapFree(); // (EDEN_SWAP_UNIT_MAP: the table the check made, and its maps)
    expect(unit_map_tables_freed.load() == freed_before + 2);                                 // 143
    unlink(store);
    unlink(index);
    rmdir(path);
    for (const char* name : {"EDEN_SWAP_DIR", "EDEN_SWAP_MIB", "EDEN_SWAP_KEEP_FREE_MIB", "EDEN_SWAP_RATE_MIB_HOUR", "EDEN_SWAP_BURST_MIB",
                             "EDEN_SWAP_START_OVER_HOURS", "EDEN_SWAP_INDEX_BATCH", "EDEN_SWAP_HASH_RESOLVE",
                             "EDEN_SWAP_DATA_BATCH", "EDEN_SWAP_WRITER", "EDEN_SWAP_HOT_COPY", "EDEN_SWAP_SECOND_HASH",
                             "EDEN_SWAP_UNIT_MAP", "EDEN_SWAP_REUSE"})
        unsetenv(name);
    return failed;
}
namespace {
#endif

// ---- Idle slots: which slots nothing touches ----
// Packing used to choose slots by when they were last written (a sampled hash each pass). Reads are
// not seen that way: more than half of the slots packed in a Mario Kart World session were read and
// unpacked again (packs=1252 unpacks=724), a block and 2 MiB of LZ4 each time. For the swap store
// that would be a write each time. So while the pool is short the scanner takes all access away
// from slots for a while (Idle: the block stays, mprotect only). A slot the game or the emulator
// touches faults once and has its access back (a signal and an mprotect); it is then left alone
// for IdleBackoff seconds, twice as long each time it was woken or unpacked. A slot still Idle
// after IdleSeconds is one nothing reads or writes: those are packed, the longest idle first, and
// only those go to the swap store. EDEN_CRAM_IDLE=0 goes back to choosing by writes (and no swap).
bool IdleEnabled() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_CRAM_IDLE");
        return value == nullptr || value[0] != '0';
    }();
    return on;
}
std::uint32_t* idle_since = nullptr;                    // per slot: when it was made Idle (s)
// Per slot: how often it was written again after it had stayed unwritten for RecycleQuietSeconds or
// more. That is memory the game reuses (a pool it loads the next track into): untouched for
// minutes, it looks like the best there is to take, and what is written to the store for it is
// thrown away at the game's next write. In a 14-minute Mario Kart World session 684 of 979 slots
// written to the store ended that way, whether they had been unwritten for one minute (79%) or for
// five to ten (61%): how long a slot has been unwritten does not tell the two kinds apart, its
// history does. Counted for free by the scanner, which sees a slot's sampled hash change
// (ColdPass), and by the write that drops a slot's copy in the store (MakeDirty, under the slot's
// lock; rewrite_noted keeps the scanner from counting that write again). Slots never counted go
// to the store first. The others go only when a request for memory would otherwise get nothing
// (RecoverMemory): they used to go once they had stayed unwritten for 2, 4, 8, then 16 minutes,
// and of the slots written that way after one and two such counts 74% and 83% were thrown away
// by the game's next write.
constexpr std::uint32_t RecycleQuietSeconds = 30;
std::atomic<std::uint8_t>* swap_rewritten = nullptr;
std::atomic<std::uint8_t>* rewrite_noted = nullptr;
void NoteRewritten(std::size_t slot) noexcept {
    if (swap_rewritten == nullptr) return;
    if (const auto times = swap_rewritten[slot].load(std::memory_order_relaxed); times < 255)
        swap_rewritten[slot].store(static_cast<std::uint8_t>(times + 1), std::memory_order_relaxed);
}
unsigned Rewritten(std::size_t slot) noexcept {
    return swap_rewritten != nullptr ? swap_rewritten[slot].load(std::memory_order_relaxed) : 0;
}
// What a slot was when it went to the swap store with a write (per slot: SwapAgeClass in bits 0-2,
// how often it had been written again in bits 4-5; bit 6 for one that went without a write, all of
// it being there), and how many of each kind were written and then dropped by a write of the game's
// (the report's EDEN_SWAP_AGES line).
std::uint8_t* swap_age_class = nullptr;
std::atomic<std::uint32_t> swap_age_written[6], swap_age_dropped[6], swap_kind_written[4], swap_kind_dropped[4];
unsigned SwapAgeClass(std::uint32_t unwritten_s) noexcept {
    return unwritten_s < 30 ? 0 : unwritten_s < 60 ? 1 : unwritten_s < 120 ? 2 : unwritten_s < 300 ? 3 : unwritten_s < 600 ? 4 : 5;
}
// A slot goes to the swap store (pack_mutex held): what it is then, and whether any of it was written.
void NoteSwapWrite(std::size_t slot, std::uint32_t unwritten_s, bool wrote) noexcept {
    if (swap_age_class == nullptr) return;
    const unsigned age = SwapAgeClass(unwritten_s), kind = std::min<unsigned>(Rewritten(slot), 3);
    swap_age_class[slot] = static_cast<std::uint8_t>(age | kind << 4 | (wrote ? 0 : 0x40));
    if (!wrote) return;
    swap_age_written[age].fetch_add(1, std::memory_order_relaxed);
    swap_kind_written[kind].fetch_add(1, std::memory_order_relaxed);
}
std::atomic<std::uint32_t>* touch_since = nullptr;      // per slot: when it was last woken or unpacked (s)
std::atomic<std::uint8_t>* touch_times = nullptr;       // per slot: how often
unsigned Woken(std::size_t slot) noexcept { return touch_times != nullptr ? touch_times[slot].load(std::memory_order_relaxed) : 0; }
std::atomic<std::uint64_t> idled{0}, idle_woken{0};
// Read faults that found their slot Clean already (HandleGuestWriteFault), and those that then
// faulted again at once: the fault's write bit was wrong if these are many.
std::atomic<std::uint64_t> clean_late_reads{0}, clean_refaults{0};
std::uint32_t ColdNow() noexcept;
void NoteTouched(std::size_t slot) noexcept {
    if (touch_since == nullptr) return;
    touch_since[slot].store(ColdNow(), std::memory_order_relaxed);
    if (const auto times = touch_times[slot].load(std::memory_order_relaxed); times < 255)
        touch_times[slot].store(static_cast<std::uint8_t>(times + 1), std::memory_order_relaxed);
}
// Own or Clean -> Idle (the scanner; the slot is locked).
bool MakeIdle(SparseRange& range, std::size_t slot, std::uint32_t now) noexcept {
    UnitMemoForget(slot); // (EDEN_SWAP_MEMO: it could be written until now)
    DropSlotAliases(range, slot);
    if (mprotect(reinterpret_cast<void*>(SlotAddress(range, slot)), SparseSlot, PROT_NONE) != 0) return false;
    if (idle_since != nullptr) idle_since[slot] = now;
    idled.fetch_add(1, std::memory_order_relaxed);
    return true;
}
// Idle -> Clean (the swap store has its bytes: read-only) or Own (a fault handler; the slot is locked).
std::uint8_t WakeIdle(SparseRange& range, std::size_t slot) noexcept {
    const bool clean = InSwap(slot);
    if (mprotect(reinterpret_cast<void*>(SlotAddress(range, slot)), SparseSlot, clean ? PROT_READ : PROT_READ | PROT_WRITE) != 0)
        std::abort();
    NoteTouched(slot);
    idle_woken.fetch_add(1, std::memory_order_relaxed);
    return clean ? SlotClean : SlotOwn;
}
// Clean or Idle -> Own for a write: read-write, and where the swap store has its bytes (as they
// were) is forgotten. The store keeps them: units the write leaves alone are found there again.
bool MakeDirty(SparseRange& range, std::size_t slot) noexcept {
    DropSlotAliases(range, slot); // read-only aliases of a Clean slot
    if (mprotect(reinterpret_cast<void*>(SlotAddress(range, slot)), SparseSlot, PROT_READ | PROT_WRITE) != 0) std::abort();
    if (InSwap(slot)) {
        ForgetPacked(slot);
        swap_dirtied.fetch_add(1, std::memory_order_relaxed);
        NoteRewritten(slot);
        if (rewrite_noted != nullptr) rewrite_noted[slot].store(1, std::memory_order_relaxed);
        if (const std::uint8_t was = swap_age_class != nullptr ? swap_age_class[slot] : 0x40; !(was & 0x40)) {
            swap_age_dropped[(was & 7) % 6].fetch_add(1, std::memory_order_relaxed);
            swap_kind_dropped[(was >> 4) & 3].fetch_add(1, std::memory_order_relaxed);
        }
    }
    return true;
}

// Blocks packing freed, kept for unpacking (KeepForUnpack below).
constexpr std::size_t UnpackKeepBlocks = 256;
std::int64_t unpack_keep[UnpackKeepBlocks];
std::atomic<std::size_t> unpack_keep_count{0};
std::atomic_flag unpack_keep_lock = ATOMIC_FLAG_INIT;
#ifdef PS5_NATIVE
// A zeroed block from the reserve (the pool refused one).
bool ReserveBlock(std::int64_t* physical) noexcept {
    Spin(reserve_lock);
    const std::size_t count = reserve_count.load(std::memory_order_relaxed);
    const bool ok = count > 0;
    if (ok) {
        *physical = reserve[count - 1];
        reserve_count.store(count - 1, std::memory_order_relaxed);
    }
    reserve_lock.clear(std::memory_order_release);
    if (ok) counters.reserve_used.fetch_add(1, std::memory_order_relaxed);
    return ok;
}
// Zeroed blocks into the reserve until it holds `blocks` (at most ReserveBlocks) or the pool says no.
std::atomic<std::uint64_t> reserve_hold_ns{0}; // no refill before this (CLOCK_MONOTONIC): GiveBackIdleBlocks
void FillReserve(std::size_t blocks = ReserveTarget()) noexcept {
    // What a request for memory was just given from here is left in the pool for its taker: refilled
    // 100 ms later, the same 94 MiB went back and forth thirty times while the heap's allocation,
    // which had asked for them, failed.
    if (SwapNow() < reserve_hold_ns.load(std::memory_order_relaxed)) return;
    blocks = std::min(blocks, ReserveTarget());
    for (;;) {
        Spin(reserve_lock);
        const bool full = reserve_count.load(std::memory_order_relaxed) >= blocks;
        reserve_lock.clear(std::memory_order_release);
        if (full) return;
        std::int64_t physical = -1;
        if (!ZeroedBlock(&physical)) return;
        Spin(reserve_lock);
        const std::size_t count = reserve_count.load(std::memory_order_relaxed);
        if (count < blocks) {
            reserve[count] = physical;
            reserve_count.store(count + 1, std::memory_order_relaxed);
            physical = -1;
        }
        reserve_lock.clear(std::memory_order_release);
        if (physical >= 0 && sceKernelReleaseDirectMemory(physical, SparseSlot) != 0) std::abort();
    }
}
// Blocks packing freed, kept for unpacking only (an unpack overwrites the whole block, so they are
// not zeroed). A burst of packing under a short pool is followed by reads of some of those slots: a
// read whose unpack found no block waited in its fault handler for up to 2 s, and with dozens of them
// the threads the GPU's work waits on stalled until the driver declared the device lost (Mario Kart
// World: every GPU hang came seconds after ~1.3 GB was packed). EDEN_CRAM_UNPACK_KEEP_MIB (default
// 256, at most 512) sets how many are kept.
std::size_t UnpackKeepTarget() noexcept {
    // (EglantinePS5) Read each time, like ReserveTarget: a game's own default is set when it launches.
    const char* value = std::getenv("EDEN_CRAM_UNPACK_KEEP_MIB");
    const std::size_t mib = value != nullptr ? std::strtoull(value, nullptr, 10) : 256;
    return std::min(UnpackKeepBlocks, mib / (SparseSlot >> 20));
}
bool KeepForUnpack(std::int64_t physical) noexcept {
    Spin(unpack_keep_lock);
    const std::size_t count = unpack_keep_count.load(std::memory_order_relaxed);
    const bool kept = count < UnpackKeepTarget();
    if (kept) {
        unpack_keep[count] = physical;
        unpack_keep_count.store(count + 1, std::memory_order_relaxed);
    }
    unpack_keep_lock.clear(std::memory_order_release);
    return kept;
}
bool UnpackBlock(std::int64_t* physical) noexcept {
    Spin(unpack_keep_lock);
    const std::size_t count = unpack_keep_count.load(std::memory_order_relaxed);
    const bool ok = count > 0;
    if (ok) {
        *physical = unpack_keep[count - 1];
        unpack_keep_count.store(count - 1, std::memory_order_relaxed);
    }
    unpack_keep_lock.clear(std::memory_order_release);
    return ok;
}
void EmptyUnpackKeep() noexcept {
    Spin(unpack_keep_lock);
    for (std::size_t i = 0; i < unpack_keep_count.load(std::memory_order_relaxed); ++i)
        if (sceKernelReleaseDirectMemory(unpack_keep[i], SparseSlot) != 0) std::abort();
    unpack_keep_count.store(0, std::memory_order_relaxed);
    unpack_keep_lock.clear(std::memory_order_release);
}
void EmptyReserve() noexcept {
    EmptyUnpackKeep();
    Spin(reserve_lock);
    for (std::size_t i = 0; i < reserve_count.load(std::memory_order_relaxed); ++i)
        if (sceKernelReleaseDirectMemory(reserve[i], SparseSlot) != 0) std::abort();
    reserve_count.store(0, std::memory_order_relaxed);
    reserve_lock.clear(std::memory_order_release);
}
#endif

// One more slot shows `physical`; the first one makes it a shared block. False when the table is full.
bool ShareBlock(std::int64_t physical) noexcept {
    Spin(shared_lock);
    std::size_t free_entry = SharedBlocks;
    bool done = false;
    for (std::size_t i = 0; i < SharedBlocks && !done; ++i) {
        if (shared_refs[i] > 0 && shared_block[i] == physical) {
            ++shared_refs[i];
            done = true;
        } else if (shared_refs[i] == 0 && free_entry == SharedBlocks) {
            free_entry = i;
        }
    }
    if (!done && free_entry < SharedBlocks) {
        shared_block[free_entry] = physical;
        shared_refs[free_entry] = 1;
        done = true;
    }
    shared_lock.clear(std::memory_order_release);
    return done;
}
// One slot less shows `physical`: the references left (0: the block is no longer shown).
int UnshareBlock(std::int64_t physical) noexcept {
    Spin(shared_lock);
    int left = 0;
    for (std::size_t i = 0; i < SharedBlocks; ++i)
        if (shared_refs[i] > 0 && shared_block[i] == physical) {
            left = --shared_refs[i];
            break;
        }
    shared_lock.clear(std::memory_order_release);
    return left;
}

// ---- Units: a packed slot in 64 KiB units ----
// After PS5_Lichii's guest memory (mihawk, codeberg.org/mihawk/PS5_Lichii, src/common/host_memory.cpp:
// Ps5TrimZeroUnits, Ps5CommitOnTouch), which keeps all of the guest's memory in 64 KiB units, packs
// the cold ones with zstd, sends those that will not pack to the swap store, and brings one unit
// back at a touch. Here memory in use stays in 2 MiB blocks: the driver takes the pool in 2 MiB
// pieces, and a slot in use is one mapping. It is the slot nothing touches that goes in units:
//   - a unit of zeroes keeps nothing;
//   - a unit zstd brings to UnitPackMax or less stays in memory, in the slot's piece of the packed store;
//   - a unit whose bytes the swap store holds, or may be given (a request after a failed
//     allocation; EDEN_SWAP_PASS=2), is there;
//   - a unit that could only go with a write nobody asked for stays, in a unit of memory of its own.
// Such a slot is Packed and has no block, and its address space is a reservation. A touch brings
// back the unit touched and no other: 64 KiB of memory and one read, where a slot packed whole
// took 2 MiB and 32. That is what a touch costs in Lichii, and why its pass can send memory ahead
// of need: here the same pass ended Mario Kart World sessions while a touch brought 2 MiB back.
//
// Units of memory come from slabs, 2 MiB blocks of the pool cut in 32, so that what units give
// back returns to the pool in pieces the driver can take. A slab keeps a view of its own; units are
// filled and read through it. A unit with memory is mapped at its address (awake), or not mapped at
// all (idle): taking access away is one reservation over the whole slot, giving it back one mapping
// (Lichii's docs/ps5/kernel-calls.md: a map costs 2 us, a protection change 26 to 43). Units still
// idle after IdleSeconds go the way the slot's others went. A slot whose 32 units all have memory
// again is made whole (Own).
//
// With the 64-bit fastmem window (range.aliases) a touch brings the whole slot back, as before: the
// window shows a slot's block, and a slot in units has none.
// EDEN_CRAM_UNITS=0: slots are packed whole, as before (LZ4, or all of the slot in the swap store).
// A slot goes in units when that gives back this much; less, with units that stay, is not worth a
// slot in pieces.
constexpr std::size_t UnitMinGain = std::size_t{512} << 10;
struct UnitSlot {
    std::uint32_t here = 0;       // units with memory of their own (a slab unit; swap_units has which)
    std::uint32_t idle = 0;       // of those: not mapped now
    std::uint32_t idle_since = 0; // when its units were last made idle (ColdNow)
    std::uint32_t dead = 0;       // bytes of the slot's packed piece whose units came back
    std::uint32_t reading = 0;    // of those: mapped read-only by the unit map, so a write faults
};
UnitSlot* unit_slots = nullptr;       // per slot (made with the packed table; the slot's lock)
std::uint16_t* unit_bytes = nullptr;  // per unit: its bytes in the slot's packed piece
std::uint8_t* unit_poor = nullptr;    // per slot: little of it would go without a write (until it is written)
std::atomic<std::uint64_t> unit_slots_made{0}, unit_backs{0}, unit_zero_reads{0}, unit_woken{0}, unit_evicted{0};
std::atomic<std::uint64_t> unit_moved{0}, unit_whole{0}, unit_packed{0}, unit_stayed{0}, unit_back_ns{0};
// The per-unit map (EDEN_SWAP_UNIT_MAP; "Units"; src/swap_unit_map.h): per slot, where the store
// holds each unit's bytes and whether a guest wrote the unit since (made with the packed table,
// only with the switch on; under the slot's lock).
// The table carries its slot count with its pointer: a reader bounds a slot by the count of the
// table it read, never by one made for another table. It is published with a seq_cst store once
// its maps are filled; UnitMapFor reads it with a seq_cst load, so no reader sees a map before
// its fill. A later pass whose range has more slots publishes a larger table, and the maps of the
// smaller one start over: a map's places are only as good as the pass that recorded them, and the
// pack of the new range works those units out once.
// A replaced table is not freed at once: a fault handler may hold one of its maps while it waits
// for its slot. `unit_map_readers` counts the readers that hold a map (up at UnitMapFor, down at
// UnitMapLeave when the reader is done with it), and a replaced table is freed only when that count
// is 0. The pointer and the count are both seq_cst: a reader reads the pointer again after its
// count is up, so it can never use a table that a writer's count check freed in between. The
// writer checks the count and never waits for a reader, which may itself wait for pack_mutex.
// The reader that leaves last does not free the table: it may be a fault handler, and a signal
// handler must not free memory. It marks a reclaim as due (`unit_map_reclaim_due`), and the next
// point that may free frees the table: a pack pass, UnitMapMake, the host check's reset, a scan
// pass (which runs every 20 s and takes only the retired list's lock), or the service's stop,
// which frees every table left.
struct UnitMapTable {
    std::size_t slots = 0;                  // the maps this table holds
    Eden::SwapUnitMap::Map* maps = nullptr; // `slots` of them
    UnitMapTable* retired_next = nullptr;   // (unit_map_retired_mutex: the table this one replaced, and its own)
};
std::atomic<UnitMapTable*> unit_map{nullptr};
std::atomic<std::uint32_t> unit_map_readers{0}; // (readers that hold a map; pack_mutex not needed to read)
// (The replaced tables, and the lock that guards the list. A pack pass pushes while it holds
// pack_mutex; a reclaim runs where that lock is held (a pass, UnitMapMake, the reset, the stop) or
// on a scan pass, which holds the list's lock alone. The list's own lock is all either needs, so a
// reclaim never waits for pack_mutex. The frees stay outside a signal handler: the last reader
// only marks the reclaim.)
std::mutex unit_map_retired_mutex;
UnitMapTable* unit_map_retired = nullptr;       // (unit_map_retired_mutex: replaced tables, held or not)
std::atomic<bool> unit_map_reclaim_due{false};  // (a reader left last: a reclaim may free now)
std::atomic<std::uint64_t> unit_map_tables_freed{0}; // (tables freed, for the host check; not a log field)
// The slot's map, or null: the switch is off, the table is not there, or the GPU's caches hold
// pages of the slot. A write of the GPU's does not fault, so the map could miss it; such a slot's
// units are worked out each time, as without the map. (The slot is locked.) The map is cleared
// here and not kept: a GPU write seen by no fault makes every place it knew untrustworthy, and no
// counter can say whether such a write came, so a stale map would reuse bytes it must not.
// (Accepted trade-off: a slot that flakes between GPU-cached and not clears its map at each
// transition and works every unit out on the next pack. A generation counter could keep the
// places across the clear, but it cannot show that no GPU write reached them meanwhile.)
// (EDEN_SWAP_UNIT_MAP) Drops what a map knew and stamps the store's epoch on it. The places that
// went with the store that is gone are counted, so an operator sees the map was rebuilt; the pack
// then works every unit out. The caller holds the slot's lock.
void UnitMapRestart(Eden::SwapUnitMap::Map* map, std::uint32_t epoch) noexcept {
    std::uint32_t dropped = 0;
    for (const std::uint32_t place : map->known) dropped += place != Eden::SwapUnitMap::None ? 1 : 0;
    map->Clear();
    map->epoch = epoch;
    swap_map_stale.fetch_add(dropped, std::memory_order_relaxed);
}
// (EDEN_SWAP_UNIT_MAP) The pack planned its units against the store `epoch` names, and that store
// is gone: every place the map holds names bytes the store no longer has there. The map is dropped
// and stamped for the store that is here, and the places it knew are counted (unit_map_stale).
// True when it was dropped. The caller holds the slot's lock and pack_mutex; on the service's path
// the store cannot start over while pack_mutex is held, so a true is a caller outside that
// contract (the host check drives it).
bool UnitMapAbandon(Eden::SwapUnitMap::Map* map, std::uint32_t epoch) noexcept {
    if (map == nullptr) return false;
    const std::uint32_t current = swap_map_epoch.load(std::memory_order_seq_cst);
    if (map->epoch == epoch && current == epoch) return false;
    UnitMapRestart(map, current);
    return true;
}
Eden::SwapUnitMap::Map* UnitMapFor(std::size_t slot) noexcept {
    if (!swap_unit_map_on) return nullptr;
    for (;;) {
        UnitMapTable* const table = unit_map.load(std::memory_order_seq_cst);
        if (table == nullptr) return nullptr;
        // (A reader shows itself before it reads the table: a replaced table is freed only when
        // this count is 0. The pointer is read again after the count, and both the pointer and the
        // count are seq_cst, so a table the writer's count check freed in between cannot be read
        // again here: the store that freed it precedes the count check, and the check precedes
        // this reader's count in the one total order. The loop then takes the current table.)
        unit_map_readers.fetch_add(1, std::memory_order_seq_cst);
        if (unit_map.load(std::memory_order_seq_cst) != table) {
            UnitMapLeave();
            continue;
        }
        if (slot >= table->slots) {
            UnitMapLeave();
            return nullptr;
        }
        if (auto* const cached = gpu_cached_table.load(std::memory_order_acquire);
            cached != nullptr && slot < gpu_cached_slots && cached[slot].load(std::memory_order_acquire) > 0) {
            table->maps[slot].Clear(); // (its pages are not ours to watch: as for the memo, what it knew goes)
            UnitMapLeave();
            return nullptr;
        }
        Eden::SwapUnitMap::Map* const map = table->maps + slot;
        // (EDEN_SWAP_UNIT_MAP) The places name slots of the store that was here when the map recorded
        // them. The store starts over and copies hot slots to new numbers, and each of those stamps a
        // new epoch: a map of another epoch has nothing the pack may reuse, so it is cleared and
        // counted, and the pack works its units out again.
        const std::uint32_t epoch = swap_map_epoch.load(std::memory_order_seq_cst);
        if (map->epoch != epoch) UnitMapRestart(map, epoch);
        return map; // (the reader stays counted until UnitMapLeave)
    }
}
// A reader leaves: the table it held may go once no reader is left. The reader that leaves last
// does not free it (it may be a fault handler, and a signal handler must not free memory): it
// marks a reclaim as due, and the next point that may free frees the table.
void UnitMapLeave() noexcept {
    if (unit_map_readers.fetch_sub(1, std::memory_order_seq_cst) == 1)
        unit_map_reclaim_due.store(true, std::memory_order_seq_cst);
}

// What the store holds of the slot after a pack (`records`: what swap_units says of each unit): a
// unit of zeroes, a store slot + 1, or nothing. Only the units in `mask` are recorded: a unit that
// stayed in memory keeps what the map knew of it. The caller holds the slot's lock. `epoch`: the
// store's epoch the caller read before it planned the units (the value UnitsOut took); the map must
// be that store's map and that value must still be the store's. False when either is not: nothing
// is recorded, and the map is dropped and stamped for the store that is here. (On the service's
// path the pack holds pack_mutex from UnitMapFor to here, and every epoch change takes pack_mutex,
// so the value cannot go stale; the false is the guard for a caller outside that.)
bool UnitMapStore(Eden::SwapUnitMap::Map* map, const std::uint32_t* records, std::uint32_t mask,
                  std::uint32_t epoch) noexcept {
    if (map == nullptr) return true;
    // (EDEN_SWAP_UNIT_MAP) Both halves are the one value the pack read before it planned the units:
    // the map is this store's (`map->epoch == swap_map_epoch.load()`), and it is the map that plan
    // used (`map->epoch == epoch`). A store that started over after the read fails both.
    if (map->epoch == swap_map_epoch.load(std::memory_order_seq_cst) && map->epoch == epoch) {
        for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
            if (!(mask >> unit & 1)) continue;
            const std::uint32_t record = records[unit];
            if (record == UnitZero) map->Stored(unit, Eden::SwapUnitMap::Zero);
            else if (record != 0 && (record & (UnitHere | UnitPacked)) == 0) map->Stored(unit, record);
            else map->Stored(unit, Eden::SwapUnitMap::None);
        }
        return true;
    }
    // (The plan's store is not this one: the map starts over at this epoch, and its units are due
    // for the next pack.)
    UnitMapRestart(map, swap_map_epoch.load(std::memory_order_seq_cst));
    return false;
}

// A table of `slots` maps, every map on and stamped with the store's epoch, published once it is
// filled (pack_mutex held; the pack pass, and the host's check). False when its memory cannot be
// had: the table that was there stays. A table this one replaces stays for a reader that already
// loaded it, and is freed by UnitMapReclaim once no reader is left.
bool UnitMapMake(std::size_t slots) noexcept {
    if (slots == 0) return false;
    auto* const table = new (std::nothrow) UnitMapTable;
    if (table == nullptr) return false;
    table->maps = new (std::nothrow) Eden::SwapUnitMap::Map[slots];
    if (table->maps == nullptr) {
        delete table;
        return false;
    }
    const std::uint32_t epoch = swap_map_epoch.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < slots; ++i) {
        table->maps[i].on = true;
        table->maps[i].epoch = epoch;
    }
    table->slots = slots;
    UnitMapTable* const previous = unit_map.load(std::memory_order_seq_cst);
    unit_map.store(table, std::memory_order_seq_cst);
    // (The table this one replaces goes on the retired list after the pointer stops naming it, so
    // a reader that leaves last can never free a table the pointer still names.)
    if (previous != nullptr) {
        const std::lock_guard retire{unit_map_retired_mutex};
        previous->retired_next = unit_map_retired;
        unit_map_retired = previous;
    }
    UnitMapReclaim(); // (a table replaced earlier and left by its reader may go now)
    return true;
}

// Frees the tables a later table replaced. Each table is freed once: it is on the retired list or
// it is the current table, never both. The list's lock is held while it is emptied, so a scan pass
// may call this while a pack under pack_mutex pushes. A reader that left last has already stopped
// using its map: the count is seq_cst, and it is read here the same way.
void UnitMapRetiredDrop() noexcept {
    const std::lock_guard retire{unit_map_retired_mutex};
    while (unit_map_retired != nullptr) {
        UnitMapTable* const next = unit_map_retired->retired_next;
        delete[] unit_map_retired->maps;
        delete unit_map_retired;
        unit_map_retired = next;
        unit_map_tables_freed.fetch_add(1, std::memory_order_relaxed);
    }
    unit_map_reclaim_due.store(false, std::memory_order_relaxed);
}

// Frees the tables a later table replaced, once no reader can hold one. It runs at the next point
// that may free: a pack pass, UnitMapMake, the host check's reset, the service's stop, or a scan
// pass (which asks for the list's lock alone and never for pack_mutex). A table whose reader is
// still there stays for the next call: a reader may wait for pack_mutex while it holds its map, so
// the writer checks the count and never waits for it.
void UnitMapReclaim() noexcept {
    if (unit_map_readers.load(std::memory_order_seq_cst) != 0) return;
    UnitMapRetiredDrop();
}

// Frees the map's tables and their maps, once each. The caller stops every thread that could hold
// one (the service's stop), or holds the only lock one is made under (the host's check).
void UnitMapFree() noexcept {
    if (UnitMapTable* const table = unit_map.exchange(nullptr, std::memory_order_acq_rel); table != nullptr) {
        delete[] table->maps;
        delete table;
        unit_map_tables_freed.fetch_add(1, std::memory_order_relaxed);
    }
    UnitMapRetiredDrop();
}

bool UnitsWanted() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_CRAM_UNITS");
        return value == nullptr || value[0] != '0';
    }();
    return on && &ZSTD_createCCtx != nullptr && &ZSTD_createDCtx != nullptr && &ZSTD_compressCCtx != nullptr &&
           &ZSTD_decompressDCtx != nullptr && &ZSTD_isError != nullptr;
}
// One context to pack with (pack_mutex), eight to unpack with (fault handlers, which must not
// allocate: they are made here, once).
ZSTD_CCtx_s* unit_cctx = nullptr;
[[maybe_unused]] std::uint8_t* unit_late = nullptr; // (EDEN_SWAP_MEMO_PACK) one unit packed late: UnitPackMax bytes (pack_mutex)
constexpr std::size_t UnitDctxs = 8;
std::atomic<ZSTD_DCtx_s*> unit_dctx[UnitDctxs];
std::atomic<bool> unit_zstd_ready{false};
bool UnitZstdStart() noexcept {
    if (unit_zstd_ready.load(std::memory_order_acquire)) return true;
    if (!UnitsWanted()) return false;
    if (unit_cctx == nullptr) unit_cctx = ZSTD_createCCtx();
    if (unit_cctx == nullptr) return false;
    for (auto& context : unit_dctx)
        if (context.load(std::memory_order_relaxed) == nullptr) {
            ZSTD_DCtx_s* const made = ZSTD_createDCtx();
            if (made == nullptr) return false;
            context.store(made, std::memory_order_release);
        }
    unit_zstd_ready.store(true, std::memory_order_release);
    return true;
}
bool UnitUnzstd(void* to, const void* from, std::size_t size) noexcept {
    for (;;) {
        for (auto& context : unit_dctx) {
            ZSTD_DCtx_s* const taken = context.exchange(nullptr, std::memory_order_acquire);
            if (taken == nullptr) continue;
            const std::size_t out = ZSTD_decompressDCtx(taken, to, SwapUnit, from, size);
            context.store(taken, std::memory_order_release);
            return out == SwapUnit;
        }
        sched_yield(); // all eight are unpacking
    }
}

// Compression is one stage of the EDEN_SWAP_TIME line (EDEN_SWAP_TIMERS).
std::size_t SwapCompress(ZSTD_CCtx_s* context, void* to, const void* from) noexcept {
    if (!SwapTimersOn()) return ZSTD_compressCCtx(context, to, UnitPackMax, from, SwapUnit, 1);
    const std::uint64_t start = SwapNow();
    const std::size_t size = ZSTD_compressCCtx(context, to, UnitPackMax, from, SwapUnit, 1);
    SwapStageAdd(swap_compress_hash_ns, swap_compress_hashes, SwapNow() - start);
    return size;
}

// What each unit in `mask` of the 2 MiB at `bytes` becomes when it leaves (pack_mutex held): units[u]
// gets UnitZero, UnitPacked | its place in `packed` (sizes[u] bytes; `packed` is SparseSlot long and
// filled from `used` on), a slot of the swap store + 1, or 0 for a unit that stays: it would need a
// write that `writes`, the budget or the store's room do not allow. Returns the new `used`.
// `memo`, `memo_values` (EDEN_SWAP_MEMO; null without it): the memo of the slot these units are of
// and its 32 values. The caller holds the slot's lock, and `bytes` are the units the memo is about.
// `map` (EDEN_SWAP_UNIT_MAP; null without it): the slot's per-unit map. A unit the map knows a clean
// place for takes that place and no work follows, whatever this call's budget and the store's room.
// `map_epoch`: the store's epoch the caller read before this call. A place the map holds is only
// reused while the map's epoch is that one value: the caller passes the same value to UnitMapStore,
// so the plan and the record are of one store, never of two.
// The caller records the pack's outcome with UnitMapStore.
std::size_t UnitsOut(const std::uint8_t* bytes, std::uint32_t mask, std::uint32_t* units, std::uint16_t* sizes,
                     std::uint8_t* packed, std::size_t used, SwapWrites writes, bool* wrote, UnitMemo* memo,
                     std::uint64_t* memo_values, std::uint32_t* late, std::uint32_t map_epoch,
                     Eden::SwapUnitMap::Map* map) noexcept {
    // `late` (EDEN_SWAP_MEMO_PACK; null without it): gets a bit for each unit that was given its
    // place and size in `packed` from the memo, without its bytes. The caller packs those with
    // UnitsPackLate before it uses `packed`, or drops what this call answered.
    if (late != nullptr) *late = 0;
    std::uint64_t hashes[SwapUnits];
    std::uint32_t fresh = 0;
    std::size_t found = 0, zeroes = 0, reused = 0;
    const bool store = SwapOn();
    // The memo: used (EDEN_SWAP_MEMO=1), or only compared with what is worked out (2).
    if (memo_values == nullptr) memo = nullptr;
    const bool trust = memo != nullptr && UnitMemoMode() == 1;
    const bool check = memo != nullptr && UnitMemoMode() == 2;
    const bool pack_memo = memo != nullptr && UnitMemoPack();
    std::uint64_t compress_skips = 0, hash_skips = 0, find_skips = 0, stale = 0, defers = 0;
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        if (!(mask >> unit & 1)) continue;
        const std::uint32_t bit = 1u << unit;
        const std::uint8_t* const here = bytes + unit * SwapUnit;
        units[unit] = 0;
        sizes[unit] = 0;
        // (EDEN_SWAP_UNIT_MAP) The store already holds these bytes, and no write has reached the
        // unit since the map recorded them: it goes out with no compression call, no hash, no
        // lookup and no data write (AC 2 and AC 3). A unit that stays in memory, with no place, is
        // worked out.
        // A place is only as good as the store that gave it: the store starts over, and a slot it
        // appends takes its number from what the store holds now. A place past swap_count names no
        // bytes of this store, so the map drops it and the unit is worked out as before.
        std::uint32_t place = 0;
        // (EDEN_SWAP_UNIT_MAP) The map's place is only good for the store that stamped the map.
        // `map_epoch` is the one value the caller read before this call and hands to UnitMapStore,
        // so a plan never mixes two stores: if the store started over before that read, the map
        // was already dropped and stamped, and no place it holds names this store's bytes. (The
        // pack holds pack_mutex from UnitMapFor to UnitMapStore, and every epoch change takes
        // pack_mutex, so on the service's path this check never fails; it is the guard for a
        // caller outside that, together with the pack's abandon of what it planned.)
        if (map != nullptr && map->epoch == map_epoch && map->Reuse(unit, &place)) {
            if (place != Eden::SwapUnitMap::Zero && place > swap_count) {
                map->Stored(unit, Eden::SwapUnitMap::None);
                swap_map_stale.fetch_add(1, std::memory_order_relaxed);
            } else {
                units[unit] = place == Eden::SwapUnitMap::Zero ? UnitZero : place;
                if (place == Eden::SwapUnitMap::Zero) ++zeroes;
                else ++found;
                ++reused;
                // (The memo and the map would name the same place; the map's word is the newer one.
                // Forgetting the unit costs nothing and keeps a checked memo from calling it stale.)
                if (memo != nullptr) {
                    memo->raw &= ~bit;
                    memo->hashed &= ~bit;
                    memo->found &= ~bit;
                    memo->packs &= ~bit;
                }
                continue;
            }
        }
        const bool known_raw = memo != nullptr && (memo->raw & bit) != 0;
        const bool known_hash = memo != nullptr && (memo->hashed & bit) != 0;
        const bool known_found = memo != nullptr && (memo->found & bit) != 0;
        // (Read before anything below writes the unit's value.)
        const bool known_packs = pack_memo && (memo->packs & bit) != 0;
        const std::size_t known_size = known_packs ? static_cast<std::size_t>(memo_values[unit]) : 0;
        if (SwapUnitZero(here)) {
            units[unit] = UnitZero;
            ++zeroes;
            if (memo != nullptr) {
                // (The memo never knows a unit of zeroes: one that it knows has been written.)
                if (known_raw || known_hash || known_found || known_packs) ++stale;
                memo->packs &= ~bit;
                memo->raw &= ~bit;
                memo->hashed &= ~bit;
                memo->found &= ~bit;
            }
            continue;
        }
        // (A capacity of UnitPackMax: zstd gives up where the unit would be larger.)
        // (The memo: zstd gives the same answer for the same bytes, so one it could not pack is not asked again.)
        const bool may_pack = used + UnitPackMax <= SparseSlot && unit_cctx != nullptr;
        std::size_t size = 0;
        if (may_pack && trust && late != nullptr && unit_late != nullptr && known_packs && !known_raw && known_size != 0 &&
            known_size <= UnitPackMax) {
            // (EDEN_SWAP_MEMO_PACK) zstd packed these bytes to this size at the last look. The unit
            // gets its place; its bytes are packed when they are needed (UnitsPackLate, which
            // also sees a size that is not the memo's). The memo stays as it is.
            units[unit] = UnitPacked | static_cast<std::uint32_t>(used);
            sizes[unit] = static_cast<std::uint16_t>(known_size);
            used += known_size;
            *late |= bit;
            ++defers;
            continue;
        }
        if (may_pack && trust && known_raw) ++compress_skips;
        else if (may_pack) size = SwapCompress(unit_cctx, packed + used, here);
        if (size != 0 && !ZSTD_isError(size) && size <= UnitPackMax) {
            if (memo != nullptr) {
                if (known_raw) ++stale;
                if (check && known_packs && known_size != size) ++stale;
                memo->raw &= ~bit;
                memo->hashed &= ~bit;
                memo->found &= ~bit;
                memo->packs &= ~bit;
                if (pack_memo) {
                    memo_values[unit] = size;
                    memo->packs |= bit;
                }
            }
            units[unit] = UnitPacked | static_cast<std::uint32_t>(used);
            sizes[unit] = static_cast<std::uint16_t>(size);
            used += size;
            continue;
        }
        if (memo != nullptr && may_pack) memo->raw |= bit; // zstd was asked, now or for the memo, and could not
        if (memo != nullptr) {
            // (The unit's value is a hash or a store slot from here on, or nothing: never a size.
            // A unit that zstd packed at the last look and cannot pack now has been written.)
            if (check && known_packs && may_pack) ++stale;
            memo->packs &= ~bit;
        }
        if (!store) continue;
        const std::uint64_t value = known_hash || known_found ? memo_values[unit] : 0;
        const bool value_is_slot = known_found && value != 0 && value <= swap_count;
        if (trust && value_is_slot) {
            // The store holds these bytes there: they were compared, or appended, when the memo was made.
            units[unit] = static_cast<std::uint32_t>(value);
            ++found;
            ++hash_skips;
            ++find_skips;
            continue;
        }
        if (trust && known_hash) {
            hashes[unit] = value;
            ++hash_skips;
        } else {
            hashes[unit] = SwapTimedHash(here);
        }
        units[unit] = SwapFind(here, hashes[unit]);
        if (check) {
            if (known_hash && value != hashes[unit]) ++stale;
            if (known_found) {
                // (By its bytes: the store may hold them in two slots, and the lookup names the other.)
                std::uint8_t held[SwapUnit];
                const bool held_ok = value_is_slot && SwapHeld(held, static_cast<std::uint32_t>(value - 1));
                if (!held_ok || std::memcmp(held, here, SwapUnit) != 0) ++stale;
            }
        }
        if (units[unit] != 0) ++found;
        else if (writes != SwapWrites::None) fresh |= bit;
        if (memo != nullptr) {
            if (units[unit] != 0) {
                memo_values[unit] = units[unit];
                memo->found |= bit;
                memo->hashed &= ~bit;
            } else {
                memo_values[unit] = hashes[unit];
                memo->hashed |= bit;
                memo->found &= ~bit;
            }
        }
    }
    if (memo != nullptr) {
        swap_memo_compress_skips.fetch_add(compress_skips, std::memory_order_relaxed);
        swap_memo_hash_skips.fetch_add(hash_skips, std::memory_order_relaxed);
        swap_memo_find_skips.fetch_add(find_skips, std::memory_order_relaxed);
        swap_memo_stale.fetch_add(stale, std::memory_order_relaxed);
        swap_memo_pack_defers.fetch_add(defers, std::memory_order_relaxed);
    }
    swap_map_reused.fetch_add(reused, std::memory_order_relaxed);
    if (fresh != 0) {
        const std::size_t count = static_cast<std::size_t>(__builtin_popcount(fresh));
        // (EDEN_SWAP_REUSE: with no room, the units go into a run of slots that earlier sessions
        // left and that no page of this session holds. The pack pass, and the recovery it serves,
        // take this path, not SwapOutSlot's.)
        const bool room = swap_count + count <= swap_limit;
        const std::uint32_t reused_run = room ? 0 : SwapReuseFind(static_cast<std::uint32_t>(count));
        if (!room && reused_run == 0) {
            swap_full.fetch_add(1, std::memory_order_relaxed);
            swap_refused = true;
            swap_refused_room = true;
        } else if (!SwapBudget(count * SwapUnit, writes == SwapWrites::Urgent)) {
            swap_refused = true;
            swap_refused_room = false;
        } else {
            // One write for them, side by side (SwapOutSlot has why).
            std::uint64_t gathered[SwapUnits];
            std::size_t next = 0;
            for (std::size_t unit = 0; unit < SwapUnits; ++unit)
                if (fresh >> unit & 1) {
                    gathered[next] = hashes[unit];
                    std::memcpy(swap_gather + next * SwapUnit, bytes + unit * SwapUnit, SwapUnit);
                    ++next;
                }
            const std::uint32_t first = reused_run != 0 ? SwapWriteReused(swap_gather, gathered, count, reused_run - 1)
                                                        : SwapAppend(swap_gather, gathered, count);
            if (first == 0) {
                SwapOff("a write failed");
            } else {
                next = 0;
                for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
                    if (!(fresh >> unit & 1)) continue;
                    units[unit] = first + static_cast<std::uint32_t>(next++);
                    if (memo != nullptr) { // (the store holds it now)
                        memo_values[unit] = units[unit];
                        memo->found |= 1u << unit;
                        memo->hashed &= ~(1u << unit);
                    }
                }
                if (wrote != nullptr) *wrote = true;
            }
        }
    }
    // (EDEN_SWAP_LAST_HIT: every unit under `mask` that ended in the store this call takes this
    // session's marker; a unit that stayed in memory, or in the packed store, has none.)
    if (swap_last_hit_on)
        for (std::size_t unit = 0; unit < SwapUnits; ++unit)
            if ((mask >> unit & 1) && units[unit] != 0 && units[unit] <= swap_count) SwapMarkHit(units[unit] - 1);
    swap_found.fetch_add(found, std::memory_order_relaxed);
    swap_zero_units.fetch_add(zeroes, std::memory_order_relaxed);
    swap_hashed_units.fetch_add(found + zeroes, std::memory_order_relaxed);
    return used;
}
// (EDEN_SWAP_MEMO_PACK) The units of `late` that UnitsOut gave a place and a size from the memo are
// packed now, from the same `bytes`, each into its place in `packed` (pack_mutex held). False when
// zstd does not give a unit the size the memo had: the memo was stale, `packed` must not be used,
// and the caller forgets the memo and leaves the slot as it is. Each unit is packed aside first
// (unit_late), so one that comes out longer writes over no other unit's bytes.
[[maybe_unused]] bool UnitsPackLate(const std::uint8_t* bytes, std::uint32_t late, const std::uint32_t* units,
                                    const std::uint16_t* sizes, std::uint8_t* packed) noexcept {
    if (late == 0) return true;
    if (unit_late == nullptr || unit_cctx == nullptr) return false;
    std::uint64_t packed_now = 0;
    bool same = true;
    for (std::size_t unit = 0; unit < SwapUnits && same; ++unit) {
        if (!(late >> unit & 1)) continue;
        const std::size_t size = SwapCompress(unit_cctx, unit_late, bytes + unit * SwapUnit);
        same = size != 0 && !ZSTD_isError(size) && size == sizes[unit] && (units[unit] & UnitPacked) != 0 &&
               units[unit] != UnitZero;
        if (!same) break;
        std::memcpy(packed + (units[unit] & UnitIndex), unit_late, size);
        ++packed_now;
    }
    swap_memo_pack_late.fetch_add(packed_now, std::memory_order_relaxed);
    if (!same) swap_memo_stale.fetch_add(1, std::memory_order_relaxed);
    return same;
}
// A unit's 64 KiB into `to`, from its record (not one with memory of its own): zeroes, its bytes in
// the slot's packed piece, or its slot of the swap store, checked against the hash the store's
// index has for it. A fault handler: no lock, nothing allocated. False when they did not come back
// as they went.
bool UnitFill(std::uint8_t* to, std::uint32_t record, std::uint16_t size, const std::uint8_t* piece) noexcept {
    if (record == UnitZero) {
        std::memset(to, 0, SwapUnit);
        return true;
    }
    if (record & UnitPacked) return piece != nullptr && UnitUnzstd(to, piece + (record & UnitIndex), size);
    if (record == 0 || record > SwapMaxSlots) return false;
    // (EDEN_SWAP_DATA_BATCH: a slot the call has not written yet is in the buffer.)
    if (SwapPendingRead(to, record - 1)) return SwapUnitHash(to) == swap_hashes[record - 1];
    return SwapReadAt(swap_store_fd, to, SwapUnit, std::uint64_t{record - 1} * SwapUnit) &&
           SwapUnitHash(to) == swap_hashes[record - 1];
}

#ifdef PS5_NATIVE
// Slabs: blocks of the pool cut into units. slab i is seen at slab_base + i * 2 MiB by the service
// alone, for as long as it has a unit taken.
constexpr std::size_t UnitSlabs = 4096;
std::uintptr_t slab_base = 0;
std::int64_t slab_physical[UnitSlabs];
std::uint32_t slab_used[UnitSlabs];
std::uint32_t* slab_owner = nullptr; // per unit of a slab: slot * SwapUnits + unit + 1 of who has it
std::atomic_flag slab_lock = ATOMIC_FLAG_INIT;
std::atomic<std::size_t> slab_held{0}, slab_units{0};
// (pack_mutex held; not in a fault handler)
bool SlabStart() noexcept {
    if (slab_base != 0) return true;
    if (slab_owner == nullptr) slab_owner = new (std::nothrow) std::uint32_t[UnitSlabs * SwapUnits]();
    if (slab_owner == nullptr) return false;
    void* address = reinterpret_cast<void*>(cpu_mapping_hint);
    if (sceKernelReserveVirtualRange(&address, UnitSlabs * SparseSlot, 0, SparseSlot) != 0) return false;
    for (std::size_t i = 0; i < UnitSlabs; ++i) slab_physical[i] = -1, slab_used[i] = 0;
    slab_base = reinterpret_cast<std::uintptr_t>(address);
    return true;
}
std::uint8_t* UnitView(std::uint32_t index) noexcept {
    return reinterpret_cast<std::uint8_t*>(slab_base + std::size_t{index} * SwapUnit);
}
std::int64_t UnitPhysical(std::uint32_t index) noexcept {
    return slab_physical[index / SwapUnits] + static_cast<std::int64_t>((index % SwapUnits) * SwapUnit);
}
// A unit of memory: from the first slab with room, else from a new one. `below`: only from slabs
// before that one, and no new slab (SlabCompact). False when the pool has no block.
bool UnitTake(std::uint32_t* index, std::size_t below = UnitSlabs) noexcept {
    Spin(slab_lock);
    std::size_t empty = UnitSlabs;
    for (std::size_t i = 0; i < below; ++i) {
        if (slab_physical[i] < 0) {
            if (empty == UnitSlabs) empty = i;
            continue;
        }
        if (slab_used[i] == 0xFFFFFFFFu) continue;
        const unsigned bit = static_cast<unsigned>(__builtin_ctz(~slab_used[i]));
        slab_used[i] |= 1u << bit;
        slab_lock.clear(std::memory_order_release);
        *index = static_cast<std::uint32_t>(i * SwapUnits + bit);
        slab_units.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    std::int64_t physical = -1;
    if (below != UnitSlabs || empty == UnitSlabs ||
        (eden_direct_low(SparseSlot, SparseSlot, 12, &physical) != 0 && !UnpackBlock(&physical) && !ReserveBlock(&physical))) {
        slab_lock.clear(std::memory_order_release);
        return false;
    }
    if (!MapSlot(slab_base + empty * SparseSlot, PROT_READ | PROT_WRITE, physical)) {
        slab_lock.clear(std::memory_order_release);
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    slab_physical[empty] = physical;
    slab_used[empty] = 1;
    slab_lock.clear(std::memory_order_release);
    *index = static_cast<std::uint32_t>(empty * SwapUnits);
    slab_held.fetch_add(SparseSlot, std::memory_order_relaxed);
    slab_units.fetch_add(1, std::memory_order_relaxed);
    return true;
}
// A unit of memory goes back (it is mapped at no address any more). A slab with none taken goes back
// to the pool. Returns whether one did.
bool UnitGive(std::uint32_t index) noexcept {
    const std::size_t slab = index / SwapUnits;
    std::int64_t gone = -1;
    Spin(slab_lock);
    slab_used[slab] &= ~(1u << (index % SwapUnits));
    slab_owner[index] = 0;
    // (Its view first: memory that went back must not stay in reach.)
    if (slab_used[slab] == 0 && MapSlot(slab_base + slab * SparseSlot, PROT_NONE, zero_block))
        gone = std::exchange(slab_physical[slab], -1);
    slab_lock.clear(std::memory_order_release);
    slab_units.fetch_sub(1, std::memory_order_relaxed);
    if (gone < 0) return false;
    if (sceKernelReleaseDirectMemory(gone, SparseSlot) != 0) std::abort();
    slab_held.fetch_sub(SparseSlot, std::memory_order_relaxed);
    return true;
}
bool MapUnit(std::uintptr_t at, int protection, std::int64_t physical) noexcept {
    void* address = reinterpret_cast<void*>(at);
    return sceKernelMapDirectMemory(&address, SwapUnit, protection, MAP_FIXED, physical, FinePage) == 0 &&
           address == reinterpret_cast<void*>(at);
}
#endif

// A slot in units gives up all it holds: its units of memory and its packed piece (the slot is
// locked, and its units are mapped nowhere any more, or its range is going).
void UnitForget(std::size_t slot) noexcept {
    UnitMemoForget(slot); // (EDEN_SWAP_MEMO)
    {
        const UnitMapScope map_scope{UnitMapFor(slot)}; // (EDEN_SWAP_UNIT_MAP)
        if (map_scope.map != nullptr) map_scope.map->Clear();
    }
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    if (table == nullptr || unit_slots == nullptr || swap_units == nullptr) return;
#ifdef PS5_NATIVE
    UnitSlot& state = unit_slots[slot];
    for (std::size_t unit = 0; unit < SwapUnits; ++unit)
        if (state.here >> unit & 1) (void)UnitGive(swap_units[slot * SwapUnits + unit] & UnitIndex);
    guest_committed.fetch_sub(static_cast<std::size_t>(__builtin_popcount(state.here)) * SwapUnit, std::memory_order_relaxed);
    state = {};
#endif
    if (table[slot].data != nullptr) {
        packed_bytes.fetch_sub(table[slot].size, std::memory_order_relaxed);
        StoreRelease(table[slot].data, table[slot].size);
    }
    packed_count.fetch_sub(1, std::memory_order_relaxed);
    std::memset(swap_units + slot * SwapUnits, 0, SwapUnits * sizeof(std::uint32_t));
    table[slot] = {};
}

#ifdef PS5_NATIVE
bool UnpackSlot(SparseRange& range, std::size_t slot, std::uint8_t* to, bool for_write) noexcept;
// A touch of a slot in units, at `address` (a fault handler; the slot is locked): the unit touched
// gets its memory back, and its access. *to: the slot's state afterwards. *shown_read_only: it was a
// read of a unit of zeroes, which shows the zero block now; a write there faults once more. False
// when the pool had no block for a new slab (the caller waits and asks again).
bool UnitBack(SparseRange& range, std::size_t slot, std::uintptr_t address, bool write, std::uint8_t* to,
              bool* shown_read_only) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    *to = SlotPacked;
    // The fastmem window shows whole blocks: once it is in use, the slot comes back whole. (The
    // range's table of aliases is no sign of it: every guest range has one.)
    if (window_seen.load(std::memory_order_relaxed)) return UnpackSlot(range, slot, to, false);
    const std::uint64_t start = SwapNow();
    const std::uintptr_t at = SlotAddress(range, slot);
    const std::size_t unit = (address - at) / SwapUnit;
    const std::uintptr_t unit_at = at + unit * SwapUnit;
    const std::uint32_t bit = 1u << unit;
    // (EDEN_SWAP_MEMO) Before anything is mapped: the unit touched may be written from here on.
    UnitMemoForgetUnits(slot, bit);
    UnitSlot& state = unit_slots[slot];
    std::uint32_t& record = swap_units[slot * SwapUnits + unit];
    const UnitMapScope map_scope{UnitMapFor(slot)}; // (EDEN_SWAP_UNIT_MAP: released when this handler returns)
    Eden::SwapUnitMap::Map* const map = map_scope.map;
    if (state.here & bit) {
        // It has its memory: mapped again if it was idle (else another thread came first).
        if (state.idle & bit) {
            // (EDEN_SWAP_UNIT_MAP) A unit the map knows a clean place for comes back readable
            // only: what the guest writes faults here again and marks it. A write, taken as it
            // is, marks it at once.
            std::uint32_t place = 0;
            const bool clean = map != nullptr && !write && map->Reuse(unit, &place);
            if (!MapUnit(unit_at, clean ? PROT_READ : (PROT_READ | PROT_WRITE), UnitPhysical(record & UnitIndex))) std::abort();
            state.idle &= ~bit;
            state.reading = clean ? (state.reading | bit) : (state.reading & ~bit);
            if (map != nullptr && write) {
                map->Written(unit);
                swap_map_written.fetch_add(1, std::memory_order_relaxed);
            }
            if (unit_poor != nullptr) unit_poor[slot] = 0; // it may be written now
            NoteTouched(slot);
            unit_woken.fetch_add(1, std::memory_order_relaxed);
            // (All 32 have memory and the block for the whole slot was not to be had then.)
            // (EDEN_SWAP_UNIT_MAP) A slot made whole is mapped read-write and the map watches it no
            // more: no reading mark may survive, or a later write would fault on a stale one. When
            // the block could not be got, the slot stays in units and keeps its marks.
            if (state.here == 0xFFFFFFFFu && UnpackSlot(range, slot, to, true)) state.reading = 0;
        } else if (write && (state.reading & bit)) {
            // (EDEN_SWAP_UNIT_MAP) It was left readable only when the store gave it back for a
            // read: the write that faulted here takes that away, and the map knows it was written.
            // (The map can be gone now, when the GPU took the slot: the mapping still changes.)
            if (!MapUnit(unit_at, PROT_READ | PROT_WRITE, UnitPhysical(record & UnitIndex))) std::abort();
            state.reading &= ~bit;
            if (map != nullptr) {
                map->Written(unit);
                swap_map_written.fetch_add(1, std::memory_order_relaxed);
            }
        }
        return true;
    }
    // Zeroes that are only read are the zero block's, as a slot of zeroes is.
    if (record == UnitZero && !write) {
        if (!MapUnit(unit_at, PROT_READ, zero_block)) std::abort();
        unit_zero_reads.fetch_add(1, std::memory_order_relaxed);
        *shown_read_only = true;
        return true;
    }
    std::uint32_t index = 0;
    if (!UnitTake(&index)) return false;
    if (!UnitFill(UnitView(index), record, unit_bytes[slot * SwapUnits + unit], static_cast<const std::uint8_t*>(table[slot].data))) {
        Note("EDEN_CRAM a unit's data did not come back as it went\n");
        std::abort(); // the guest's data is gone: never carry on
    }
    // (EDEN_SWAP_UNIT_MAP) The map's word on the unit, before its record becomes memory of its
    // own. A read of a unit the store holds leaves it as the store holds it, and it comes back
    // readable only, so a write faults here again and marks it. A write, and a unit the store does
    // not hold, are no longer what the map knew.
    bool clean = false;
    if (map != nullptr) {
        // (EDEN_SWAP_UNIT_MAP) Only a record the store writes may become the unit's place: a unit
        // of zeroes, or the store slot + 1. The record here may also be "here in memory"
        // (UnitHere | index) or "packed in the slot's piece" (UnitPacked | index); those name no
        // place in the store, exactly as UnitMapStore filters them.
        if (!write && (record == UnitZero || (record != 0 && (record & (UnitHere | UnitPacked)) == 0))) {
            map->Stored(unit, record);
            clean = true;
        } else if (write) {
            map->Written(unit);
            swap_map_written.fetch_add(1, std::memory_order_relaxed);
        } else {
            map->Stored(unit, Eden::SwapUnitMap::None); // (the store does not hold these bytes)
        }
    }
    if (!MapUnit(unit_at, clean ? PROT_READ : (PROT_READ | PROT_WRITE), UnitPhysical(index))) {
        (void)UnitGive(index);
        return false;
    }
    if (clean) state.reading |= bit;
    else state.reading &= ~bit;
    if (record != UnitZero && (record & UnitPacked)) {
        // Its bytes in the slot's piece are dead; the piece goes when all of it is.
        state.dead += unit_bytes[slot * SwapUnits + unit];
        if (state.dead >= table[slot].size) {
            packed_bytes.fetch_sub(table[slot].size, std::memory_order_relaxed);
            StoreRelease(table[slot].data, table[slot].size);
            table[slot].data = nullptr;
            table[slot].size = 0;
            state.dead = 0;
        }
    }
    unit_bytes[slot * SwapUnits + unit] = 0;
    record = UnitHere | index;
    slab_owner[index] = static_cast<std::uint32_t>(slot * SwapUnits + unit + 1);
    state.here |= bit;
    guest_committed.fetch_add(SwapUnit, std::memory_order_relaxed);
    NoteTouched(slot);
    unit_backs.fetch_add(1, std::memory_order_relaxed);
    unit_back_ns.fetch_add(SwapNow() - start, std::memory_order_relaxed);
    // All of it has memory again: one block, and one mapping (a copy, nothing is read).
    // (EDEN_SWAP_UNIT_MAP) No reading mark may survive a whole slot (see the transition above).
    if (state.here == 0xFFFFFFFFu && UnpackSlot(range, slot, to, true)) state.reading = 0;
    return true;
}

// A slot in units -> Own: a block of its own with every unit's bytes in it (the slot is locked).
bool UnpackUnits(SparseRange& range, std::size_t slot, std::uint8_t* to) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    const std::uintptr_t at = SlotAddress(range, slot);
    UnitSlot& state = unit_slots[slot];
    std::int64_t physical = -1;
    if (eden_direct_low(SparseSlot, SparseSlot, 12, &physical) != 0 && !UnpackBlock(&physical) && !ReserveBlock(&physical))
        return false;
    void* const view = MapView(physical, SparseSlot, PROT_READ | PROT_WRITE, SparseSlot);
    if (view == nullptr) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    // No access to any of it while its units are gathered: a write to one that is mapped would be
    // lost. One reservation over the slot; the units keep their memory, read through the slabs' views.
    const std::uint32_t awake = state.here & ~state.idle;
    if (ReserveOver(reinterpret_cast<void*>(at), SparseSlot, SparseSlot) != 1) std::abort();
    state.idle = state.here;
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        auto* const out = static_cast<std::uint8_t*>(view) + unit * SwapUnit;
        const std::uint32_t record = swap_units[slot * SwapUnits + unit];
        if (state.here >> unit & 1) {
            std::memcpy(out, UnitView(record & UnitIndex), SwapUnit);
        } else if (!UnitFill(out, record, unit_bytes[slot * SwapUnits + unit], static_cast<const std::uint8_t*>(table[slot].data))) {
            Note("EDEN_CRAM a unit's data did not come back as it went\n");
            std::abort(); // the guest's data is gone: never carry on
        }
    }
    UnmapView(view, SparseSlot);
    if (!MapSlot(at, PROT_READ | PROT_WRITE, physical)) {
        // The slot stays in units; those that were mapped are mapped again.
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        for (std::size_t unit = 0; unit < SwapUnits; ++unit)
            if (awake >> unit & 1) {
                // (EDEN_SWAP_UNIT_MAP) A unit that was readable only stays so: a write to it must
                // fault, or the map would keep it for the store's.
                const int protection = (state.reading >> unit & 1) ? PROT_READ : (PROT_READ | PROT_WRITE);
                if (!MapUnit(at + unit * SwapUnit, protection, UnitPhysical(swap_units[slot * SwapUnits + unit] & UnitIndex)))
                    std::abort();
                state.idle &= ~(1u << unit);
            }
        return false;
    }
    // (EDEN_SWAP_UNIT_MAP) UnpackSlot has mapped the whole slot read-write: it is an ordinary slot
    // from here, not one swapped unit by unit. No reading mark may survive, or a later write would
    // fault on a unit of a slot that is whole (the map no longer watches it: UnitForget clears it).
    state.reading = 0; // (EDEN_SWAP_UNIT_MAP: UnpackSlot made the slot whole; no mark may survive)
    UnitForget(slot);
    range.physical[slot] = physical;
    NoteTouched(slot);
    guest_committed.fetch_add(SparseSlot, std::memory_order_relaxed);
    unpacks.fetch_add(1, std::memory_order_relaxed);
    unit_whole.fetch_add(1, std::memory_order_relaxed);
    *to = SlotOwn;
    return true;
}
#endif

// ---- The changes of a slot (the slot is locked) ----

// Zero -> Own: a zeroed block of its own, read-write.
bool PromoteZero(SparseRange& range, std::size_t slot) noexcept {
    DropSlotAliases(range, slot);
    const std::uintptr_t at = SlotAddress(range, slot);
#ifdef PS5_NATIVE
    std::int64_t physical = -1;
    if (!ZeroedBlock(&physical) && !ReserveBlock(&physical)) return false;
    if (!MapSlot(at, PROT_READ | PROT_WRITE, physical)) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    range.physical[slot] = physical;
#else
    if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ | PROT_WRITE) != 0) return false;
    range.physical[slot] = 0;
#endif
    guest_committed.fetch_add(SparseSlot, std::memory_order_relaxed);
    return true;
}

// Shared -> Own: the last slot to show a block takes it back read-write; the others copy it.
bool PromoteShared(SparseRange& range, std::size_t slot) noexcept {
    DropSlotAliases(range, slot);
    const std::uintptr_t at = SlotAddress(range, slot);
#ifdef PS5_NATIVE
    const std::int64_t shared = range.physical[slot];
    Spin(shared_lock);
    bool last = false;
    for (std::size_t i = 0; i < SharedBlocks; ++i)
        if (shared_refs[i] > 0 && shared_block[i] == shared) {
            last = shared_refs[i] == 1;
            if (last) shared_refs[i] = 0;
            break;
        }
    shared_lock.clear(std::memory_order_release);
    if (last) return mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ | PROT_WRITE) == 0;
    std::int64_t physical = -1;
    if (eden_direct_low(SparseSlot, SparseSlot, 12, &physical) != 0 && !ReserveBlock(&physical)) return false;
    void* const view = MapView(physical, SparseSlot, PROT_READ | PROT_WRITE, SparseSlot);
    if (view == nullptr) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    std::memcpy(view, reinterpret_cast<const void*>(at), SparseSlot);
    UnmapView(view, SparseSlot);
    if (!MapSlot(at, PROT_READ | PROT_WRITE, physical)) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    range.physical[slot] = physical;
    if (UnshareBlock(shared) == 0 && sceKernelReleaseDirectMemory(shared, SparseSlot) != 0) std::abort();
    guest_committed.fetch_add(SparseSlot, std::memory_order_relaxed);
    counters.copies.fetch_add(1, std::memory_order_relaxed);
    return true;
#else
    (void)range;
    (void)slot;
    (void)at;
    return false; // the host never shares
#endif
}

// Own, Shared or Fine -> Zero: the slot shows the zero block again and its memory goes back.
void ReturnSlot(SparseRange& range, std::size_t slot) noexcept {
    DropSlotAliases(range, slot);
    const std::uintptr_t at = SlotAddress(range, slot);
    const std::uint8_t state = SlotState(range, slot);
    if (state == SlotPacked) {
        // Its block went back when it was packed: it shows the zero block (readable) again.
#ifdef PS5_NATIVE
        if (!MapSlot(at, PROT_READ, zero_block)) std::abort();
#endif
        ForgetPacked(slot);
        range.physical[slot] = -1;
        return;
    }
    // Idle or Clean: a block of its own, as an Own slot's (below), and maybe a copy in the swap store.
    if (state == SlotIdle || state == SlotClean) ForgetPacked(slot);
    if (state == SlotFine) {
        const std::size_t kept = FineKept(range, slot);
#ifdef PS5_NATIVE
        if (!MapSlot(at, PROT_READ, zero_block)) std::abort();
        if (kept != 0 && sceKernelReleaseDirectMemory(range.physical[slot], kept * FinePage) != 0) std::abort();
#else
        if (madvise(reinterpret_cast<void*>(at), SparseSlot, MADV_DONTNEED) != 0) std::abort();
#endif
        guest_committed.fetch_sub(kept * FinePage, std::memory_order_relaxed);
        range.fine[slot] &= 0xf00;
        range.physical[slot] = -1;
        return;
    }
#ifdef PS5_NATIVE
    if (!MapSlot(at, PROT_READ, zero_block)) std::abort();
    if (state == SlotShared) {
        if (UnshareBlock(range.physical[slot]) == 0) {
            if (sceKernelReleaseDirectMemory(range.physical[slot], SparseSlot) != 0) std::abort();
            guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
        }
    } else {
        if (sceKernelReleaseDirectMemory(range.physical[slot], SparseSlot) != 0) std::abort();
        guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
    }
#else
    (void)state;
    if (madvise(reinterpret_cast<void*>(at), SparseSlot, MADV_DONTNEED) != 0 ||
        mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ) != 0)
        std::abort();
    guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
#endif
    range.physical[slot] = -1;
}

// Packed -> Own: a block of its own, read-write, with the slot's data unpacked into it. From the swap
// store -> Clean instead (read-only, the store keeps its copy), unless the block is wanted for writing.
// *to: the slot's state afterwards.
bool UnpackSlot(SparseRange& range, std::size_t slot, std::uint8_t* to, bool for_write = false) noexcept {
#ifdef PS5_NATIVE
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    if (table != nullptr && table[slot].units) return UnpackUnits(range, slot, to);
    if (table == nullptr || (table[slot].data == nullptr && table[slot].swap == 0)) std::abort();
    const bool from_swap = table[slot].swap != 0;
    const std::uintptr_t at = SlotAddress(range, slot);
    std::int64_t physical = -1;
    if (eden_direct_low(SparseSlot, SparseSlot, 12, &physical) != 0 && !UnpackBlock(&physical) &&
        !ReserveBlock(&physical))
        return false;
    // Unpacked in a view of its own and only then mapped at the slot: mapped first, a reader that
    // had not faulted yet would see the block half unpacked.
    void* const view = MapView(physical, SparseSlot, PROT_READ | PROT_WRITE, SparseSlot);
    if (view == nullptr) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    if (from_swap) {
        if (swap_units == nullptr || !SwapReadSlot(view, swap_units + slot * SwapUnits, table[slot].hash)) {
            Note("EDEN_SWAP a slot's data did not come back from the swap store as it was written\n");
            std::abort(); // the guest's data is gone: never carry on
        }
    } else {
        const int out = LZ4_decompress_safe(static_cast<const char*>(table[slot].data), static_cast<char*>(view),
                                            static_cast<int>(table[slot].size), static_cast<int>(SparseSlot));
        if (out != static_cast<int>(SparseSlot)) std::abort(); // the guest's data is gone: never carry on
    }
    if (pack_kept != nullptr && pack_kept[slot] >= 0) {
        if (void* const kept_view = MapView(pack_kept[slot], SparseSlot, PROT_READ, SparseSlot); kept_view != nullptr) {
            pack_keep_compared.fetch_add(1, std::memory_order_relaxed);
            const auto* a = static_cast<const std::uint64_t*>(view);
            const auto* b = static_cast<const std::uint64_t*>(kept_view);
            for (std::size_t i = 0; i < SparseSlot / 8; ++i)
                if (a[i] != b[i]) {
                    if (pack_keep_differed.fetch_add(1, std::memory_order_relaxed) < 8) {
                        char line[200];
                        const int n = std::snprintf(line, sizeof(line),
                            "EDEN_CRAM_PACK_KEEP slot %zu changed while packed: word %zu unpacked %#llx kept %#llx\n",
                            slot, i, (unsigned long long)a[i], (unsigned long long)b[i]);
                        if (n > 0) Note(line);
                    }
                    break;
                }
            UnmapView(kept_view, SparseSlot);
        }
        (void)sceKernelReleaseDirectMemory(pack_kept[slot], SparseSlot);
        pack_kept[slot] = -1;
    }
    UnmapView(view, SparseSlot);
    const bool clean = from_swap && !for_write;
    if (!MapSlot(at, clean ? PROT_READ : PROT_READ | PROT_WRITE, physical)) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    range.physical[slot] = physical;
    // (EDEN_SWAP_UNIT_MAP) A slot mapped read-write is whole: no per-unit reading mark may
    // survive it. The map watches no whole slot, so a mark kept here would fault a later write on
    // a mapping that is not the unit map's any more.
    if (!clean && unit_slots != nullptr) unit_slots[slot].reading = 0;
    if (!clean) ForgetPacked(slot); // a Clean slot's entry stays: the store keeps the copy
    NoteTouched(slot);
    guest_committed.fetch_add(SparseSlot, std::memory_order_relaxed);
    unpacks.fetch_add(1, std::memory_order_relaxed);
    *to = clean ? SlotClean : SlotOwn;
    return true;
#else
    (void)range;
    (void)slot;
    (void)to;
    (void)for_write;
    return false; // the host never packs
#endif
}

bool AllZero(std::uintptr_t at) noexcept {
    const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
    for (std::size_t i = 0; i < SparseSlot / 8; i += 8) {
        if (word[i] | word[i + 1] | word[i + 2] | word[i + 3] | word[i + 4] | word[i + 5] | word[i + 6] | word[i + 7])
            return false;
    }
    return true;
}

bool PageZero(std::uintptr_t at) noexcept {
    const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
    for (std::size_t i = 0; i < FinePage / 8; i += 8)
        if (word[i] | word[i + 1] | word[i + 2] | word[i + 3] | word[i + 4] | word[i + 5] | word[i + 6] | word[i + 7])
            return false;
    return true;
}

// Fine -> Own: a written Fine slot becomes one block of 2 MiB again (a copy of what it shows), and
// stays whole for the rest of the session.
bool PromoteFine(SparseRange& range, std::size_t slot) noexcept {
    DropSlotAliases(range, slot);
    const std::uintptr_t at = SlotAddress(range, slot);
    const std::size_t kept = FineKept(range, slot);
#ifdef PS5_NATIVE
    std::int64_t physical = -1;
    if (eden_direct_low(SparseSlot, SparseSlot, 12, &physical) != 0 && !ReserveBlock(&physical)) return false;
    void* const view = MapView(physical, SparseSlot, PROT_READ | PROT_WRITE, SparseSlot);
    if (view == nullptr) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    std::memcpy(view, reinterpret_cast<const void*>(at), SparseSlot);
    UnmapView(view, SparseSlot);
    if (!MapSlot(at, PROT_READ | PROT_WRITE, physical)) {
        (void)sceKernelReleaseDirectMemory(physical, SparseSlot);
        return false;
    }
    if (kept != 0 && sceKernelReleaseDirectMemory(range.physical[slot], kept * FinePage) != 0) std::abort();
    range.physical[slot] = physical;
#else
    if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ | PROT_WRITE) != 0) return false;
#endif
    guest_committed.fetch_add(SparseSlot - kept * FinePage, std::memory_order_relaxed);
    const unsigned times = std::min<unsigned>(((range.fine[slot] >> 8) & 0xf) + 1, FineBackoffMax);
    range.fine[slot] = static_cast<std::uint16_t>(times << 8);
    range.fine_after[slot] = static_cast<std::uint32_t>(counters.passes.load(std::memory_order_relaxed)) + (1u << times);
    counters.unfined.fetch_add(1, std::memory_order_relaxed);
    return true;
}

#ifdef PS5_NATIVE
bool MapRun(std::uintptr_t at, std::size_t bytes, std::int64_t physical) noexcept {
    void* address = reinterpret_cast<void*>(at);
    return sceKernelMapDirectMemory(&address, bytes, PROT_READ, MAP_FIXED, physical, FinePage) == 0 &&
           address == reinterpret_cast<void*>(at);
}
#endif

// Own -> Fine (the slot is locked and fenced, and has `zero` marked in a mask of its pages): its other
// pages go into a compact block, and the slot is mapped again page run by page run, read-only.
// The 2 MiB mapping is taken away whole first (a large mapping is never split); a thread that
// touches the slot meanwhile faults, waits for the lock and repeats its access.
bool MakeFine(SparseRange& range, std::size_t slot, const bool (&zero)[FinePages], std::size_t kept) noexcept {
    const std::uintptr_t at = SlotAddress(range, slot);
#ifdef PS5_NATIVE
    std::int64_t compact = -1;
    if (eden_direct_low(kept * FinePage, FinePage, 12, &compact) != 0) return false;
    void* const view = MapView(compact, kept * FinePage, PROT_READ | PROT_WRITE, FinePage);
    if (view == nullptr) {
        (void)sceKernelReleaseDirectMemory(compact, kept * FinePage);
        return false;
    }
    std::size_t next = 0;
    for (std::size_t page = 0; page < FinePages; ++page)
        if (!zero[page]) {
            std::memcpy(static_cast<std::uint8_t*>(view) + next * FinePage,
                        reinterpret_cast<const void*>(at + page * FinePage), FinePage);
            ++next;
        }
    UnmapView(view, kept * FinePage);
    const std::int64_t whole = range.physical[slot];
    if (munmap(reinterpret_cast<void*>(at), SparseSlot) != 0) std::abort();
    bool ok = true;
    next = 0;
    for (std::size_t page = 0; page < FinePages && ok;) {
        std::size_t end = page + 1;
        while (end < FinePages && zero[end] == zero[page]) ++end;
        const std::size_t bytes = (end - page) * FinePage;
        ok = MapRun(at + page * FinePage, bytes, zero[page] ? zero_block : compact + std::int64_t(next * FinePage));
        if (!zero[page]) next += end - page;
        page = end;
    }
    if (!ok) {
        // The slot shows its block again, as it was (fenced: read-only until the caller unfences).
        if (!MapSlot(at, PROT_READ, whole)) std::abort();
        (void)sceKernelReleaseDirectMemory(compact, kept * FinePage);
        return false;
    }
    if (sceKernelReleaseDirectMemory(whole, SparseSlot) != 0) std::abort();
    range.physical[slot] = compact;
#else
    for (std::size_t page = 0; page < FinePages; ++page)
        if (zero[page] && madvise(reinterpret_cast<void*>(at + page * FinePage), FinePage, MADV_DONTNEED) != 0)
            std::abort();
#endif
    guest_committed.fetch_sub(SparseSlot - kept * FinePage, std::memory_order_relaxed);
    range.fine[slot] = static_cast<std::uint16_t>((range.fine[slot] & 0xf00) | kept);
    counters.fined.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// CommitSparsePage for a range with slot states.
bool ServiceCommit(SparseRange& range, std::size_t slot) noexcept {
    LockSlot(range, slot);
    const std::uint8_t state = SlotState(range, slot);
    // The block is wanted for writing: an Idle or Clean slot is Own again, without its copy in the swap store.
    std::uint8_t to = SlotOwn;
    const bool ok = state == SlotZero ? PromoteZero(range, slot)
                  : state == SlotFine ? PromoteFine(range, slot)
                  : state == SlotPacked ? UnpackSlot(range, slot, &to, true)
                  : state == SlotIdle || state == SlotClean ? MakeDirty(range, slot) : true;
    UnlockSlot(range, slot,
               ok && (state == SlotZero || state == SlotFine || state == SlotPacked || state == SlotIdle || state == SlotClean)
                   ? SlotOwn : state);
    return ok;
}

// ---- The fault ----
SparseRange* WriteRangeOf(std::uintptr_t address) noexcept {
    for (SparseRange* range : {service_range.load(std::memory_order_acquire), probe_range.load(std::memory_order_acquire)}) {
        if (range == nullptr || range->state == nullptr) continue;
        const auto begin = range->begin.load(std::memory_order_acquire);
        if (begin != 0 && address >= begin && address < range->end) return range;
    }
    return nullptr;
}
std::atomic<std::uintptr_t> probe_expected{0}; // the self-test's write, whatever si_addr says
std::atomic<bool> probe_mismatch{false};
// The last write the service refused, for the crash report: the address, then why (1: it faulted
// again and again with nothing to change, 2: no block was left for its slot) and the slot's state.
std::atomic<std::uintptr_t> refused_address{0};
std::atomic<unsigned> refused_detail{0}; // why | state << 8
void Refused(std::uintptr_t address, unsigned why, std::uint8_t state) noexcept {
    refused_detail.store(why | unsigned{state} << 8, std::memory_order_relaxed);
    refused_address.store(address, std::memory_order_release);
}
} // namespace

// The last write the service refused (headless/crash_report.cpp): its address, 0 for none.
extern "C" std::uintptr_t eden_guest_write_refused(unsigned* why, unsigned* state) noexcept {
    const std::uintptr_t address = refused_address.load(std::memory_order_acquire);
    const unsigned detail = refused_detail.load(std::memory_order_relaxed);
    *why = detail & 0xff;
    *state = detail >> 8;
    return address;
}

#ifdef PS5_NATIVE
extern "C" const char __eden_text_start[] __attribute__((weak));
extern "C" const char __eden_text_end[] __attribute__((weak));
#endif

namespace {
// Who writes the slots that get promoted. A fault handler (ServiceSignal) reads the interrupted
// instruction's address and the first return address of the app's code above the stack pointer:
// a write by the emulated CPU has the JIT's entry point there, a write by the emulator itself the
// function that called the copy. The promotions are counted by that place (ServiceReport).
constexpr std::size_t WriterPcs = 4;
struct WriterSite {
    std::atomic<std::uintptr_t> key{0};
    std::uintptr_t pcs[WriterPcs]{};
    std::atomic<std::uint64_t> count{0};
};
constexpr std::size_t WriterSites = 512;
WriterSite writer_sites[WriterSites];
std::atomic<std::uint64_t> promotions_in_app_code{0}, promotions_elsewhere{0};
thread_local std::uintptr_t fault_pcs[WriterPcs] = {};
thread_local bool fault_in_app_code = false;

void NoteWriter() noexcept {
    (fault_in_app_code ? promotions_in_app_code : promotions_elsewhere).fetch_add(1, std::memory_order_relaxed);
    std::uintptr_t key = 0xCBF29CE484222325ull;
    for (const std::uintptr_t pc : fault_pcs) key = (key ^ pc) * 0x100000001B3ull;
    key |= 1;
    std::size_t at = static_cast<std::size_t>((key >> 12) % WriterSites);
    for (std::size_t probe = 0; probe < 16; ++probe, at = (at + 1) % WriterSites) {
        std::uintptr_t expected = 0;
        if (writer_sites[at].key.compare_exchange_strong(expected, key, std::memory_order_acq_rel)) {
            for (std::size_t i = 0; i < WriterPcs; ++i) writer_sites[at].pcs[i] = fault_pcs[i];
            writer_sites[at].count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (expected == key) {
            writer_sites[at].count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}
} // namespace

namespace {
// Writers waiting for a block (WaitForBlock), and how many waits ended with one.
std::atomic<unsigned> memory_waiters{0};
std::atomic<std::uint64_t> memory_waits_won{0}, memory_waits_lost{0};

// No block was left for a written slot. Most of what the pool gives out is held by the graphics
// caches, which free what is not drawn once they see memory short (headless/performance.cpp reads
// eden_guest_memory_wanted, and while a writer waits the caches see no free memory at all). The
// game's own memory comes first: a large open-world game wrote 1.8 GB of new memory within 10 s
// after 23 minutes of play, faster than the caches free at the end of each frame, and the write
// that found no block ended the session. So the writer waits here, in its fault handler, and tries
// again every 20 ms for up to 2 s while the caches give memory back. Only then is it refused.
std::size_t RecoverMemory(std::size_t bytes, bool wait, bool driver, int keeper, std::uint64_t deadline_ns) noexcept;
template <typename Promote>
bool WaitForBlock(Promote&& promote) noexcept {
    memory_waiters.fetch_add(1, std::memory_order_acq_rel);
    bool ok = false;
    for (unsigned tries = 0; tries < 100 && !ok; ++tries) {
        // Slots nothing touches give their blocks up first (packed, or to the swap store): without
        // waiting for a pass that is packing, and without the driver (this is a fault handler).
        if (RecoverMemory(2 * SparseSlot, false, false, 0, 0) == 0) {
            const timespec pause{0, 20'000'000};
            nanosleep(&pause, nullptr);
        }
        ok = promote();
    }
    memory_waiters.fetch_sub(1, std::memory_order_acq_rel);
    (ok ? memory_waits_won : memory_waits_lost).fetch_add(1, std::memory_order_relaxed);
    Note(ok ? "EDEN_CRAM a written slot waited for the graphics caches to give memory back, and got a block\n"
            : "EDEN_CRAM a written slot waited 2 s for memory and found no block\n");
    return ok;
}
} // namespace

// How many writes of the guest's memory are waiting for a block now (headless/performance.cpp):
// while any is, the graphics caches are told no memory is free.
// A page of the guest's memory the GPU's caches now hold (+1) or no longer hold (-1), from the core's
// device memory manager. Counted per slot; packing skips slots with any (PackSlot).
extern "C" void eden_guest_gpu_cached(const void* host, int delta) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr) return;
    const std::uintptr_t begin = range->begin.load(std::memory_order_relaxed);
    const auto at = reinterpret_cast<std::uintptr_t>(host);
    if (at < begin || at >= range->end) return;
    auto* table = gpu_cached_table.load(std::memory_order_acquire);
    if (table == nullptr) {
        const std::size_t slots = (range->end - begin) / SparseSlot;
        auto* made = new (std::nothrow) std::atomic<std::int32_t>[slots]();
        if (made == nullptr) return;
        gpu_cached_slots = slots;
        if (gpu_cached_table.compare_exchange_strong(table, made, std::memory_order_acq_rel)) table = made;
        else delete[] made;
    }
    const std::size_t slot = (at - begin) / SparseSlot;
    if (slot < gpu_cached_slots) table[slot].fetch_add(delta, std::memory_order_acq_rel);
    // (EglantinePS5) A page mapped for the GPU while its slot is Idle, packed or in units would reach
    // the GPU with no access: a probe or pack under way finishes first (any later one sees the count,
    // GpuKeepsSlot), then the page is read once here, on the mapping thread, so the fault handler
    // brings it back before the GPU can read it.
    if (delta > 0) {
        if (range->state != nullptr && slot < (range->end - begin) / SparseSlot) {
            LockSlot(*range, slot);
            // (EDEN_SWAP_MEMO: no memo of a slot the GPU's caches hold pages of, UnitMemoFor.)
            UnitMemoForget(slot);
            UnlockSlot(*range, slot, SlotState(*range, slot));
        }
        (void)*static_cast<const volatile std::uint8_t*>(host);
    }
}

// (EglantinePS5, e34aca7) True when `host` lies in the guest's memory. A system call handed such a
// pointer gets EFAULT where a slot is Idle, packed or a unit is away (the kernel does not run the
// fault handler), so file I/O copies through a buffer of its own there (common/fs/file.h).
extern "C" int eden_guest_memory_contains(const void* host) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr) return 0;
    const auto at = reinterpret_cast<std::uintptr_t>(host);
    return at >= range->begin.load(std::memory_order_relaxed) && at < range->end;
}

extern "C" unsigned eden_guest_memory_wanted(void) noexcept {
    return memory_waiters.load(std::memory_order_acquire);
}

// Last resort for a host heap piece, after the direct pool refused even 2 MiB.
// Transfer ownership under the reserve lock: never release then race the keeper
// to reacquire the same memory. The host's committed-block table owns/frees it.
// Leave at least half the configured reserve for guest write faults, and give
// waiting guest writers priority. This does not change the guest's own fallback.
bool TakeHostReserveBlock(std::int64_t* physical) noexcept {
#ifdef PS5_NATIVE
    const char* enabled = std::getenv("EDEN_HOST_RESERVE_TRANSFER");
    if (!physical || !enabled || std::strcmp(enabled, "1") != 0) return false;
    Spin(reserve_lock);
    const auto count = reserve_count.load(std::memory_order_relaxed);
    const bool allowed = service_range.load(std::memory_order_acquire) != nullptr &&
        memory_waiters.load(std::memory_order_acquire) == 0 && count > ReserveTarget() / 2;
    if (allowed) {
        *physical = reserve[count - 1];
        reserve_count.store(count - 1, std::memory_order_relaxed);
    }
    reserve_lock.clear(std::memory_order_release);
    if (allowed) counters.host_reserve_used.fetch_add(1, std::memory_order_relaxed);
    return allowed;
#else
    (void)physical;
    return false;
#endif
}

// The guest's headroom (the reserve): what it holds and what it is to hold, in bytes; both 0 while
// the service does not run or keeps no reserve (the host). headless/performance.cpp counts what is
// not held yet as taken, as all of it was before.
extern "C" void eden_guest_memory_reserve(std::size_t* held, std::size_t* target) noexcept {
#ifdef PS5_NATIVE
    const bool running = service_range.load(std::memory_order_acquire) != nullptr;
    *held = running ? reserve_count.load(std::memory_order_relaxed) * SparseSlot : 0;
    *target = running ? ReserveTarget() * SparseSlot : 0;
#else
    *held = 0;
    *target = 0;
#endif
}

// How the waits ended so far, and the writes refused for want of a block (headless/performance.cpp
// ReportMemory prints them beside what holds the pool).
extern "C" void eden_guest_memory_waits(unsigned long long* won, unsigned long long* lost,
                                        unsigned long long* refused) noexcept {
    *won = memory_waits_won.load(std::memory_order_relaxed);
    *lost = memory_waits_lost.load(std::memory_order_relaxed);
    *refused = counters.failures.load(std::memory_order_relaxed);
}

// A fault at `address`: true when it was an access to a slot of the guest's memory that can now
// succeed (the faulting instruction repeats), false for anything else. `write`: 1 a write, 0 a
// read, -1 not known (taken as a write).
bool HandleGuestWriteFault(void* fault, int write) noexcept {
    auto address = reinterpret_cast<std::uintptr_t>(fault);
    if (const auto expected = probe_expected.load(std::memory_order_acquire); expected != 0 && address != expected) {
        probe_mismatch.store(true, std::memory_order_relaxed);
        address = expected;
    }
    SparseRange* const range = WriteRangeOf(address);
    if (range == nullptr) return false;
    const std::size_t slot = (address - range->begin.load(std::memory_order_relaxed)) / SparseSlot;
    // The same address faulting again and again with nothing to change is not a slot to promote
    // but a real fault. A promotion starts the count again (below).
    static thread_local std::uintptr_t last = 0;
    static thread_local unsigned repeats = 0;
    repeats = address == last ? repeats + 1 : 1;
    last = address;
    if (repeats > 16) {
        repeats = 0;
        Refused(address, 1, SlotState(*range, slot));
        Note("EDEN_CRAM refused a write: 17 faults in a row at one address, its slot unchanged\n");
        return false;
    }
    counters.faults.fetch_add(1, std::memory_order_relaxed);
    const bool waited = LockSlot(*range, slot, true);
    const std::uint8_t state = SlotState(*range, slot);
    bool in_units = false;
#ifdef PS5_NATIVE
    if (const PackedSlot* const packed = packed_slots.load(std::memory_order_acquire); state == SlotPacked && packed != nullptr)
        in_units = packed[slot].units;
#endif
    if (waited && !in_units) {
        // Someone changed the slot meanwhile (or is mapping it again): the access may now succeed,
        // and a read must never make a Fine slot whole. It faults again if it was a write.
        // (Not so for a slot in units: who held it brought back a unit, maybe another one. This
        // unit is looked at now, under the lock; returning to fault again could lose the lock to
        // other units' threads 16 times running and be refused.)
        UnlockSlot(*range, slot, state);
        return true;
    }
    std::uint8_t to = SlotOwn;
    bool kept_clean = false;
    const auto promote = [&]() noexcept {
        bool done = true;
        if (state == SlotFine) {
            done = PromoteFine(*range, slot);
        } else if (state == SlotZero) {
            done = PromoteZero(*range, slot);
            if (done) {
                counters.promotions.fetch_add(1, std::memory_order_relaxed);
                NoteWriter();
            }
        } else if (state == SlotShared) {
            done = PromoteShared(*range, slot);
        } else if (state == SlotPacked) {
#ifdef PS5_NATIVE
            // In units: the unit touched comes back, the slot stays Packed (a read that faults
            // again at once is taken for a write, as for a Clean slot below).
            if (in_units)
                done = UnitBack(*range, slot, address, write != 0 || repeats > 1, &to, &kept_clean);
            else
#endif
            done = UnpackSlot(*range, slot, &to);
            if (done) CountUnpacker(slot);
        } else if (state == SlotIdle) {
            to = WakeIdle(*range, slot); // any access: Own again, or Clean (a write there faults once more)
        } else if (state == SlotClean) {
            // Only a write faults on a Clean slot. A read that got here faulted while the slot was
            // Idle, and another thread woke it first: it can be read as it is, and keeps its copy
            // in the swap store (dropped for a read, the slot would also count as written again).
            // Should the fault's write bit ever be wrong, the access faults here again at once,
            // and is then taken for the write it is.
            if (write == 0 && repeats > 1) clean_refaults.fetch_add(1, std::memory_order_relaxed);
            if (write != 0 || repeats > 1) done = MakeDirty(*range, slot);
            else to = SlotClean, kept_clean = true, clean_late_reads.fetch_add(1, std::memory_order_relaxed);
        }
        return done;
    };
    bool ok = promote();
    if (!ok) ok = WaitForBlock(promote);
    UnlockSlot(*range, slot, ok ? to : state);
    if (!ok) {
        counters.failures.fetch_add(1, std::memory_order_relaxed);
        Refused(address, 2, state);
        Note("EDEN_CRAM out of memory: a written slot of the guest's memory found no block\n");
    } else if (state != SlotOwn && !kept_clean) {
        // The slot was made writable. A game that writes one place each time its slot was given
        // back (cleared, freed or scanned) faults there again and again over a session, each time
        // with something to do: counted as repeats, the 17th such write ended the game after
        // 15 to 60 minutes (Swordpdf/ProsperoEden#246).
        repeats = 0;
    }
    return ok;
}

namespace {
struct sigaction service_previous_segv{}, service_previous_bus{};

void ServiceSignal(int signal, siginfo_t* info, void* context) {
#ifdef PS5_NATIVE
    fault_in_app_code = false;
    for (std::uintptr_t& pc : fault_pcs) pc = 0;
    if (context != nullptr) {
        const auto low = reinterpret_cast<std::uintptr_t>(__eden_text_start) + 8;
        const auto high = reinterpret_cast<std::uintptr_t>(__eden_text_end);
        const std::uintptr_t rip = Eden::Fastmem::ContextRip(context);
        fault_in_app_code = rip >= low && rip < high;
        const auto* stack = reinterpret_cast<const std::uintptr_t*>(Eden::Fastmem::ContextRsp(context));
        std::size_t found = 0;
        // Never past the page (16 KiB) that holds the stack pointer: a thread's stack can end a few
        // hundred bytes above it, and what lies after it is not mapped.
        const auto page_end = ((reinterpret_cast<std::uintptr_t>(stack) | 0x3FFFu) + 1);
        const auto room = static_cast<unsigned>((page_end - reinterpret_cast<std::uintptr_t>(stack)) / sizeof(std::uintptr_t));
        for (unsigned i = 0; i < 160 && i < room && found < WriterPcs; ++i) {
            if (stack[i] >= low && stack[i] < high && (found == 0 || fault_pcs[found - 1] != stack[i])) {
                fault_pcs[found++] = stack[i];
            }
        }
    }
#endif
    if (HandleGuestWriteFault(info ? info->si_addr : nullptr, context ? Eden::Fastmem::ContextFaultWrite(context) : -1)) return;
    const struct sigaction& previous = signal == SIGSEGV ? service_previous_segv : service_previous_bus;
    if (previous.sa_flags & SA_SIGINFO) {
        previous.sa_sigaction(signal, info, context);
    } else if (previous.sa_handler == SIG_DFL) {
        std::signal(signal, SIG_DFL); // the faulting instruction repeats and ends the process
    } else if (previous.sa_handler != SIG_IGN) {
        previous.sa_handler(signal);
    }
}

bool InstallServiceSignal() noexcept {
    static std::once_flag once;
    static bool installed = false;
    std::call_once(once, [] {
        struct sigaction action{};
        action.sa_sigaction = ServiceSignal;
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&action.sa_mask);
        installed = sigaction(SIGSEGV, &action, &service_previous_segv) == 0 &&
                    sigaction(SIGBUS, &action, &service_previous_bus) == 0;
    });
    return installed;
}

// Test harness only; the service never calls this. Catch2 replaces SIGSEGV and SIGBUS around each test
// case, so a case after it gets ServiceSignal back. service_previous_* keep what the first install captured.
void ReinstallServiceSignal() noexcept {
    if (!InstallServiceSignal()) return;
    struct sigaction segv{}, bus{};
    if (sigaction(SIGSEGV, nullptr, &segv) == 0 && sigaction(SIGBUS, nullptr, &bus) == 0 &&
        (segv.sa_flags & SA_SIGINFO) != 0 && segv.sa_sigaction == ServiceSignal &&
        (bus.sa_flags & SA_SIGINFO) != 0 && bus.sa_sigaction == ServiceSignal)
        return;
    struct sigaction action{};
    action.sa_sigaction = ServiceSignal;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
}

// Gives a range slot states (a guest range, or the self-test's).
bool AddStates(SparseRange& range) noexcept {
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    auto* state = new (std::nothrow) std::atomic<std::uint8_t>[slots];
    auto* fine = state ? new (std::nothrow) std::uint16_t[slots]() : nullptr;
    auto* fine_after = fine ? new (std::nothrow) std::uint32_t[slots]() : nullptr;
    auto* aliases = fine_after && range.guest ? new (std::nothrow) std::uintptr_t[slots * AliasesPerSlot]() : nullptr;
    if (fine_after == nullptr || (range.guest && aliases == nullptr)) {
        delete[] state;
        delete[] fine;
        delete[] fine_after;
        return false;
    }
    range.fine = fine;
    range.fine_after = fine_after;
    range.aliases = aliases;
    for (std::size_t slot = 0; slot < slots; ++slot)
        state[slot].store(range.owned[slot].load(std::memory_order_relaxed) ? SlotOwn : SlotZero, std::memory_order_relaxed);
    range.state = state;
    return true;
}

// ---- The scanner ----
std::thread scanner;
std::mutex scanner_mutex;
std::condition_variable scanner_wake;
bool scanner_stop = false;
#ifdef PS5_NATIVE
// The reserve kept full: every 100 ms, so a burst of writes that used it finds it whole again as
// soon as the caches have given memory back (the scanner only passes every 20 s).
std::thread keeper;

void KeepFree() noexcept; // below: slots nothing touches give their blocks up while the pool is nearly empty
void ReserveKeeper() {
    std::unique_lock lock{scanner_mutex};
    for (unsigned tick = 1; !scanner_stop; ++tick) {
        scanner_wake.wait_for(lock, std::chrono::milliseconds(100), [] { return scanner_stop; });
        if (scanner_stop) break;
        lock.unlock();
        FillReserve();
        if (tick % 2 == 0) KeepFree();
        lock.lock();
    }
}
#endif

std::uint64_t Mix(std::uint64_t hash, std::uint64_t word) noexcept {
    hash ^= word + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
    return hash * 0xff51afd7ed558ccdull;
}
std::uint64_t SampleHash(std::uintptr_t at) noexcept {
    const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
    std::uint64_t hash = 0;
    for (std::size_t i = 0; i < SparseSlot / 8; i += SparseSlot / 8 / 64) hash = Mix(hash, word[i] ^ word[i + 1]);
    return hash;
}
std::uint64_t FullHash(std::uintptr_t at, std::size_t bytes) noexcept {
    const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
    std::uint64_t hash = 0;
    for (std::size_t i = 0; i < bytes / 8; ++i) hash = Mix(hash, word[i]);
    return hash;
}

void Fence(std::uintptr_t at) noexcept {
    // A window alias would write past the fence.
    if (SparseRange* range = guest_range.load(std::memory_order_acquire); range && range->aliases &&
        at >= range->begin.load(std::memory_order_relaxed) && at < range->end)
        DropSlotAliases(*range, (at - range->begin.load(std::memory_order_relaxed)) / SparseSlot);
    if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ) != 0) std::abort();
}
void Unfence(std::uintptr_t at) noexcept {
    if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ | PROT_WRITE) != 0) std::abort();
}

// An Own slot that holds only zeroes goes back. Fenced while it is looked at again.
bool ScanZero(SparseRange& range, std::size_t slot) noexcept {
    LockSlot(range, slot);
    if (SlotState(range, slot) != SlotOwn) {
        UnlockSlot(range, slot, SlotState(range, slot));
        return false;
    }
    const std::uintptr_t at = SlotAddress(range, slot);
    Fence(at);
    const bool zero = AllZero(at);
    if (zero) ReturnSlot(range, slot);
    else Unfence(at);
    UnlockSlot(range, slot, zero ? SlotZero : SlotOwn);
    return zero;
}

// An Own slot with many pages of zeroes becomes Fine. A racy count first, then the count again fenced.
bool ScanFine(SparseRange& range, std::size_t slot) noexcept {
    const std::uintptr_t at = SlotAddress(range, slot);
    if (counters.passes.load(std::memory_order_relaxed) < range.fine_after[slot]) return false;
    std::size_t zeros = 0;
    for (std::size_t page = 0; page < FinePages; ++page) zeros += PageZero(at + page * FinePage);
    if (zeros < FineMinZeroPages) return false;
    LockSlot(range, slot);
    if (SlotState(range, slot) != SlotOwn) {
        UnlockSlot(range, slot, SlotState(range, slot));
        return false;
    }
    Fence(at);
    bool zero[FinePages];
    zeros = 0;
    for (std::size_t page = 0; page < FinePages; ++page) zeros += zero[page] = PageZero(at + page * FinePage);
    bool fined = false;
    if (zeros == FinePages) {
        ReturnSlot(range, slot);
        UnlockSlot(range, slot, SlotZero);
        counters.returns_scan.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    if (zeros >= FineMinZeroPages) {
        fined = MakeFine(range, slot, zero, FinePages - zeros);
        if (!fined) counters.fine_failures.fetch_add(1, std::memory_order_relaxed);
    }
    if (!fined) Unfence(at);
    UnlockSlot(range, slot, fined ? SlotFine : SlotOwn);
    return fined;
}

// Two slots of the same bytes show one block (the console; the host only counts them).
bool ScanShare(SparseRange& range, std::size_t keep, std::size_t other) noexcept {
    const std::size_t first = std::min(keep, other), second = std::max(keep, other);
    LockSlot(range, first);
    LockSlot(range, second);
    const std::uint8_t keep_state = SlotState(range, keep), other_state = SlotState(range, other);
    bool shared = false;
    if ((keep_state == SlotOwn || keep_state == SlotShared) && other_state == SlotOwn) {
        const std::uintptr_t keep_at = SlotAddress(range, keep), other_at = SlotAddress(range, other);
        if (keep_state == SlotOwn) Fence(keep_at);
        Fence(other_at);
        const bool same = std::memcmp(reinterpret_cast<const void*>(keep_at), reinterpret_cast<const void*>(other_at),
                                      SparseSlot) == 0;
#ifdef PS5_NATIVE
        // A block becoming shared counts both slots (the first ShareBlock makes it 1, the second 2); one
        // already shared counts one more. A table that is full shares nothing.
        bool counted = false;
        if (same && ShareBlock(range.physical[keep])) {
            counted = keep_state == SlotShared || ShareBlock(range.physical[keep]);
            if (!counted) (void)UnshareBlock(range.physical[keep]);
        }
        if (counted) {
            if (!MapSlot(other_at, PROT_READ, range.physical[keep])) std::abort();
            if (sceKernelReleaseDirectMemory(range.physical[other], SparseSlot) != 0) std::abort();
            range.physical[other] = range.physical[keep];
            guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
            shared = true;
        }
#else
        (void)same;
#endif
        if (!shared) {
            if (keep_state == SlotOwn) Unfence(keep_at);
            Unfence(other_at);
        }
        if (same) counters.dedup.fetch_add(1, std::memory_order_relaxed);
    }
    UnlockSlot(range, second, second == keep ? (shared ? SlotShared : keep_state) : (shared ? SlotShared : other_state));
    UnlockSlot(range, first, first == keep ? (shared ? SlotShared : keep_state) : (shared ? SlotShared : other_state));
    return shared;
}

// ---- Packing (see "Packed slots" above) ----
// EDEN_CRAM_PACK=0 turns it off. While the pool's largest free block is under PackBelowLargest,
// each scan pass packs up to PackPerPass slots unwritten for ColdSeconds or more, the
// coldest first. A slot packed before waits twice as many passes each time (it came back), and
// one that does not compress to PackMaxRatio is left as it is.
// On unless EDEN_CRAM_PACK=0 (2026-11-09). It only starts once the pool's largest free block is
// below EDEN_CRAM_PACK_BELOW_MIB, so a game that fits never packs. Without PS5 Pro memory (12,224
// MiB) Mario Kart World ran out at every race load without it; with it (GPU-reachable slots
// included, below) it ran a whole race and into the next (docs/MKW-MEMORY-LEAK.md). It was off from
// 2026-11-08: sessions that packed showed impossible draws and GPU hangs, but those draws turned out
// to come without packing too (the race-load event), and the hangs with GPU threads waiting for
// memory went with the unpack reserve (EDEN_CRAM_UNPACK_KEEP_MIB).
bool PackEnabled() noexcept {
    static const bool lz4 = &LZ4_compress_default != nullptr && &LZ4_decompress_safe != nullptr &&
                            &LZ4_compressBound != nullptr;
    // (EglantinePS5) Read each time, like ReserveTarget: a game's own default is set when it launches
    // (headless/main.cpp), after the service has started for the first guest range.
    const char* value = std::getenv("EDEN_CRAM_PACK");
    return lz4 && (value == nullptr || value[0] != '0');
}
// EDEN_CRAM_RECOVER_PIECES=1: a recovery takes the whole ask, even when the pool already holds
// part of it in 2 MiB pieces, and pages the guest's memory to the swap store when packing falls
// short (issue #18; Eden::GuestMemory::RecoverTarget). The driver's allocator takes those pieces
// (tools/patch-radv-pieces.py prints its pieces line after a successful allocation), so the
// pieces the recovery returns add up to the allocation and no one run must cover it. Read once: a
// session's switch, not a game's. Off: the recovery takes only what the pool lacks, as before.
bool RecoverPieces() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_CRAM_RECOVER_PIECES");
        return value != nullptr && value[0] == '1';
    }();
    return on;
}
constexpr std::size_t PackPerPass = 256;                       // 512 MiB of slots
// EDEN_CRAM_PACK_BELOW_MIB / EDEN_CRAM_PACK_COLD_S: when packing starts (largest free block) and how long
// a slot must stay unwritten (tuning; defaults 3072 MiB and 30 s: MKW without Pro memory needs packing
// to start well before the race load, which takes ~1.5 GB at once).
std::size_t EnvOr(const char* name, std::size_t fallback) noexcept {
    const char* value = std::getenv(name);
    return value != nullptr && *value ? static_cast<std::size_t>(std::strtoull(value, nullptr, 10)) : fallback;
}
// (EglantinePS5) EDEN_SWAP_LAST_RESORT_OWN_S (0: off): the own-slot last resort of a waiting
// request for memory (driver && wait). Read once.
std::size_t RequestOwnColdSeconds() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_SWAP_LAST_RESORT_OWN_S", 0);
    return seconds;
}
// (EglantinePS5) EDEN_SWAP_FAULT_LAST_RESORT_OWN_S (0: off, issue #197): the own-slot last resort
// for a written slot's fault handler. WaitForBlock calls RecoverMemory(2 * SparseSlot, false,
// false, 0, 0), which is not a waiting request, so EDEN_SWAP_LAST_RESORT_OWN_S never ran there:
// with the pool nearly full and no Idle slot old enough, the wait failed and the refused write
// reached the SIGSEGV handler. With this switch set, that call takes Own slots unwritten for that
// many seconds (and Clean slots) as the request does, with the same bounds and risk (unwritten is
// not unread). Read once.
std::size_t FaultOwnColdSeconds() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_SWAP_FAULT_LAST_RESORT_OWN_S", 0);
    return seconds;
}
std::size_t PackBelowLargest() noexcept {
    return EnvOr("EDEN_CRAM_PACK_BELOW_MIB", 3072) << 20; // (EglantinePS5: read each time, as ReserveTarget)
}
constexpr double PackMaxRatio = 0.6;
std::vector<std::uint8_t> pack_times; // per slot, the scanner's: how often it was packed
std::atomic<bool> pack_refused{false};
std::mutex pack_mutex; // the scanner's cold pass and packing, and eden_memory_recover
thread_local bool holding_pack = false; // this thread holds pack_mutex (a heap growth inside must not wait for it)
std::vector<std::size_t> recover_order; // eden_memory_recover's list, room made once (no allocation there)
std::vector<std::size_t> pack_ready;    // PackPass's, likewise
std::vector<char> pack_scratch;

#ifdef PS5_NATIVE
extern "C" [[gnu::weak]] std::int32_t sceKernelAvailableDirectMemorySize(std::int64_t, std::int64_t, std::size_t, std::int64_t*, std::size_t*);
#endif
bool PoolShortForPacking() noexcept {
#ifdef PS5_NATIVE
    const auto total = sceKernelGetDirectMemorySize();
    std::int64_t start = 0;
    std::size_t largest = 0;
    return total > 0 && &sceKernelAvailableDirectMemorySize != nullptr &&
           sceKernelAvailableDirectMemorySize(0, total, SparseSlot, &start, &largest) == 0 &&
           largest < PackBelowLargest();
#else
    return false;
#endif
}

// What the pool has free in aligned 2 MiB pieces (what a guest slot, the driver and the heap take).
// 0 when it cannot be read.
#ifdef PS5_NATIVE
struct PoolRegion { std::int64_t start; std::int64_t end; std::int32_t type; };
extern "C" [[gnu::weak]] std::int32_t sceKernelDirectMemoryQuery(std::int64_t, int, PoolRegion*, std::size_t);
#endif
std::size_t PoolFreePieces() noexcept {
#ifdef PS5_NATIVE
    const std::int64_t total = sceKernelGetDirectMemorySize();
    if (total <= 0 || &sceKernelDirectMemoryQuery == nullptr) return 0;
    const auto pieces = [](std::int64_t from, std::int64_t to) noexcept {
        const std::int64_t first = (from + std::int64_t(SparseSlot) - 1) / std::int64_t(SparseSlot);
        const std::int64_t last = to / std::int64_t(SparseSlot);
        return last > first ? static_cast<std::size_t>(last - first) * SparseSlot : std::size_t{0};
    };
    std::size_t free_bytes = 0;
    std::int64_t offset = 0;
    unsigned regions = 0;
    PoolRegion region{};
    while (offset < total && regions < 16384 && sceKernelDirectMemoryQuery(offset, 1, &region, sizeof(region)) == 0 &&
           region.end > offset) {
        free_bytes += pieces(offset, region.start);
        offset = region.end;
        ++regions;
    }
    if (regions < 16384) free_bytes += pieces(offset, total);
    return free_bytes;
#else
    return 0;
#endif
}
// (The pool's largest free run is Eden::GuestMemory::LargestRunBytes: src/guest_recovery_plan.h, so
// the recover line and the retry measure one source.)
#ifdef PS5_NATIVE
// (EglantinePS5) EDEN_SWAP_KEEPER_RUN_ADJACENT: the same walk as PoolFreePieces, and each free
// 2 MiB piece gets its bit in `map` (piece n is the pool's bytes from n * 2 MiB; pieces from
// RunMapPieces on are counted and get no bit). The keeper's thread only (KeepFree fills the map,
// and its own call of RecoverMemory reads it: RunFirst).
constexpr std::size_t RunMapPieces = 16384; // 32 GiB of pool
std::uint64_t run_free_map[RunMapPieces / 64];
// (EDEN_SWAP_RECOVER_RUN_ADJACENT) The same for a failed allocation's request: filled and read
// under pack_mutex (RecoverMemory), so the keeper's map, which its thread fills with no lock, is
// never shared.
std::uint64_t recover_free_map[RunMapPieces / 64];
// RunFirst only, and only while pack_mutex is held: both callers (the keeper's branch of
// RecoverMemory and the failed allocation's recover-run branch) hold it. A caller that does not
// would race on this table.
std::uint32_t run_piece_slot[RunMapPieces]; // a piece's place in recover_order, plus one
std::size_t keeper_run_pieces = 0;          // the keeper's thread: the run its call works for, in pieces (0: none)
std::size_t PoolFreeMap(std::uint64_t* map = run_free_map) noexcept {
    std::memset(map, 0, sizeof(run_free_map));
    const std::int64_t total = sceKernelGetDirectMemorySize();
    if (total <= 0 || &sceKernelDirectMemoryQuery == nullptr) return 0;
    const auto pieces = [map](std::int64_t from, std::int64_t to) noexcept {
        const std::int64_t first = (from + std::int64_t(SparseSlot) - 1) / std::int64_t(SparseSlot);
        const std::int64_t last = to / std::int64_t(SparseSlot);
        for (std::int64_t piece = first; piece < last && piece < std::int64_t(RunMapPieces); ++piece)
            map[piece / 64] |= std::uint64_t{1} << (piece % 64);
        return last > first ? static_cast<std::size_t>(last - first) * SparseSlot : std::size_t{0};
    };
    std::size_t free_bytes = 0;
    std::int64_t offset = 0;
    unsigned regions = 0;
    PoolRegion region{};
    while (offset < total && regions < 16384 && sceKernelDirectMemoryQuery(offset, 1, &region, sizeof(region)) == 0 &&
           region.end > offset) {
        free_bytes += pieces(offset, region.start);
        offset = region.end;
        ++regions;
    }
    if (regions < 16384) free_bytes += pieces(offset, total);
    return free_bytes;
}
#endif
// Idle slots (above): how long a slot must stay untouched before it is packed, how long a touched
// slot is left alone (doubled each time it was touched, up to 8 times: ProbeSlot), and how many
// slots a pass may make Idle (2 GiB).
std::size_t IdleSeconds() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_CRAM_IDLE_S", 10);
    return seconds;
}
std::size_t IdleBackoff() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_CRAM_IDLE_BACKOFF_S", 5);
    return seconds;
}
constexpr std::size_t IdlePerPass = 1024;

// (ColdPass, below: a sampled hash of each Own slot, and when it last changed.)
std::vector<std::uint64_t> cold_hash;
std::vector<std::uint32_t> cold_since; // per Own slot: when its hash last changed (s, steady clock)

// Slots that did not compress when last looked at, until they are written again (ColdPass sees their
// sampled hash change): LZ4 is not tried on them again.
std::uint8_t* pack_raw = nullptr;
// Slots the swap store did not hold all of when they were last to go there without a write, until
// they are written again: not hashed and looked up again for nothing.
std::uint8_t* swap_absent = nullptr;
// A recovery is packing (pack_mutex held): a packed slot's block goes straight back to the pool, not
// to the blocks kept for unpacking, and pack_released tells whether it did (the store may have taken
// it instead). The driver asked 32 MiB back, was told 32 MiB, and found none: the blocks had gone to
// refill what unpacks had used, and its allocation ended the session.
bool recovering = false, pack_released = false;
std::atomic<std::uint64_t> swap_last_resort{0}; // slots that went to the swap store as a request's last resort (RecoverMemory)
// Whether the swap store had room for more pages when the driver's last recovery ended (1: room, 0:
// full or off). RecoverMemory reports it under pack_mutex; the retry
// (Eglantine/src/video_core/eden_recovery.cpp) does not count a try as final while it is 1.
std::atomic<int> store_can_take{0};
// May the slot go to the swap store: never; only if that writes nothing (the store holds all of it);
// with writes, inside the budget's part that is not kept for failed allocations; with writes down
// to the budget's last byte.
enum class Swap { No, Reuse, Yes, Urgent };

#ifdef PS5_NATIVE
// ---- Units: how a slot goes in units, and what becomes of its units afterwards (see "Units" above) ----
std::size_t ProbeColdSeconds() noexcept;
std::uint8_t* unit_scratch = nullptr; // a slot's packed units, side by side (pack_mutex)
std::uint8_t* unit_stage = nullptr;   // idle units' bytes at their places in a slot (pack_mutex)
bool UnitsReady() noexcept {
    return unit_zstd_ready.load(std::memory_order_acquire) && unit_slots != nullptr && unit_bytes != nullptr &&
           unit_poor != nullptr && swap_units != nullptr && unit_scratch != nullptr && unit_stage != nullptr &&
           slab_base != 0 && IdleEnabled() && idle_since != nullptr && !PackKeep();
}

// The slot's memo for UnitsOut (EDEN_SWAP_MEMO; the slot is locked), or null: the switch is off, the
// tables are not there, or the GPU's caches hold pages of the slot. Such a slot may be Idle or in
// units (EDEN_CRAM_KEEP_GPU_MAPPED=0), and what the GPU can do to its pages is not known from here:
// its units are worked out each time. (A page that comes to the caches later: eden_guest_gpu_cached.)
UnitMemo* UnitMemoFor(std::size_t slot) noexcept {
    if (UnitMemoMode() == 0 || unit_memo == nullptr || unit_memo_values == nullptr || slot >= unit_memo_slots) return nullptr;
    if (auto* const cached = gpu_cached_table.load(std::memory_order_acquire);
        cached != nullptr && slot < gpu_cached_slots && cached[slot].load(std::memory_order_acquire) > 0) {
        unit_memo[slot] = {};
        return nullptr;
    }
    return unit_memo + slot;
}

// Idle -> Packed, in units (the slot is locked and Idle; pack_mutex held).
bool PackSlotUnits(SparseRange& range, std::size_t slot, Swap swap) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    const std::uintptr_t at = SlotAddress(range, slot);
    const SwapWrites writes = swap == Swap::Urgent ? SwapWrites::Urgent : swap == Swap::Yes ? SwapWrites::Budget : SwapWrites::None;
    if (writes == SwapWrites::None && unit_poor[slot] != 0) {
        UnlockSlot(range, slot, SlotIdle);
        pack_skips.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    // Readable, not writable, while its units are looked at.
    if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ) != 0) std::abort();
    std::uint32_t taken[SwapUnits] = {};
    std::uint32_t got = 0;
    const auto leave = [&]() noexcept {
        for (std::size_t unit = 0; unit < SwapUnits; ++unit)
            if (got >> unit & 1) (void)UnitGive(taken[unit]);
        if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_NONE) != 0) std::abort();
        UnlockSlot(range, slot, SlotIdle);
        pack_skips.fetch_add(1, std::memory_order_relaxed);
        return false;
    };
    std::uint32_t units[SwapUnits];
    std::uint16_t sizes[SwapUnits];
    bool wrote = false;
    // (EDEN_SWAP_MEMO) The slot is Idle: nothing has written it since it was last looked at here.
    // Where it stays Idle below (leave), the memo made now is for the next look.
    UnitMemo* const memo = UnitMemoFor(slot);
    const UnitMapScope map_scope{UnitMapFor(slot)}; // (EDEN_SWAP_UNIT_MAP: released when the slot is unlocked below)
    Eden::SwapUnitMap::Map* const map = map_scope.map;
    // (EDEN_SWAP_UNIT_MAP) The store's epoch, read once: UnitsOut plans against this store, and
    // UnitMapStore records against the same value. Nothing can change it here while pack_mutex is
    // held, which every epoch change takes; the one value keeps the plan and the record of one store.
    const std::uint32_t map_epoch = swap_map_epoch.load(std::memory_order_seq_cst);
    std::uint32_t late = 0; // (EDEN_SWAP_MEMO_PACK: units that have a place in unit_scratch and no bytes there yet)
    // (EDEN_SWAP_UNIT_MAP) The mix this call writes: `units` gets a record for each of the 32 units.
    // A unit the map holds clean takes its old store slot (or UnitZero) and adds no byte to `used`;
    // only the due units are compressed, hashed, looked up and appended side by side. The append
    // therefore writes the changed units alone, while the clean ones keep pointing at the store.
    // The mask names the units to consider, not the units to write: UnitsOut asks the map about
    // each one, so every unit is passed and the map chooses the clean from the due.
    constexpr std::uint32_t EveryUnit = 0xFFFFFFFFu;
    std::size_t used = UnitsOut(reinterpret_cast<const std::uint8_t*>(at), EveryUnit, units, sizes, unit_scratch, 0, writes,
                                &wrote, memo, memo != nullptr ? unit_memo_values + slot * SwapUnits : nullptr,
                                memo != nullptr && UnitMemoPack() ? &late : nullptr, map_epoch, map);
    // (EDEN_SWAP_UNIT_MAP) The store started over before this pack read its epoch: the places the
    // map gave name a store that is gone, and the records would send a later UnitBack to bytes that
    // are not the unit's. Abandon the pack: the slot stays Idle, and its next pack works every unit
    // out against the new store (the map is dropped and stamped for it, and unit_map_stale counts
    // the places that went with the old store). On the service's path pack_mutex is held from
    // UnitMapFor to UnitMapStore and every epoch change takes pack_mutex, so this cannot happen
    // there; it is the guard for a caller outside that.
    if (UnitMapAbandon(map, map_epoch)) return leave();
    std::uint32_t stay = 0;
    std::size_t packed_units = 0;
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        if (units[unit] == 0) stay |= 1u << unit;
        else if (units[unit] != UnitZero && (units[unit] & UnitPacked)) ++packed_units;
    }
    const std::size_t staying = static_cast<std::size_t>(__builtin_popcount(stay));
    if (stay != 0 && SparseSlot - staying * SwapUnit - used < UnitMinGain) {
        if (writes == SwapWrites::None) unit_poor[slot] = 1;
        return leave();
    }
    // Memory of their own for the units that stay.
    const std::size_t slabs_before = slab_held.load(std::memory_order_relaxed);
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        if (!(stay >> unit & 1)) continue;
        if (!UnitTake(&taken[unit])) return leave();
        got |= 1u << unit;
        std::memcpy(UnitView(taken[unit]), reinterpret_cast<const void*>(at + unit * SwapUnit), SwapUnit);
    }
    // (EDEN_SWAP_MEMO_PACK) The slot goes: its units that were not packed yet are, while the slot
    // can still be read and left as it is. A size that is not the memo's: the memo goes, the slot stays.
    if (late != 0 && !UnitsPackLate(reinterpret_cast<const std::uint8_t*>(at), late, units, sizes, unit_scratch)) {
        UnitMemoForget(slot);
        return leave();
    }
    if (used != 0 && !StoreStart()) return leave();
    DropSlotAliases(range, slot);
    // The slot's address space is a reservation from here: every access faults and waits for the slot.
    const int reserved = ReserveOver(reinterpret_cast<void*>(at), SparseSlot, SparseSlot);
    if (reserved == -1) return leave();
    if (reserved != 1) std::abort(); // unmapped and not reserved: another mapping could land in the guest's range
    std::int64_t donate = range.physical[slot];
    void* data = nullptr;
    if (used != 0) {
        data = StoreAlloc(used, &donate);
        if (data == nullptr) {
            // No room in the packed store: the block, untouched, comes back.
            if (!MapSlot(at, PROT_NONE, range.physical[slot])) std::abort();
            for (std::size_t unit = 0; unit < SwapUnits; ++unit)
                if (got >> unit & 1) (void)UnitGive(taken[unit]);
            UnlockSlot(range, slot, SlotIdle);
            pack_skips.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        std::memcpy(data, unit_scratch, used);
    }
    pack_released = false;
    if (donate >= 0 && (recovering || !KeepForUnpack(donate))) {
        if (sceKernelReleaseDirectMemory(donate, SparseSlot) != 0) std::abort();
        // (Not counted as given back when the units that stay took a new slab.)
        pack_released = slab_held.load(std::memory_order_relaxed) <= slabs_before;
    }
    range.physical[slot] = -1;
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        const bool stays = (stay >> unit & 1) != 0;
        swap_units[slot * SwapUnits + unit] = stays ? UnitHere | taken[unit] : units[unit];
        unit_bytes[slot * SwapUnits + unit] = stays ? std::uint16_t{0} : sizes[unit];
        if (stays) slab_owner[taken[unit]] = static_cast<std::uint32_t>(slot * SwapUnits + unit + 1);
    }
    unit_slots[slot] = {stay, stay, idle_since[slot], 0, 0};
    // (EDEN_SWAP_UNIT_MAP) The record of these units is of the store this pack planned against
    // (`map_epoch`). A false means that store is gone and the records name another store's bytes:
    // no such record may reach the slot. pack_mutex rules that out on this path, so a false here is
    // a broken invariant, and the pack stops rather than leave the slot with places it cannot trust.
    if (!UnitMapStore(map, swap_units + slot * SwapUnits, 0xFFFFFFFFu, map_epoch)) std::abort();
    table[slot] = {data, static_cast<std::uint32_t>(used), 0, 0, true};
    guest_committed.fetch_sub(SparseSlot - staying * SwapUnit, std::memory_order_relaxed);
    packed_count.fetch_add(1, std::memory_order_relaxed);
    packed_bytes.fetch_add(used, std::memory_order_relaxed);
    packs.fetch_add(1, std::memory_order_relaxed);
    unit_slots_made.fetch_add(1, std::memory_order_relaxed);
    unit_packed.fetch_add(packed_units, std::memory_order_relaxed);
    unit_stayed.fetch_add(staying, std::memory_order_relaxed);
    if (wrote && slot < cold_since.size()) NoteSwapWrite(slot, ColdNow() - cold_since[slot], true);
    // (EDEN_SWAP_MEMO) The units that stay took the same bytes to their slabs and are not mapped:
    // their memo stays. The others are gone.
    UnitMemoForgetUnits(slot, ~stay);
    UnlockSlot(range, slot, SlotPacked);
    return true;
}

// The idle units of a slot in units go the way its others went (the slot is locked; pack_mutex
// held). Returns how many went; *blocks: slabs that went back to the pool with them.
std::size_t UnitsEvict(std::size_t slot, SwapWrites writes, std::size_t* blocks) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    UnitSlot& state = unit_slots[slot];
    const std::uint32_t mask = state.idle & state.here;
    if (mask == 0) return 0;
    std::uint32_t* const records = swap_units + slot * SwapUnits;
    std::uint16_t* const bytes = unit_bytes + slot * SwapUnits;
    // The slot's packed piece is made anew: the units it still holds first, then those that join them.
    std::uint32_t moved[SwapUnits];
    std::size_t used = 0;
    const auto* const old = static_cast<const std::uint8_t*>(table[slot].data);
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        moved[unit] = records[unit];
        if ((state.here >> unit & 1) || records[unit] == UnitZero || !(records[unit] & UnitPacked)) continue;
        if (old == nullptr) return 0; // (never: a packed unit has its piece)
        std::memcpy(unit_scratch + used, old + (records[unit] & UnitIndex), bytes[unit]);
        moved[unit] = UnitPacked | static_cast<std::uint32_t>(used);
        used += bytes[unit];
    }
    for (std::size_t unit = 0; unit < SwapUnits; ++unit)
        if (mask >> unit & 1) std::memcpy(unit_stage + unit * SwapUnit, UnitView(records[unit] & UnitIndex), SwapUnit);
    std::uint32_t units[SwapUnits];
    std::uint16_t sizes[SwapUnits];
    bool wrote = false;
    // (EDEN_SWAP_MEMO) Idle units: not mapped since they were last looked at, here or as the slot went.
    UnitMemo* const memo = UnitMemoFor(slot);
    const UnitMapScope map_scope{UnitMapFor(slot)}; // (EDEN_SWAP_UNIT_MAP: idle units cannot have been written)
    Eden::SwapUnitMap::Map* const map = map_scope.map;
    // (EDEN_SWAP_UNIT_MAP) The store's epoch, read once: UnitsOut plans against this store, and
    // UnitMapStore records against the same value (see PackSlotUnits).
    const std::uint32_t map_epoch = swap_map_epoch.load(std::memory_order_seq_cst);
    std::uint32_t late = 0; // (EDEN_SWAP_MEMO_PACK)
    used = UnitsOut(unit_stage, mask, units, sizes, unit_scratch, used, writes, &wrote, memo,
                    memo != nullptr ? unit_memo_values + slot * SwapUnits : nullptr,
                    memo != nullptr && UnitMemoPack() ? &late : nullptr, map_epoch, map);
    // (EDEN_SWAP_UNIT_MAP) The store started over before this pack read its epoch: no reused place
    // names its bytes, so nothing goes, and the map is dropped and stamped for the new store. (On
    // the service's path pack_mutex is held across the plan and every epoch change takes it; this
    // is the guard for a caller outside that.)
    if (UnitMapAbandon(map, map_epoch)) return 0;
    std::uint32_t going = 0;
    for (std::size_t unit = 0; unit < SwapUnits; ++unit)
        if ((mask >> unit & 1) && units[unit] != 0) going |= 1u << unit;
    if (going == 0) {
        if (writes == SwapWrites::None) unit_poor[slot] = 1;
        return 0;
    }
    void* fresh = nullptr;
    bool anew = true;
    if (used != 0) {
        if (StoreStart()) fresh = StoreAlloc(used, nullptr);
        // (EDEN_SWAP_MEMO_PACK) Only now that the piece has its room are the units packed that had
        // their size from the memo. A size that is not the memo's: nothing goes, the memo is forgotten.
        if (fresh != nullptr && late != 0 && !UnitsPackLate(unit_stage, late, units, sizes, unit_scratch)) {
            StoreRelease(fresh, static_cast<std::uint32_t>(used));
            UnitMemoForgetUnits(slot, mask);
            return 0;
        }
        if (fresh != nullptr) {
            std::memcpy(fresh, unit_scratch, used);
        } else {
            // The pool has no block for the packed store now (this runs when memory is short). The
            // old piece stays as it is, the units that were to join it stay in memory, and those
            // that are zeroes or in the swap store go: what was appended for them is not lost.
            anew = false;
            for (std::size_t unit = 0; unit < SwapUnits; ++unit)
                if ((going >> unit & 1) && units[unit] != UnitZero && (units[unit] & UnitPacked)) going &= ~(1u << unit);
            if (going == 0) return 0;
        }
    }
    if (anew) {
        if (table[slot].data != nullptr) {
            packed_bytes.fetch_sub(table[slot].size, std::memory_order_relaxed);
            StoreRelease(table[slot].data, table[slot].size);
        }
        packed_bytes.fetch_add(used, std::memory_order_relaxed);
        table[slot].data = fresh;
        table[slot].size = static_cast<std::uint32_t>(used);
        state.dead = 0;
    }
    std::size_t gone = 0;
    for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
        if (going >> unit & 1) {
            const std::uint32_t index = records[unit] & UnitIndex;
            records[unit] = units[unit];
            bytes[unit] = sizes[unit];
            if (UnitGive(index) && blocks != nullptr) ++*blocks;
            ++gone;
        } else if (anew && !(state.here >> unit & 1)) {
            records[unit] = moved[unit];
        }
    }
    UnitMemoForgetUnits(slot, going); // (EDEN_SWAP_MEMO: they have no memory to look at any more)
    // (EDEN_SWAP_UNIT_MAP) Where the units that went are now, of the store this call planned
    // against. A false is the broken invariant PackSlotUnits describes: the records must not reach
    // the slot, so the call stops.
    if (!UnitMapStore(map, records, going, map_epoch)) std::abort();
    state.here &= ~going;
    state.idle &= ~going;
    guest_committed.fetch_sub(gone * SwapUnit, std::memory_order_relaxed);
    unit_evicted.fetch_add(gone, std::memory_order_relaxed);
    return gone;
}

// Idle units move out of the slabs that hold few, from the last slab down into room before it, so
// that those slabs go back to the pool (pack_mutex held). A unit that is mapped stays where it is.
void SlabCompact(SparseRange& range) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    if (table == nullptr || slab_base == 0) return;
    std::size_t moves = 0;
    for (std::size_t slab = UnitSlabs; slab-- > 0 && moves < 512;) {
        Spin(slab_lock);
        const std::uint32_t used = slab_physical[slab] >= 0 ? slab_used[slab] : 0;
        slab_lock.clear(std::memory_order_release);
        if (used == 0 || __builtin_popcount(used) > 8) continue;
        for (std::size_t bit = 0; bit < SwapUnits; ++bit) {
            if (!(used >> bit & 1)) continue;
            const std::uint32_t index = static_cast<std::uint32_t>(slab * SwapUnits + bit);
            const std::uint32_t owner = slab_owner[index]; // (looked at again under the slot's lock)
            if (owner == 0) continue;
            const std::size_t slot = (owner - 1) / SwapUnits, unit = (owner - 1) % SwapUnits;
            if (!TryLockSlot(range, slot)) continue;
            const std::uint8_t slot_state = SlotState(range, slot);
            bool room = true;
            if (slot_state == SlotPacked && table[slot].units && (unit_slots[slot].here >> unit & 1) &&
                (unit_slots[slot].idle >> unit & 1) && swap_units[slot * SwapUnits + unit] == (UnitHere | index)) {
                std::uint32_t fresh = 0;
                room = UnitTake(&fresh, slab);
                if (room) {
                    std::memcpy(UnitView(fresh), UnitView(index), SwapUnit);
                    swap_units[slot * SwapUnits + unit] = UnitHere | fresh;
                    slab_owner[fresh] = owner;
                    (void)UnitGive(index);
                    ++moves;
                }
            }
            UnlockSlot(range, slot, slot_state);
            if (!room) {
                unit_moved.fetch_add(moves, std::memory_order_relaxed);
                return; // no slab before this one has room
            }
        }
    }
    unit_moved.fetch_add(moves, std::memory_order_relaxed);
}

// Each slot in units, once a pass or at a request for memory (pack_mutex held): units still idle
// after `idle_for` seconds go; and, for the pass (`cool`), the units of a slot left alone for its
// time lose their access, in one reservation over the slot. Stops once `want` bytes of slabs went
// back (0: no such end). Returns the bytes of slabs that went back to the pool.
// `deadline_ns` (EDEN_RECOVER_DEADLINE_MS; 0: none): a time on SwapNow's clock, looked at between
// two slots that were worked on. Once it has passed no further slot is taken and `*cut` is set;
// the slabs are still compacted for what went.
std::size_t UnitSweep(SparseRange& range, std::uint32_t now, std::size_t idle_for, bool cool, SwapWrites writes,
                      std::size_t want, std::uint64_t deadline_ns = 0, bool* cut = nullptr) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    if (table == nullptr || !UnitsReady()) return 0;
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    const std::size_t before = slab_held.load(std::memory_order_relaxed);
    const std::size_t store_before = store_held.load(std::memory_order_relaxed);
    std::size_t evicted = 0, blocks = 0;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        if (SlotState(range, slot) != SlotPacked || !table[slot].units) continue;
        const UnitSlot peek = unit_slots[slot]; // (looked at again under the slot's lock)
        const bool due = peek.idle != 0 && now - peek.idle_since >= idle_for &&
                         !(writes == SwapWrites::None && unit_poor[slot] != 0);
        const bool cools = cool && (peek.here & ~peek.idle) != 0 &&
                           now - touch_since[slot].load(std::memory_order_relaxed) >=
                               (IdleBackoff() << std::min<unsigned>(touch_times[slot].load(std::memory_order_relaxed), 3));
        if (!due && !cools) continue;
        if (!TryLockSlot(range, slot)) continue;
        // (Another thread may have made it whole, or given it back, between the look and the lock.)
        const std::uint8_t found = SlotState(range, slot);
        if (found == SlotPacked && table[slot].units) {
            UnitSlot& state = unit_slots[slot];
            if (state.idle != 0 && now - state.idle_since >= idle_for && !(writes == SwapWrites::None && unit_poor[slot] != 0)) {
                evicted += UnitsEvict(slot, writes, &blocks);
            } else if (cool && (state.here & ~state.idle) != 0 && !GpuKeepsSlot(slot)) {
                // (EglantinePS5: a slot mapped for the GPU keeps the units it has back, GpuKeepsSlot.)
                // Not while they are written: the sampled hash of the units with access must have
                // stood still for ProbeColdSeconds, as a slot's must (ProbeSlot has why).
                const std::uint32_t awake = state.here & ~state.idle;
                std::uint64_t hash = awake;
                for (std::size_t unit = 0; unit < SwapUnits; ++unit) {
                    if (!(awake >> unit & 1)) continue;
                    const auto* const word =
                        reinterpret_cast<const volatile std::uint64_t*>(UnitView(swap_units[slot * SwapUnits + unit] & UnitIndex));
                    for (std::size_t i = 0; i < SwapUnit / 8; i += SwapUnit / 8 / 16) hash = Mix(hash, word[i] ^ word[i + 1]);
                }
                if (slot >= cold_hash.size() || slot >= cold_since.size()) {
                    // (no place to keep the hash: left as it is)
                } else if (cold_hash[slot] != hash) {
                    cold_hash[slot] = hash;
                    cold_since[slot] = now;
                } else if (now - cold_since[slot] >= ProbeColdSeconds()) {
                    const int reserved = ReserveOver(reinterpret_cast<void*>(SlotAddress(range, slot)), SparseSlot, SparseSlot);
                    if (reserved == 0) std::abort(); // unmapped and not reserved
                    if (reserved == 1) {
                        // (Units idle since before keep their time: they go when theirs is up.)
                        //
                        // (EDEN_SWAP_UNIT_MAP) No unit is readable now, whether the slot had idle
                        // units before or not: the reservation took every mapping away, so no
                        // reading mark may stay to be read against a torn-down mapping.
                        state.reading = 0;
                        if (state.idle == 0) state.idle_since = now;
                        state.idle = state.here;
                        idled.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
        }
        UnlockSlot(range, slot, found);
        if (swap_refused && writes != SwapWrites::None) break;
        if (want != 0 && blocks * SparseSlot >= want) break;
        if (deadline_ns != 0 && SwapNow() >= deadline_ns) {
            if (cut != nullptr) *cut = true;
            break;
        }
    }
    if (evicted != 0) SlabCompact(range);
    // Less what the packed store took for the units that went into it.
    const std::size_t after = slab_held.load(std::memory_order_relaxed) + store_held.load(std::memory_order_relaxed);
    return before + store_before > after ? before + store_before - after : 0;
}
#endif

// Idle -> Packed (Own, without Idle slots): the scanner, or a recovery (pack_mutex held). Readable
// and not writable while it is compressed, then the zero block with no access.
bool PackSlot(SparseRange& range, std::size_t slot, Swap swap = Swap::No) noexcept {
#ifdef PS5_NATIVE
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    if (table == nullptr) return false;
    if (GpuKeepsSlot(slot)) {
        pack_gpu_skips.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (!TryLockSlot(range, slot)) return false;
    // Only a slot that is still what it was chosen for: Idle, where slots are made Idle (one touched
    // since its caller listed it is in use again: Own or Clean), else Own. (And not mapped for the
    // GPU since: GpuKeepsSlot.)
    const std::uint8_t before = SlotState(range, slot);
    if (before != (IdleEnabled() && idle_since != nullptr ? SlotIdle : SlotOwn) || GpuKeepsSlot(slot)) {
        UnlockSlot(range, slot, before);
        return false;
    }
    const std::uintptr_t at = SlotAddress(range, slot);
    const int access_before = before == SlotOwn ? PROT_READ | PROT_WRITE : PROT_NONE;
    // The slot stays as it was.
    const auto leave = [&](bool skipped) noexcept {
        if (mprotect(reinterpret_cast<void*>(at), SparseSlot, access_before) != 0) std::abort();
        UnlockSlot(range, slot, before);
        if (skipped) pack_skips.fetch_add(1, std::memory_order_relaxed);
        return false;
    };
    const bool in_swap = table[slot].swap != 0; // Idle from Clean: the swap store has its bytes, and where is known
    // In units, when they are on (a slot with a whole copy in the swap store goes as it always did).
    if (!in_swap && before == SlotIdle && UnitsReady()) return PackSlotUnits(range, slot, swap);
    if (in_swap && swap == Swap::No) {
        UnlockSlot(range, slot, before);
        return false;
    }
    int size = 0;
    void* data = nullptr;
    bool to_swap = in_swap;
    std::uint64_t hash = 0;
    std::uint32_t units[SwapUnits];
    // What the writer finishes, when the next swap-out goes to it (EDEN_SWAP_WRITER).
    SwapDeferred deferred;
    SwapSlotRestore restore;
    if (!in_swap) {
        const bool may_swap = swap != Swap::No && SwapOn() && swap_units != nullptr;
        // Known not to compress: nothing to do unless it may go to the swap store; and one that is to
        // go without a write is not looked up again while it is as it was when the store had not all
        // of it (swap_absent).
        bool compresses = false;
        if (pack_raw != nullptr && pack_raw[slot] != 0) {
            if (!may_swap || (swap == Swap::Reuse && swap_absent != nullptr && swap_absent[slot] != 0)) {
                UnlockSlot(range, slot, before);
                pack_skips.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
        }
        // Readable, not writable, while it is compressed (or looked up in the swap store and written there).
        if (before == SlotOwn) Fence(at);
        else if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_READ) != 0) std::abort();
        if (pack_raw == nullptr || pack_raw[slot] == 0) {
            size = LZ4_compress_default(reinterpret_cast<const char*>(at), pack_scratch.data(),
                                        static_cast<int>(SparseSlot), static_cast<int>(pack_scratch.size()));
            compresses = size > 0 && size <= static_cast<int>(SparseSlot * PackMaxRatio);
            if (pack_raw != nullptr) pack_raw[slot] = compresses ? 0 : 1;
        }
        if (!compresses) {
            // Not for the packed store. To the swap store when it may, while the slot can still be read.
            if (!may_swap) return leave(true);
            const std::uint64_t written = swap_written.load(std::memory_order_relaxed);
            const SwapWrites writes =
                swap == Swap::Reuse ? SwapWrites::None : swap == Swap::Urgent ? SwapWrites::Urgent : SwapWrites::Budget;
            // The block this slot gives up, and the writer that gives it up after both writes
            // (EDEN_SWAP_WRITER). The append then leaves this thread here; the block goes back from
            // the writer's, once its data and its index are written (AC 2).
            const std::int64_t swap_release = PackKeep() && pack_kept != nullptr ? -1 : range.physical[slot];
            if (SwapWriterOn() && swap_release >= 0) {
                deferred.release = swap_release;
                deferred.keep = !recovering; // (a recovery must free the block now, never keep it)
                restore = {&range, at, slot, before, access_before, swap_release};
                deferred.restore = &restore;
            }
            // (EDEN_SWAP_MEMO_SLOT) Only for a slot that is Idle: where it stays Idle (leave), the memo
            // made now is for the next look. An Own slot can be written between two looks: no memo.
            UnitMemo* const memo = before == SlotIdle && UnitMemoSlot() ? UnitMemoFor(slot) : nullptr;
            if (!SwapOutSlot(at, units, writes, &deferred, memo,
                             memo != nullptr ? unit_memo_values + slot * SwapUnits : nullptr)) {
                if (swap == Swap::Reuse && swap_absent != nullptr) swap_absent[slot] = 1;
                return leave(true);
            }
            hash = FullHash(at, SparseSlot);
            if (slot < cold_since.size())
                NoteSwapWrite(slot, ColdNow() - cold_since[slot], swap_written.load(std::memory_order_relaxed) != written);
            to_swap = true;
        } else if (!StoreStart()) {
            return leave(true);
        }
    }
    DropSlotAliases(range, slot);
    // No access first: from here every reader faults and waits for the slot. Mapped readable even
    // for a moment, the zero block would show zeroes where the guest's data was (a pointer read
    // there made a guest thread jump to address 0).
    if (mprotect(reinterpret_cast<void*>(at), SparseSlot, PROT_NONE) != 0) std::abort();
    if (!MapSlot(at, PROT_NONE, zero_block)) {
        // The system will not map with no access: the slot stays as it was, and packing stops.
        // (What went to the swap store for it stays there: found again by its contents.)
        pack_refused.store(true, std::memory_order_relaxed);
        Note("EDEN_CRAM_PACK off: the system refused a no-access mapping\n");
        return leave(false);
    }
    // The slot's block, mapped nowhere now: the store may take it when the pool has no block.
    std::int64_t donate = PackKeep() && pack_kept != nullptr ? -1 : range.physical[slot];
    if (!to_swap) {
        data = StoreAlloc(static_cast<std::size_t>(size), &donate);
        if (data == nullptr) {
            // No room anywhere (the store's address space is full): the block, untouched, comes back.
            if (!MapSlot(at, access_before, range.physical[slot])) std::abort();
            UnlockSlot(range, slot, before);
            pack_skips.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        std::memcpy(data, pack_scratch.data(), static_cast<std::size_t>(size));
    }
    pack_released = false;
    if (PackKeep() && pack_kept != nullptr) {
        pack_kept[slot] = range.physical[slot];
    } else if (deferred.queued) {
        // The writer gives the block back after both writes: the memory is free when it does, not
        // now. A recovery that must have it waits for the writer before it says what it freed.
        pack_released = true;
    } else if (donate >= 0 && (recovering || !KeepForUnpack(donate))) {
        if (sceKernelReleaseDirectMemory(donate, SparseSlot) != 0) std::abort();
        pack_released = true;
    }
    range.physical[slot] = -1;
    guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
    if (in_swap) {
        swap_reused.fetch_add(1, std::memory_order_relaxed); // its entry stays: nothing was looked up or written
    } else if (to_swap) {
        std::memcpy(swap_units + slot * SwapUnits, units, sizeof(units));
        table[slot] = {nullptr, 0, 1, hash};
        swap_slots.fetch_add(1, std::memory_order_relaxed);
    } else {
        table[slot] = {data, static_cast<std::uint32_t>(size), 0, 0};
        packed_count.fetch_add(1, std::memory_order_relaxed);
        packed_bytes.fetch_add(static_cast<std::uint64_t>(size), std::memory_order_relaxed);
    }
    packs.fetch_add(1, std::memory_order_relaxed);
    UnitMemoForget(slot); // (EDEN_SWAP_MEMO: packed whole, it has no units)
    UnlockSlot(range, slot, SlotPacked);
    return true;
#else
    (void)range;
    (void)slot;
    (void)swap;
    return false;
#endif
}

// ---- Research: how much of the held memory is unwritten for a while, and how it compresses ----
// EDEN_CRAM_COLD_REPORT=1: every pass hashes every 64th word of each Own slot; a slot whose hash
// stays the same is counted as unwritten for that many passes (reads are not seen). Up to
// ColdSamples slots unwritten for ColdSeconds are compressed with LZ4 per pass, to estimate
// what compressing them would give back. Measurement only: nothing changes in the slots.
bool ColdReport() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_CRAM_COLD_REPORT");
        return value != nullptr && value[0] == '1';
    }();
    return on;
}
constexpr std::size_t ColdSamples = 24;
std::size_t ColdSecondsNow() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_CRAM_PACK_COLD_S", 30);
    return seconds;
}
#define ColdSeconds ColdSecondsNow()
std::uint32_t ColdNow() noexcept {
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}
std::size_t cold_rotor = 0;
std::atomic<std::uint64_t> cold_1{0}, cold_3{0}, cold_6{0}, cold_own{0}, cold_zero{0}, cold_zero_old{0};
// Diagnostic (MKW leak): every 64th word of the slot is zero.
bool ColdLooksZero(std::uintptr_t at) noexcept {
    const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
    for (std::size_t i = 0; i < SparseSlot / 8; i += 64)
        if (word[i] != 0) return false;
    return true;
}
std::atomic<std::uint64_t> cold_sampled_bytes{0}, cold_compressed_bytes{0}, cold_compress_ns{0};

std::uint64_t ColdHash(std::uintptr_t at) noexcept {
    const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
    std::uint64_t hash = 0;
    for (std::size_t i = 0; i < SparseSlot / 8; i += 64) hash = Mix(hash, word[i]);
    return hash;
}

void PackPass(SparseRange& range, std::size_t slots, std::vector<std::size_t>& candidates) noexcept;

// A slot is probed (made Idle) when nothing has written it for ProbeColdSeconds (its sampled hash
// stood still that long; a Clean slot cannot have been written) and the time it is left alone after
// a touch has run out. Slots being written are never probed: they would only fault, and a slot
// with no access is one the system cannot read or write on the app's behalf (a file write from a
// guest buffer would fail), which memory in use must not risk. pack_mutex held.
std::size_t ProbeColdSeconds() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_CRAM_PROBE_COLD_S", 8);
    return seconds;
}
// `forced_cold` (EDEN_SWAP_LAST_RESORT_PROBE_S; 0: not forced): a request for memory got less than
// it asked, so a slot unwritten for that many seconds is probed inside the time it is left alone
// after a touch too. Every other rule stays.
bool ProbeSlot(SparseRange& range, std::size_t slot, std::uint32_t now, std::size_t forced_cold = 0) noexcept {
    const std::uint8_t state = SlotState(range, slot);
    if (state != SlotOwn && state != SlotClean) return false;
    if (state == SlotOwn && now - cold_since[slot] < (forced_cold != 0 ? forced_cold : ProbeColdSeconds())) return false;
    // Left alone after a touch for 5 s, twice as long each time, 40 s at most. It was 320 s: eight
    // minutes into a Mario Kart World session most slots had been touched six times and were looked
    // at once in five minutes; requests that needed 400 MiB found 350 MiB of Idle slots, while
    // 1.5 GB of the game's memory had not been written for a minute. A probe that is touched costs
    // one fault (0.1 ms).
    if (forced_cold == 0 && now - touch_since[slot].load(std::memory_order_relaxed) <
                                (IdleBackoff() << std::min<unsigned>(touch_times[slot].load(std::memory_order_relaxed), 3)))
        return false;
    // (EglantinePS5) Never memory the GPU reads: GpuKeepsSlot, looked at again under the lock.
    if (GpuKeepsSlot(slot) || !TryLockSlot(range, slot)) return false;
    const std::uint8_t locked = SlotState(range, slot);
    const bool made = (locked == SlotOwn || locked == SlotClean) && !GpuKeepsSlot(slot) && MakeIdle(range, slot, now);
    UnlockSlot(range, slot, made ? SlotIdle : locked);
    return made;
}
// When memory was refused: how long a slot must have been Idle before it may be taken. Shorter than
// for the scanner's own passes (IdleSeconds): the allocation that gets nothing ends the session.
std::size_t UrgentIdleSeconds() noexcept {
    static const std::size_t seconds = EnvOr("EDEN_CRAM_URGENT_IDLE_S", 2);
    return seconds;
}


// Diagnostic: the zero block (every untouched slot shows it, and the sparse tables' unused parts) must
// stay zero. Written through a mapping that should not allow it, every untouched slot of the game
// would read that garbage. Checked each pass through a read-only view of its own.
std::atomic<std::uint64_t> zero_block_dirty{0};
void CheckZeroBlock() noexcept {
#ifdef PS5_NATIVE
    static const volatile std::uint64_t* view = []() -> const volatile std::uint64_t* {
        void* at = reinterpret_cast<void*>(cpu_mapping_hint);
        if (zero_block < 0 || sceKernelMapDirectMemory(&at, SparseSlot, PROT_READ, 0, zero_block, SparseSlot) != 0)
            return nullptr;
        return static_cast<const volatile std::uint64_t*>(at);
    }();
    if (view == nullptr) return;
    for (std::size_t i = 0; i < SparseSlot / 8; i += 8)
        if (view[i] != 0) {
            if (zero_block_dirty.fetch_add(1, std::memory_order_relaxed) < 4) {
                char line[160];
                const int n = std::snprintf(line, sizeof(line), "EDEN_CRAM_ZERO_BLOCK written: word %zu is %#llx\n", i,
                                            (unsigned long long)view[i]);
                if (n > 0) Report(line);
            }
            return;
        }
#endif
}

#ifdef PS5_NATIVE
extern "C" int pthread_getname_np(pthread_t, char*, std::size_t);
#endif
void CountUnpacker(std::size_t slot) noexcept {
    char name[24] = "?";
#ifdef PS5_NATIVE
    (void)pthread_getname_np(pthread_self(), name, sizeof(name));
#endif
    name[sizeof(name) - 1] = 0;
    if ((std::strcmp(name, "GPU") == 0 || std::strcmp(name, "GPUBack") == 0) && gpu_touched != nullptr &&
        slot < gpu_cached_slots && gpu_touched[slot].exchange(1, std::memory_order_acq_rel) == 0)
        pack_gpu_marked.fetch_add(1, std::memory_order_relaxed);
    while (unpackers_lock.test_and_set(std::memory_order_acquire)) {}
    for (auto& entry : unpackers) {
        if (entry.name[0] == 0) std::memcpy(entry.name, name, sizeof(name));
        if (std::strcmp(entry.name, name) == 0) {
            entry.count.fetch_add(1, std::memory_order_relaxed);
            break;
        }
    }
    unpackers_lock.clear(std::memory_order_release);
}
void ReportUnpackers() noexcept {
    char line[512];
    int length = std::snprintf(line, sizeof(line), "EDEN_CRAM_UNPACKERS");
    for (auto& entry : unpackers) {
        if (entry.name[0] == 0 || length <= 0 || length >= static_cast<int>(sizeof(line)) - 40) break;
        length += std::snprintf(line + length, sizeof(line) - length, " %s=%u", entry.name,
                                entry.count.load(std::memory_order_relaxed));
    }
    if (length > 0 && length < static_cast<int>(sizeof(line)) - 1) {
        line[length] = '\n';
        line[length + 1] = 0;
        Report(line);
    }
}

void ColdPass(SparseRange& range, std::size_t slots) noexcept {
    CheckZeroBlock();
    const std::uint64_t wait_start = PackWaitStart();
    // (The scanner thread is not the keeper thread: a pass shows itself in pack_waiters.)
    PackWaiter waiter{false};
    const std::lock_guard pack_lock{pack_mutex};
    waiter.Held();
    PackWaitTook(wait_start);
    holding_pack = true;
    struct Held { ~Held() { holding_pack = false; } } held;
    const PackHold pack_hold; // (the lock's hold, for pack_hold_max_us and pack_hold_p99_us)
    // Room made once: a pass allocates nothing (the heap may be out of memory when it runs).
    static std::vector<std::size_t> candidates;
    if (cold_hash.size() != slots) {
        cold_hash.assign(slots, 0);
        cold_since.assign(slots, ColdNow());
        candidates.clear();
        candidates.reserve(slots);
        pack_ready.reserve(slots);
    }
    candidates.clear();
    std::uint64_t own = 0, c1 = 0, c3 = 0, c6 = 0, zero = 0, zero_old = 0;
    const std::uint32_t now = ColdNow();
    const bool idle_mode = IdleEnabled() && PackEnabled() && idle_since != nullptr;
    const bool pool_short = idle_mode && !pack_refused.load(std::memory_order_relaxed) && PoolShortForPacking();
    std::size_t made_idle = 0;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        const std::uint8_t state = SlotState(range, slot);
        if (state == SlotIdle) {
            // Untouched since it was made Idle (no hash: reading it would wake it).
            ++own;
            if (idle_mode && now - idle_since[slot] >= IdleSeconds()) candidates.push_back(slot);
            continue;
        }
        if (state != SlotOwn && state != SlotClean) {
            // (A slot in units keeps its hash here: UnitSweep, at the end of the pass, compares it.)
            if (const PackedSlot* const packed = packed_slots.load(std::memory_order_acquire);
                state == SlotPacked && packed != nullptr && packed[slot].units)
                continue;
            cold_since[slot] = now;
            cold_hash[slot] = 0;
            continue;
        }
        ++own;
        std::uint32_t age = 0;
        if (state == SlotOwn) {
            const std::uint64_t hash = ColdHash(SlotAddress(range, slot));
            // (A write that dropped the slot's copy in the swap store was counted there.)
            const bool noted = rewrite_noted != nullptr && rewrite_noted[slot].exchange(0, std::memory_order_relaxed) != 0;
            if (hash != cold_hash[slot]) {
                // Written again after a while unwritten: memory the game reuses (swap_rewritten).
                if (!noted && cold_hash[slot] != 0 && now - cold_since[slot] >= RecycleQuietSeconds) NoteRewritten(slot);
                cold_since[slot] = now;
                cold_hash[slot] = hash;
                if (pack_raw != nullptr) pack_raw[slot] = 0; // written: it may compress now
                if (unit_poor != nullptr) unit_poor[slot] = 0;
                if (swap_absent != nullptr) swap_absent[slot] = 0;
            }
            age = now - cold_since[slot];
            c1 += age >= 20;
            c3 += age >= 60;
            c6 += age >= 120;
        }
        // While the pool is short: no access for a while, to learn whether anything touches it.
        if (pool_short && made_idle < IdlePerPass && ProbeSlot(range, slot, now)) {
            ++made_idle;
            continue;
        }
        if (state != SlotOwn) continue;
        if (!idle_mode && age >= ColdSeconds) candidates.push_back(slot);
        if (ColdReport() && ColdLooksZero(SlotAddress(range, slot))) {
            ++zero;
            zero_old += age >= 60;
        }
    }
    cold_zero.store(zero, std::memory_order_relaxed);
    cold_zero_old.store(zero_old, std::memory_order_relaxed);
    cold_own.store(own, std::memory_order_relaxed);
    cold_1.store(c1, std::memory_order_relaxed);
    cold_3.store(c3, std::memory_order_relaxed);
    cold_6.store(c6, std::memory_order_relaxed);
    if (PackEnabled()) PackPass(range, slots, candidates);
    if (!ColdReport()) return;
    const auto start = std::chrono::steady_clock::now();
    const bool can_compress = &::Common::Compression::CompressDataLZ4 != nullptr;
    for (std::size_t i = 0; can_compress && i < std::min(ColdSamples, candidates.size()); ++i) {
        const std::size_t slot = candidates[(cold_rotor + i * 7919) % candidates.size()];
        if (SlotState(range, slot) != SlotOwn) continue; // packed meanwhile: a read would unpack it
        std::vector<std::uint8_t> copy(SparseSlot);
        std::memcpy(copy.data(), reinterpret_cast<const void*>(SlotAddress(range, slot)), SparseSlot);
        const auto packed = ::Common::Compression::CompressDataLZ4(copy.data(), copy.size());
        cold_sampled_bytes.fetch_add(SparseSlot, std::memory_order_relaxed);
        cold_compressed_bytes.fetch_add(packed.empty() ? SparseSlot : packed.size(), std::memory_order_relaxed);
    }
    cold_rotor += ColdSamples;
    cold_compress_ns.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count()), std::memory_order_relaxed);
    const std::uint64_t sampled = cold_sampled_bytes.load(std::memory_order_relaxed);
    char line[400];
    const int length = std::snprintf(line, sizeof(line),
        "EDEN_CRAM_COLD own=%lluMiB unwritten_20s=%lluMiB unwritten_60s=%lluMiB unwritten_120s=%lluMiB "
        "lz4_sampled=%lluMiB lz4_ratio=%.3f lz4_ms=%llu zero_sampled=%lluMiB zero_unwritten_60s=%lluMiB\n",
        (unsigned long long)(own * 2), (unsigned long long)(c1 * 2), (unsigned long long)(c3 * 2),
        (unsigned long long)(c6 * 2), (unsigned long long)(sampled >> 20),
        sampled ? double(cold_compressed_bytes.load(std::memory_order_relaxed)) / double(sampled) : 0.0,
        (unsigned long long)(cold_compress_ns.load(std::memory_order_relaxed) / 1000000),
        (unsigned long long)(cold_zero.load(std::memory_order_relaxed) * 2),
        (unsigned long long)(cold_zero_old.load(std::memory_order_relaxed) * 2));
    if (length > 0) Report(line);
}

#ifdef PS5_NATIVE
// The packed store's blocks are filled one after another, and a block goes back only when all of
// its data did. Slots are unpacked in no order, so blocks stay held for the little that is left in
// them: ten minutes into a Mario Kart World session (3,900 slots packed, 2,700 unpacked again) the
// store held 544 MiB of blocks for 282 MiB of data. When 64 MiB or more of the store is such empty
// space, the data in blocks less than half full moves to the block being filled (a copy under the
// slot's lock; the slot stays Packed), and the emptied blocks go back. pack_mutex held.
std::atomic<std::uint64_t> store_compacted{0};
void StoreCompact(SparseRange& range, std::size_t slots) noexcept {
    PackedSlot* const table = packed_slots.load(std::memory_order_acquire);
    const std::size_t held = store_held.load(std::memory_order_relaxed);
    const std::size_t live = static_cast<std::size_t>(packed_bytes.load(std::memory_order_relaxed));
    static const bool on = EnvOr("EDEN_CRAM_STORE_COMPACT", 1) != 0;
    if (!on || table == nullptr || store_base == 0 || held < live + (std::size_t{64} << 20)) return;
    std::size_t moved = 0;
    for (std::size_t slot = 0; slot < slots && moved < (std::size_t{128} << 20); ++slot) {
        if (SlotState(range, slot) != SlotPacked) continue;
        void* const data = table[slot].data; // (looked at again under the slot's lock)
        if (data == nullptr) continue;        // in the swap store
        const std::size_t block = (reinterpret_cast<std::uintptr_t>(data) - store_base) / StoreBlock;
        if (block == store_current || store_live[block].load(std::memory_order_relaxed) * 2 > StoreBlock) continue;
        if (!TryLockSlot(range, slot)) continue; // (a fault handler has it: TryLockSlot)
        const std::uint8_t state = SlotState(range, slot);
        bool room = true;
        if (state == SlotPacked && table[slot].data == data) {
            const std::uint32_t size = table[slot].size;
            void* const fresh = StoreAlloc(size, nullptr);
            room = fresh != nullptr;
            if (room) {
                std::memcpy(fresh, data, size);
                table[slot].data = fresh;
                StoreRelease(data, size);
                moved += size;
            }
        }
        UnlockSlot(range, slot, state);
        if (!room) break; // the pool has no block for the store now
    }
    if (moved != 0) {
        store_compacted.fetch_add(moved, std::memory_order_relaxed);
        StoreReclaim();
    }
}
#endif

std::uint64_t StoreMoved() noexcept {
#ifdef PS5_NATIVE
    return store_compacted.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

void PackPass(SparseRange& range, std::size_t slots, std::vector<std::size_t>& candidates) noexcept {
#ifdef PS5_NATIVE
    StoreReclaim();
    StoreCompact(range, slots);
#endif
    if (packed_slots.load(std::memory_order_acquire) == nullptr) {
        auto* table = new (std::nothrow) PackedSlot[slots]();
        if (table == nullptr) return;
        if (gpu_touched == nullptr) {
            gpu_touched = new (std::nothrow) std::atomic<std::uint8_t>[slots]();
            if (gpu_cached_slots == 0) gpu_cached_slots = slots;
        }
        if (PackKeep()) {
            pack_kept = new (std::nothrow) std::int64_t[slots];
            if (pack_kept != nullptr)
                for (std::size_t i = 0; i < slots; ++i) pack_kept[i] = -1;
        }
        if (idle_since == nullptr && IdleEnabled()) {
            auto* since = new (std::nothrow) std::uint32_t[slots]();
            auto* touched = new (std::nothrow) std::atomic<std::uint32_t>[slots]();
            auto* times = new (std::nothrow) std::atomic<std::uint8_t>[slots]();
            if (since != nullptr && touched != nullptr && times != nullptr) {
                touch_times = times;
                touch_since = touched;
                idle_since = since;
            }
        }
        if (pack_raw == nullptr) pack_raw = new (std::nothrow) std::uint8_t[slots]();
        if (swap_absent == nullptr) swap_absent = new (std::nothrow) std::uint8_t[slots]();
        if (swap_units == nullptr) swap_units = new (std::nothrow) std::uint32_t[slots * SwapUnits]();
        if (swap_rewritten == nullptr) swap_rewritten = new (std::nothrow) std::atomic<std::uint8_t>[slots]();
        if (rewrite_noted == nullptr) rewrite_noted = new (std::nothrow) std::atomic<std::uint8_t>[slots]();
        if (swap_age_class == nullptr) swap_age_class = new (std::nothrow) std::uint8_t[slots]();
#ifdef PS5_NATIVE
        // Slots in units ("Units"): their tables, the slabs' address space and zstd's contexts.
        if (UnitsWanted()) {
            if (unit_slots == nullptr) unit_slots = new (std::nothrow) UnitSlot[slots]();
            if (unit_bytes == nullptr) unit_bytes = new (std::nothrow) std::uint16_t[slots * SwapUnits]();
            if (unit_poor == nullptr) unit_poor = new (std::nothrow) std::uint8_t[slots]();
            if (unit_scratch == nullptr) unit_scratch = new (std::nothrow) std::uint8_t[SparseSlot];
            if (unit_stage == nullptr) unit_stage = new (std::nothrow) std::uint8_t[SparseSlot];
            if (unit_late == nullptr && UnitMemoPack()) unit_late = new (std::nothrow) std::uint8_t[UnitPackMax];
            (void)UnitZstdStart();
            (void)SlabStart();
        }
        // (EDEN_SWAP_MEMO: 8 bytes a unit and 16 a slot, only with the switch. Without them there
        // is no memo, and every unit is worked out each time. EDEN_SWAP_MEMO_SLOT: also where
        // slots do not go in units.)
        if (UnitMemoMode() != 0 && unit_memo == nullptr && (UnitsWanted() || UnitMemoSlot())) {
            auto* const values = new (std::nothrow) std::uint64_t[slots * SwapUnits]();
            auto* const memos = values != nullptr ? new (std::nothrow) UnitMemo[slots]() : nullptr;
            if (memos != nullptr) {
                unit_memo_values = values;
                unit_memo_slots = slots;
                unit_memo = memos;
            } else {
                delete[] values;
            }
        }
#endif
        packed_slots.store(table, std::memory_order_release);
        pack_times.assign(slots, 0);
        recover_order.reserve(slots);
        pack_scratch.resize(static_cast<std::size_t>(LZ4_compressBound(static_cast<int>(SparseSlot))));
    }
    // (EDEN_SWAP_UNIT_MAP: 136 bytes a slot, only with the switch. A slot's units then go out from
    // the store's slots while no guest write reaches them.) The memory is asked for again on each
    // pass while it is not there: the heap may have room now, and every unit is worked out (as
    // with the switch off) until the map is. The maps are filled before the pointer is published,
    // and the release store (with UnitMapFor's acquire load) keeps that order for another thread.
    // A pass whose range has more slots than the table holds publishes a larger table; the maps of
    // the smaller one start over, and this pass works those units out once.
    if (swap_unit_map_on && UnitsWanted()) {
        UnitMapTable* const current = unit_map.load(std::memory_order_relaxed);
        if (current == nullptr || slots > current->slots) {
            if (!UnitMapMake(slots)) {
                static std::atomic<bool> noted{false};
                if (!noted.exchange(true, std::memory_order_relaxed))
                    Note("EDEN_SWAP_UNIT_MAP the map's memory was not to be had: every unit is worked out\n");
            }
        }
        // (EDEN_SWAP_UNIT_MAP) A table a later one replaced may go now: no reader holds it, or the
        // count keeps it for the next pass. A table is never freed while a reader is counted.
        UnitMapReclaim();
    }
    if (pack_refused.load(std::memory_order_relaxed) || !PoolShortForPacking()) return;
    // Device memory nothing is bound to goes back before any guest memory is packed.
    if (&eden_radv_private_radv_ps5_eden_trim != nullptr) (void)eden_radv_private_radv_ps5_eden_trim(std::uint64_t{512} << 20);
    // The pool is short: the swap store is opened (and what its storage has free looked at again).
    if (IdleEnabled() && idle_since != nullptr && SwapStart()) SwapRoom();
    // (EDEN_SWAP_INDEX_BATCH: one index.bin write for every slot this pass appends, before the
    // pass lets pack_mutex go. EDEN_SWAP_DATA_BATCH: one store.bin write for their bytes.)
    SwapIndexBatch index_batch;
    SwapDataBatch data_batch;
    // The longest idle first; without Idle slots the coldest, each needing ColdSeconds << (times packed) unwritten.
    // (EDEN_SWAP_VICTIM: the slots the store holds first, then that order, then the least woken.)
    const bool idle_mode = IdleEnabled() && idle_since != nullptr;
    const std::uint32_t now = ColdNow();
    std::vector<std::size_t>& ready = pack_ready;
    ready.clear();
    for (const std::size_t slot : candidates)
        if (idle_mode || now - cold_since[slot] >= (ColdSeconds << std::min<unsigned>(pack_times[slot], 4))) ready.push_back(slot);
    if (swap_victim_on) {
        std::sort(ready.begin(), ready.end(), [idle_mode](std::size_t a, std::size_t b) {
            const bool hit_a = InSwap(a), hit_b = InSwap(b);
            if (hit_a != hit_b) return hit_a;
            if (idle_mode && idle_since[a] != idle_since[b]) return idle_since[a] < idle_since[b];
            if (!idle_mode && cold_since[a] != cold_since[b]) return cold_since[a] < cold_since[b];
            return Woken(a) < Woken(b);
        });
    } else if (idle_mode) std::sort(ready.begin(), ready.end(), [](std::size_t a, std::size_t b) { return idle_since[a] < idle_since[b]; });
    else std::sort(ready.begin(), ready.end(), [](std::size_t a, std::size_t b) { return cold_since[a] < cold_since[b]; });
    // Into the packed store. What will not pack is left to the requests for memory (RecoverMemory),
    // which send it to the swap store when an allocation has failed.
    //
    // PS5_Lichii's pass sends it there itself, before any allocation fails (EDEN_SWAP_PASS=2 does
    // that here: slots never written again after a while unwritten with writes, inside the budget's
    // part that is not kept for failed allocations, the others only where the store has their bytes).
    // Its units are 64 KiB and what a touch brings back is one of them. Here a touch brings back 2 MiB,
    // and Mario Kart World writes most of its memory again within minutes: of 824 slots the pass
    // wrote in a 22-minute session the game had written 711 again, the budget was spent on them
    // (1.9 GiB), and the load that then needed memory got none and ended the session; so did the
    // next session, after 29 minutes. Ocarina of Time's memory stays as it is: of the 501 MiB one
    // session wrote there, the next found 480 again.
    // EDEN_SWAP_PASS=1: the pass sends only what costs no write, slots whose bytes the store holds.
    static const std::size_t pass_swaps = EnvOr("EDEN_SWAP_PASS", 0);
    std::size_t done = 0;
    bool dry = false; // the budget or the store's room said no in this pass
    for (const std::size_t slot : ready) {
        if (done >= PackPerPass) break;
        if (pack_times[slot] < 255) ++pack_times[slot];
        swap_refused = false;
        const Swap swap = pass_swaps == 0 ? Swap::No : pass_swaps >= 2 && Rewritten(slot) == 0 && !dry ? Swap::Yes : Swap::Reuse;
        const bool hit = InSwap(slot);
        if (PackSlot(range, slot, swap)) {
            ++done;
            cold_since[slot] = now;
            (hit ? swap_hit_victims : swap_cold_victims).fetch_add(1, std::memory_order_relaxed);
        }
        dry = dry || swap_refused;
    }
#ifdef PS5_NATIVE
    // Slots in units: units still idle go, and those left alone for their time lose their access.
    swap_refused = false;
    (void)UnitSweep(range, now, IdleSeconds(), true, pass_swaps >= 2 && !dry ? SwapWrites::Budget : SwapWrites::None, 0);
#endif
    static const bool pass_log = EnvOr("EDEN_SWAP_LOG", 0) != 0;
    if (pass_log) {
        char line[240];
        const int length = std::snprintf(line, sizeof(line),
            "EDEN_SWAP_PASS free=%zuMiB packed=%zu store=%lluMiB written=%lluMiB found=%lluMiB tokens=%lldMiB\n",
            PoolFreePieces() >> 20, done, (unsigned long long)(std::uint64_t{swap_count} * SwapUnit >> 20),
            (unsigned long long)(swap_written.load(std::memory_order_relaxed) >> 20),
            (unsigned long long)(swap_found.load(std::memory_order_relaxed) * SwapUnit >> 20), (long long)(swap_tokens >> 20));
        if (length > 0) Report(line);
    }
}

void ScanPass(SparseRange& range) noexcept {
    const auto start = std::chrono::steady_clock::now();
    // (EDEN_SWAP_UNIT_MAP) The reader that left a replaced table last only marks the reclaim as
    // due: a fault handler may be that reader, and a signal handler must not free memory. This
    // pass runs every 20 s whether or not packing is on, so a due table never waits for a pack.
    // The reclaim takes the retired list's lock alone: no pack_mutex is asked for here.
    if (unit_map_reclaim_due.load(std::memory_order_seq_cst)) UnitMapReclaim();
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    std::vector<std::pair<std::uint64_t, std::size_t>> samples;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        if (SlotState(range, slot) != SlotOwn) continue;
        const std::uintptr_t at = SlotAddress(range, slot);
        if (AllZero(at)) { // a read without the lock: only a hint, checked again fenced
            if (ScanZero(range, slot)) counters.returns_scan.fetch_add(1, std::memory_order_relaxed);
        } else if (fine_requested.load(std::memory_order_relaxed) && ScanFine(range, slot)) {
            // now Fine
        } else if (dedup_requested.load(std::memory_order_relaxed)) {
            samples.emplace_back(SampleHash(at), slot);
        }
    }
    std::sort(samples.begin(), samples.end());
    for (std::size_t i = 0; i < samples.size();) {
        std::size_t j = i + 1;
        while (j < samples.size() && samples[j].first == samples[i].first) ++j;
        if (j - i > 1) {
            std::vector<std::pair<std::uint64_t, std::size_t>> full;
            for (std::size_t k = i; k < j; ++k)
                full.emplace_back(FullHash(SlotAddress(range, samples[k].second), SparseSlot), samples[k].second);
            std::sort(full.begin(), full.end());
            for (std::size_t a = 0; a < full.size();) {
                std::size_t b = a + 1;
                while (b < full.size() && full[b].first == full[a].first) {
                    (void)ScanShare(range, full[a].second, full[b].second);
                    ++b;
                }
                a = b;
            }
        }
        i = j;
    }
    if (ColdReport() || PackEnabled()) ColdPass(range, slots);
    counters.passes.fetch_add(1, std::memory_order_relaxed);
    counters.scan_ns.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count()), std::memory_order_relaxed);
}

void ServiceReport(SparseRange& range, const char* when) noexcept {
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    std::size_t own = 0, shared = 0, fine = 0, fine_kept = 0, idle = 0, clean = 0, packed = 0, swapped_out = 0;
    std::size_t in_units = 0, units_here = 0, units_idle = 0;
    std::size_t kinds[4] = {}; // slots that hold data, by how often they were written again (swap_rewritten)
    PackedSlot* const packed_table = packed_slots.load(std::memory_order_acquire);
    for (std::size_t slot = 0; slot < slots; ++slot) {
        const auto state = SlotState(range, slot);
        if (&range == guest_range.load(std::memory_order_acquire) &&
            (state == SlotOwn || state == SlotIdle || state == SlotClean || state == SlotPacked))
            ++kinds[std::min<unsigned>(Rewritten(slot), 3)];
        own += state == SlotOwn || state == SlotIdle || state == SlotClean; // a block of its own, as Own
        idle += state == SlotIdle;
        clean += state == SlotClean;
        packed += state == SlotPacked;
        swapped_out += state == SlotPacked && packed_table != nullptr && packed_table[slot].swap != 0;
        if (state == SlotPacked && packed_table != nullptr && packed_table[slot].units && unit_slots != nullptr) {
            ++in_units;
            units_here += static_cast<std::size_t>(__builtin_popcount(unit_slots[slot].here));
            units_idle += static_cast<std::size_t>(__builtin_popcount(unit_slots[slot].idle));
        }
        shared += state == SlotShared;
        if (state == SlotFine) {
            ++fine;
            fine_kept += FineKept(range, slot);
        }
    }
    char line[640];
    const int length = std::snprintf(line, sizeof(line),
        "EDEN_CRAM %s held=%zuMiB own=%zu shared=%zu zero=%zu faults=%llu promotions=%llu copies=%llu waits=%llu "
        "returns_clear=%llu returns_free=%llu returns_scan=%llu dedup=%llu reserve_used=%llu failures=%llu "
        "passes=%llu scan_ms=%llu fine=%zu fine_held=%zuMiB fined=%llu unfined=%llu fine_failures=%llu "
        "reserve=%zuMiB host_transferred=%lluMiB freed_parts=%llu freed_parts_cleared=%lluMiB\n",
        when, guest_committed.load(std::memory_order_relaxed) >> 20, own, shared, slots - own - shared - fine - packed,
        (unsigned long long)counters.faults.load(), (unsigned long long)counters.promotions.load(),
        (unsigned long long)counters.copies.load(), (unsigned long long)counters.waits.load(),
        (unsigned long long)counters.returns_clear.load(), (unsigned long long)counters.returns_free.load(),
        (unsigned long long)counters.returns_scan.load(), (unsigned long long)counters.dedup.load(),
        (unsigned long long)counters.reserve_used.load(), (unsigned long long)counters.failures.load(),
        (unsigned long long)counters.passes.load(), (unsigned long long)(counters.scan_ns.load() / 1000000),
        fine, fine_kept * FinePage >> 20, (unsigned long long)counters.fined.load(),
        (unsigned long long)counters.unfined.load(), (unsigned long long)counters.fine_failures.load(),
        reserve_count.load(std::memory_order_relaxed) * (SparseSlot >> 20),
        (unsigned long long)counters.host_reserve_used.load() * (SparseSlot >> 20),
        (unsigned long long)freed_part_calls.load(), (unsigned long long)(freed_part_bytes.load() >> 20));
    if (length > 0) Report(line);
    // Who wrote the slots that were promoted: the largest places (offsets in the app's image).
    struct Top { const WriterSite* site; std::uint64_t count; } top[10]{};
    for (const WriterSite& site : writer_sites) {
        const std::uint64_t count = site.count.load(std::memory_order_relaxed);
        if (site.key.load(std::memory_order_relaxed) == 0 || count <= top[9].count) continue;
        std::size_t place = 9;
        while (place > 0 && top[place - 1].count < count) {
            top[place] = top[place - 1];
            --place;
        }
        top[place] = {&site, count};
    }
    char writers[640];
    int used = std::snprintf(writers, sizeof(writers),
                             "EDEN_CRAM_WRITERS promotions by code of the app %llu, by other code %llu\n",
                             (unsigned long long)promotions_in_app_code.load(), (unsigned long long)promotions_elsewhere.load());
    if (used > 0) Report(writers);
    for (const Top& entry : top) {
        if (entry.count == 0) break;
        int length = std::snprintf(writers, sizeof(writers), "EDEN_CRAM_WRITER %llu:", (unsigned long long)entry.count);
        for (const std::uintptr_t pc : entry.site->pcs) {
            if (length > 0 && static_cast<std::size_t>(length) < sizeof(writers) - 24)
                length += std::snprintf(writers + length, sizeof(writers) - length, " %llx",
                                        (unsigned long long)(pc != 0 ? pc - 0x400000ull : 0));
        }
        if (length > 0 && static_cast<std::size_t>(length) < sizeof(writers) - 2) {
            writers[length++] = '\n';
            writers[length] = 0;
            Report(writers);
        }
    }
    if (PackEnabled()) {
        char pack_line[400];
        const int pack_length = std::snprintf(pack_line, sizeof(pack_line),
            "EDEN_CRAM_PACK %s packed=%lluMiB stored=%lluMiB store_held=%lluMiB store_moved=%lluMiB packs=%llu unpacks=%llu skips=%llu unpack_keep=%lluMiB"
            " kept_compared=%llu kept_differed=%llu zero_block_dirty=%llu gpu_skips=%llu gpu_marked=%llu\n", when,
            (unsigned long long)(packed_count.load(std::memory_order_relaxed) * (SparseSlot >> 20)),
            (unsigned long long)(packed_bytes.load(std::memory_order_relaxed) >> 20),
            (unsigned long long)(store_held.load(std::memory_order_relaxed) >> 20),
            (unsigned long long)(StoreMoved() >> 20),
            (unsigned long long)packs.load(std::memory_order_relaxed), (unsigned long long)unpacks.load(std::memory_order_relaxed),
            (unsigned long long)pack_skips.load(std::memory_order_relaxed), (unsigned long long)(unpack_keep_count.load(std::memory_order_relaxed) * 2),
            (unsigned long long)pack_keep_compared.load(std::memory_order_relaxed),
            (unsigned long long)pack_keep_differed.load(std::memory_order_relaxed),
            (unsigned long long)zero_block_dirty.load(std::memory_order_relaxed),
            (unsigned long long)pack_gpu_skips.load(std::memory_order_relaxed),
            (unsigned long long)pack_gpu_marked.load(std::memory_order_relaxed));
        if (pack_length > 0) Report(pack_line);
        ReportUnpackers();
        // The swap store and the Idle slots. written: what this session added to the store (what
        // wears the storage); found: what went there without a write, its bytes being there already.
        const std::uint64_t reads = swap_reads.load(std::memory_order_relaxed);
        const std::uint64_t written = swap_written.load(std::memory_order_relaxed);
        const std::uint64_t writes = written / SwapUnit;
        char swap_line[2048];
        const int swap_length = std::snprintf(swap_line, sizeof(swap_line),
            "EDEN_SWAP %s on=%d (%s) store=%lluMiB out=%zuMiB clean=%zuMiB written=%lluMiB found=%lluMiB zeroes=%lluMiB "
            "write_ms=%llu writes=%llu reused=%llu dirtied=%llu reads=%llu read_avg_us=%llu read_max_us=%llu denied_rate=%llu full=%llu "
            "absent=%llu idle_now=%zuMiB idled=%llu woken=%llu kept_free=%lluMiB/%llu last_resort=%llu late_reads=%llu/%llu\n",
            when, swap_state.load(std::memory_order_relaxed) == 1 ? 1 : 0,
            swap_state.load(std::memory_order_relaxed) == 1 ? "ok"
                                                            : swap_off_why.load(std::memory_order_acquire),
            (unsigned long long)(std::uint64_t{swap_count} * SwapUnit >> 20), swapped_out * (SparseSlot >> 20),
            clean * (SparseSlot >> 20), (unsigned long long)(written >> 20),
            (unsigned long long)(swap_found.load(std::memory_order_relaxed) * SwapUnit >> 20),
            (unsigned long long)(swap_zero_units.load(std::memory_order_relaxed) * SwapUnit >> 20),
            (unsigned long long)(swap_write_ns.load(std::memory_order_relaxed) / 1000000),
            (unsigned long long)swap_appends.load(std::memory_order_relaxed),
            (unsigned long long)swap_reused.load(std::memory_order_relaxed),
            (unsigned long long)swap_dirtied.load(std::memory_order_relaxed), (unsigned long long)reads,
            (unsigned long long)(reads ? swap_read_ns.load(std::memory_order_relaxed) / reads / 1000 : 0),
            (unsigned long long)(swap_read_max_ns.load(std::memory_order_relaxed) / 1000),
            (unsigned long long)swap_denied_rate.load(std::memory_order_relaxed),
            (unsigned long long)swap_full.load(std::memory_order_relaxed),
            (unsigned long long)swap_missed.load(std::memory_order_relaxed), idle * (SparseSlot >> 20),
            (unsigned long long)idled.load(std::memory_order_relaxed), (unsigned long long)idle_woken.load(std::memory_order_relaxed),
            (unsigned long long)(keeper_bytes.load(std::memory_order_relaxed) >> 20),
            (unsigned long long)keeper_calls.load(std::memory_order_relaxed),
            (unsigned long long)swap_last_resort.load(std::memory_order_relaxed),
            (unsigned long long)clean_late_reads.load(std::memory_order_relaxed),
            (unsigned long long)clean_refaults.load(std::memory_order_relaxed));
        if (swap_length > 0 && swap_hit_report_on && static_cast<std::size_t>(swap_length) < sizeof(swap_line) - 64) {
            // (Read under pack_mutex, where the store path moves found and hashed units together. The
            // fields go in front of the line's newline.)
            std::uint64_t found_now = 0, hashed_now = 0, held_now = 0, carried_now = 0;
            {
                const std::lock_guard snapshot{pack_mutex};
                found_now = swap_found.load(std::memory_order_relaxed);
                hashed_now = swap_hashed_units.load(std::memory_order_relaxed);
                held_now = swap_count;
                carried_now = swap_carried;
            }
            const unsigned long long hit_pct = hashed_now ? found_now * 100 / hashed_now : 0;
            const unsigned long long growth_mib = held_now > carried_now ? (held_now - carried_now) * SwapUnit >> 20 : 0;
            swap_line[swap_length - 1] = ' ';
            std::snprintf(swap_line + swap_length, sizeof(swap_line) - swap_length,
                          "hash_hit_pct=%llu store_growth_mib=%llu\n", hit_pct, growth_mib);
        }
        if (swap_length > 0) Report(swap_line);
        // The per-game refusal (EDEN_NX2_PORT_PERF_COMMON=1, the #3166 port, ticket #55): a line
        // of its own, so the EDEN_SWAP line above keeps exactly the base fields. It appears only
        // when this game's Swap file is off while the store may still be on for the run.
        if (swap_length > 0 && SwapSessionGateOn() && !swap_session_allowed.load(std::memory_order_acquire)) {
            Report("EDEN_SWAP_SESSION off=1 reason=Swap file\n");
        }
        // EDEN_SWAP_LAST_HIT: the session whose number the markers carry, how many store slots hold
        // one, and how many markers this session wrote. tools/check-swap-time.py reads this line and
        // the marker file next to index.bin: a marker ahead of the session, or a marker file shorter
        // than the index, is a defect.
        if (swap_length > 0 && swap_last_hit_on && swap_hits_fd >= 0 && std::strcmp(when, "now") == 0) {
            std::uint64_t marked = 0;
            for (std::uint32_t slot = 0; slot < swap_count; ++slot) marked += swap_hits[slot] != 0;
            const int hit_length = std::snprintf(swap_line, sizeof(swap_line),
                "EDEN_SWAP_LAST_HIT now session=%u markers=%llu writes=%llu\n", swap_session,
                (unsigned long long)marked, (unsigned long long)swap_last_hit_writes.load(std::memory_order_relaxed));
            if (hit_length > 0) Report(swap_line);
        }
        // With EDEN_SWAP_TIMERS: where the swap's time went and why each keeper call ended. One line
        // for each `EDEN_SWAP now`, next to it. The four stages are the total; the pack_mutex wait is
        // reported on its own.
        if (swap_length > 0 && SwapTimersOn() && std::strcmp(when, "now") == 0) {
            const std::uint64_t data_ms = swap_data_write_ns.load(std::memory_order_relaxed) / 1000000;
            const std::uint64_t index_ms = swap_index_write_ns.load(std::memory_order_relaxed) / 1000000;
            const std::uint64_t compress_ms = swap_compress_hash_ns.load(std::memory_order_relaxed) / 1000000;
            const std::uint64_t compare_ms = swap_compare_read_ns.load(std::memory_order_relaxed) / 1000000;
            const std::uint64_t total_ms = data_ms + index_ms + compress_ms + compare_ms;
            // The byte counters are read under pack_mutex, where the store path moves them together.
            std::uint64_t hashed_units = 0, found_units = 0, appended_units = 0, zeroed_units = 0;
            {
                const std::lock_guard snapshot{pack_mutex};
                hashed_units = swap_hashed_units.load(std::memory_order_relaxed);
                found_units = swap_found.load(std::memory_order_relaxed);
                appended_units = swap_appended.load(std::memory_order_relaxed);
                zeroed_units = swap_zero_units.load(std::memory_order_relaxed);
            }
            const std::uint64_t line_ns = SwapNow();
            const std::uint64_t interval_ns =
                std::max<std::uint64_t>(line_ns - swap_time_line_ns.exchange(line_ns, std::memory_order_relaxed), 1);
            std::uint64_t refused_since = swap_refused_since_ns.load(std::memory_order_relaxed);
            if (refused_since != 0 &&
                swap_refused_since_ns.compare_exchange_strong(refused_since, line_ns, std::memory_order_relaxed))
                swap_denied_wait_ns.fetch_add(line_ns - refused_since, std::memory_order_relaxed);
            const std::uint64_t refusals = swap_denied_interval.exchange(0, std::memory_order_relaxed);
            const std::uint64_t denied_per_second = refusals * 1000000000ull / interval_ns;
            const std::uint64_t denied_bytes_now = swap_denied_bytes.exchange(0, std::memory_order_relaxed);
            const std::uint64_t denied_wait_ms = swap_denied_wait_ns.exchange(0, std::memory_order_relaxed) / 1000000;
            const std::uint64_t frame_pack_ms = swap_frame_pack_wait_max_ns.exchange(0, std::memory_order_relaxed) / 1000000;
            const std::uint64_t frame_fault_ms = swap_frame_fault_read_max_ns.exchange(0, std::memory_order_relaxed) / 1000000;
            const std::uint64_t frame_alloc_ms = swap_frame_alloc_wait_max_ns.exchange(0, std::memory_order_relaxed) / 1000000;
            const std::uint64_t hit_victims = swap_hit_victims.exchange(0, std::memory_order_relaxed);
            const std::uint64_t cold_victims = swap_cold_victims.exchange(0, std::memory_order_relaxed);
            const std::uint64_t fsync_count = swap_fsyncs.exchange(0, std::memory_order_relaxed);
            const std::uint64_t write_count = swap_write_calls.exchange(0, std::memory_order_relaxed);
            const int time_length = std::snprintf(swap_line, sizeof(swap_line),
                "EDEN_SWAP_TIME %s data_write_ms=%llu data_writes=%llu index_write_ms=%llu index_writes=%llu "
                "compress_hash_ms=%llu compress_hashes=%llu compare_read_ms=%llu compare_reads=%llu total_ms=%llu "
                "end_target=%llu end_budget=%llu end_waiter=%llu end_room=%llu end_none_idle=%llu pack_wait_max_us=%llu "
                "end_yield=%llu hash_ms=%llu hashes=%llu resolve_hits=%llu resolve_absent=%llu "
                "data_slots=%llu data_slots_failed=%llu queue_waits=%llu queue_wait_ms=%llu queue_wait_max_us=%llu "
                "memo_compress_skips=%llu memo_hash_skips=%llu memo_find_skips=%llu memo_stale=%llu "
                "memo_pack_defers=%llu memo_pack_late=%llu "
                "recover_deadline_cuts=%llu recover_lock_cuts=%llu recover_try_timeouts=%llu "
                "pack_hold_max_us=%llu pack_hold_p99_us=%llu "
                "plan_slots=%llu plan_hit_units=%llu plan_new_units=%llu "
                "hash_bytes=%llu found_bytes=%llu append_bytes=%llu zero_bytes=%llu fsyncs=%llu write_calls=%llu "
                "frame_pack_wait_ms=%llu frame_fault_read_ms=%llu frame_alloc_wait_ms=%llu "
                "denied_rate=%llu denied_bytes=%llu denied_wait_ms=%llu second_hash_skips=%llu "
                "hit_victims=%llu cold_victims=%llu unit_map_reused=%llu unit_map_written=%llu unit_map_on=%d"
                " unit_map_stale=%llu\n",
                when, (unsigned long long)data_ms,
                (unsigned long long)swap_data_writes.load(std::memory_order_relaxed), (unsigned long long)index_ms,
                (unsigned long long)swap_index_writes.load(std::memory_order_relaxed), (unsigned long long)compress_ms,
                (unsigned long long)swap_compress_hashes.load(std::memory_order_relaxed), (unsigned long long)compare_ms,
                (unsigned long long)swap_compare_reads.load(std::memory_order_relaxed), (unsigned long long)total_ms,
                (unsigned long long)keeper_end_target.load(std::memory_order_relaxed),
                (unsigned long long)keeper_end_budget.load(std::memory_order_relaxed),
                (unsigned long long)keeper_end_waiter.load(std::memory_order_relaxed),
                (unsigned long long)keeper_end_room.load(std::memory_order_relaxed),
                (unsigned long long)keeper_end_none_idle.load(std::memory_order_relaxed),
                (unsigned long long)(pack_wait_max_ns.load(std::memory_order_relaxed) / 1000),
                (unsigned long long)keeper_end_yield.load(std::memory_order_relaxed),
                (unsigned long long)(swap_hash_stage_ns.load(std::memory_order_relaxed) / 1000000),
                (unsigned long long)swap_hash_stage_count.load(std::memory_order_relaxed),
                (unsigned long long)swap_resolve_hits.load(std::memory_order_relaxed),
                (unsigned long long)swap_resolve_absent.load(std::memory_order_relaxed),
                (unsigned long long)swap_data_slots_written.load(std::memory_order_relaxed),
                (unsigned long long)swap_data_slots_failed.load(std::memory_order_relaxed),
                (unsigned long long)swap_queue_waits.load(std::memory_order_relaxed),
                (unsigned long long)(swap_queue_wait_ns.load(std::memory_order_relaxed) / 1000000),
                (unsigned long long)(swap_queue_wait_max_ns.load(std::memory_order_relaxed) / 1000),
                (unsigned long long)swap_memo_compress_skips.load(std::memory_order_relaxed),
                (unsigned long long)swap_memo_hash_skips.load(std::memory_order_relaxed),
                (unsigned long long)swap_memo_find_skips.load(std::memory_order_relaxed),
                (unsigned long long)swap_memo_stale.load(std::memory_order_relaxed),
                (unsigned long long)swap_memo_pack_defers.load(std::memory_order_relaxed),
                (unsigned long long)swap_memo_pack_late.load(std::memory_order_relaxed),
                (unsigned long long)recover_deadline_cuts.load(std::memory_order_relaxed),
                (unsigned long long)recover_lock_cuts.load(std::memory_order_relaxed),
                (unsigned long long)recover_try_timeouts.load(std::memory_order_relaxed),
                (unsigned long long)(pack_hold_max_ns.load(std::memory_order_relaxed) / 1000),
                (unsigned long long)PackHoldP99Us(),
                (unsigned long long)swap_plan_slots.load(std::memory_order_relaxed),
                (unsigned long long)swap_plan_hits.load(std::memory_order_relaxed),
                (unsigned long long)swap_plan_new_units.load(std::memory_order_relaxed),
                (unsigned long long)(hashed_units * SwapUnit), (unsigned long long)(found_units * SwapUnit),
                (unsigned long long)(appended_units * SwapUnit), (unsigned long long)(zeroed_units * SwapUnit),
                (unsigned long long)fsync_count, (unsigned long long)write_count,
                (unsigned long long)frame_pack_ms, (unsigned long long)frame_fault_ms, (unsigned long long)frame_alloc_ms,
                (unsigned long long)denied_per_second, (unsigned long long)denied_bytes_now,
                (unsigned long long)denied_wait_ms,
                (unsigned long long)swap_second_hash_skips.load(std::memory_order_relaxed),
                (unsigned long long)hit_victims, (unsigned long long)cold_victims,
                (unsigned long long)swap_map_reused.load(std::memory_order_relaxed),
                (unsigned long long)swap_map_written.load(std::memory_order_relaxed),
                swap_unit_map_on ? 1 : 0,
                (unsigned long long)swap_map_stale.load());
            if (time_length > 0) Report(swap_line);
        }
#ifdef PS5_NATIVE
        // Slots in units: how many, what their units hold in memory (and how much of it without
        // access), what the slabs hold for them, and what became of units so far.
        const std::uint64_t backs = unit_backs.load(std::memory_order_relaxed);
        const int unit_length = std::snprintf(swap_line, sizeof(swap_line),
            "EDEN_UNITS %s on=%d slots=%zu here=%zuMiB idle=%zuMiB slabs=%zuMiB made=%llu packed=%llu stayed=%llu "
            "backs=%llu back_avg_us=%llu zero_reads=%llu woken=%llu evicted=%llu moved=%llu whole=%llu\n",
            when, UnitsReady() ? 1 : 0, in_units, units_here * SwapUnit >> 20, units_idle * SwapUnit >> 20,
            slab_held.load(std::memory_order_relaxed) >> 20, (unsigned long long)unit_slots_made.load(std::memory_order_relaxed),
            (unsigned long long)unit_packed.load(std::memory_order_relaxed),
            (unsigned long long)unit_stayed.load(std::memory_order_relaxed), (unsigned long long)backs,
            (unsigned long long)(backs ? unit_back_ns.load(std::memory_order_relaxed) / backs / 1000 : 0),
            (unsigned long long)unit_zero_reads.load(std::memory_order_relaxed),
            (unsigned long long)unit_woken.load(std::memory_order_relaxed),
            (unsigned long long)unit_evicted.load(std::memory_order_relaxed),
            (unsigned long long)unit_moved.load(std::memory_order_relaxed),
            (unsigned long long)unit_whole.load(std::memory_order_relaxed));
        if (unit_length > 0) Report(swap_line);
#endif
        // Slots written by how long they had been unwritten (under 30 s, 60 s, 2, 5, 10 min, more)
        // and by how often they had been written again before (never, once, twice, more), with how
        // many of each a later write dropped; and the slots that hold data now, by the same count.
        const int ages_length = std::snprintf(swap_line, sizeof(swap_line),
            "EDEN_SWAP_AGES %s written=%u/%u/%u/%u/%u/%u dropped=%u/%u/%u/%u/%u/%u by_rewrites=%u/%u/%u/%u "
            "dropped=%u/%u/%u/%u slots=%zu/%zu/%zu/%zu\n", when,
            swap_age_written[0].load(), swap_age_written[1].load(), swap_age_written[2].load(), swap_age_written[3].load(),
            swap_age_written[4].load(), swap_age_written[5].load(), swap_age_dropped[0].load(), swap_age_dropped[1].load(),
            swap_age_dropped[2].load(), swap_age_dropped[3].load(), swap_age_dropped[4].load(), swap_age_dropped[5].load(),
            swap_kind_written[0].load(), swap_kind_written[1].load(), swap_kind_written[2].load(), swap_kind_written[3].load(),
            swap_kind_dropped[0].load(), swap_kind_dropped[1].load(), swap_kind_dropped[2].load(), swap_kind_dropped[3].load(),
            kinds[0], kinds[1], kinds[2], kinds[3]);
        if (ages_length > 0 && (writes != 0 || kinds[1] + kinds[2] + kinds[3] != 0)) Report(swap_line);
    }
}

// What finer slots would give: 16 KiB pages of the Own slots that hold only zeroes, and those that
// repeat another page (by a full hash). Read once, when the session ends.
void MeasureFinePages(SparseRange& range) noexcept {
    constexpr std::size_t Fine = 16384;
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    std::vector<std::uint64_t> hashes;
    std::size_t pages = 0, zero = 0;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        if (SlotState(range, slot) != SlotOwn) continue;
        for (std::size_t offset = 0; offset < SparseSlot; offset += Fine) {
            const std::uintptr_t at = SlotAddress(range, slot) + offset;
            ++pages;
            const auto* word = reinterpret_cast<const volatile std::uint64_t*>(at);
            bool is_zero = true;
            for (std::size_t i = 0; i < Fine / 8 && is_zero; ++i) is_zero = word[i] == 0;
            if (is_zero) ++zero;
            else hashes.push_back(FullHash(at, Fine));
        }
    }
    std::sort(hashes.begin(), hashes.end());
    std::size_t repeats = 0;
    for (std::size_t i = 1; i < hashes.size(); ++i) repeats += hashes[i] == hashes[i - 1];
    char line[192];
    const int length = std::snprintf(line, sizeof(line),
        "EDEN_CRAM_FINE pages16k=%zu zero=%zu (%zuMiB) repeats=%zu (%zuMiB)\n", pages, zero, zero * Fine >> 20, repeats,
        repeats * Fine >> 20);
    if (length > 0) Report(line);
}

// EDEN_CRAM_SCAN_OFF=1 stops only the scanner thread's pass (ScanPass); the guest memory service
// stays on and answers faults. Read once at start; off unless it is 1.
bool ScannerOff() noexcept {
    static const bool off = [] {
        const char* value = std::getenv("EDEN_CRAM_SCAN_OFF");
        return value != nullptr && value[0] == '1' && value[1] == '\0';
    }();
    return off;
}

void ScannerLoop(SparseRange* range) {
    auto next_report = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::unique_lock lock{scanner_mutex};
    while (!scanner_stop) {
        // Every 20 s; every 5 s while packing has a short pool to answer (the game grows ~10 MiB/s).
        const bool hurry = PackEnabled() && !pack_refused.load(std::memory_order_relaxed) && PoolShortForPacking();
        // While the pool is not short it is looked at every 2 s (one system call), and the pass comes
        // at once when it runs short: a race load takes 1.5 GB within seconds, and the slots nothing
        // touches have to be found (Idle slots) before the memory is asked back.
        const int seconds = !hurry ? 20 : 5;
        for (int waited = 0; waited < seconds && !scanner_stop; waited += 2) {
            scanner_wake.wait_for(lock, std::chrono::seconds(std::min(2, seconds - waited)), [] { return scanner_stop; });
            if (!hurry && !scanner_stop && PackEnabled() && !pack_refused.load(std::memory_order_relaxed) && PoolShortForPacking())
                break;
        }
        if (scanner_stop) break;
        lock.unlock();
        const auto gate = ::Eden::GuestMemory::ResolveScannerGate(
            service_range.load(std::memory_order_acquire) != nullptr,
            scan_requested.load(std::memory_order_relaxed), ScannerOff());
        if (gate.scan_pass) ScanPass(*range);
        if (std::chrono::steady_clock::now() >= next_report) {
            ServiceReport(*range, "now");
            next_report = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        }
        lock.lock();
    }
}

// Once: does a write to a slot that shows the zero block come back here, with its address, and
// resume? A refusal keeps the guest's memory committed when it is handed out, as before.
bool ServiceAvailable() noexcept {
    int state = service_state.load(std::memory_order_acquire);
    if (state != 0) return state == 1;
    const char* step = "ok";
    long long fault_ns = -1;
    void* base = nullptr;
    if (!SparseAvailable()) step = "sparse";
    else if (!InstallServiceSignal()) step = "install";
    else if ((base = NewSparseRange(2 * SparseSlot, false)) == nullptr) step = "reserve";
    if (base != nullptr) {
        SparseRange* range = nullptr;
        {
            const std::lock_guard lock{sparse_mutex};
            range = SparseRangeOf(reinterpret_cast<std::uintptr_t>(base));
        }
        if (range == nullptr || !AddStates(*range)) {
            step = "states";
        } else {
            probe_range.store(range, std::memory_order_release);
            auto* word = reinterpret_cast<volatile std::uint64_t*>(static_cast<std::uint8_t*>(base) + SparseSlot + 64);
            const auto before = counters.faults.load(std::memory_order_relaxed);
            probe_expected.store(reinterpret_cast<std::uintptr_t>(word), std::memory_order_release);
            const auto start = std::chrono::steady_clock::now();
            *word = 0x5a17ed5a17ed5a17ull; // faults once: the slot shows the zero block
            fault_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
            probe_expected.store(0, std::memory_order_release);
            if (*word != 0x5a17ed5a17ed5a17ull) step = "value";
            else if (counters.faults.load(std::memory_order_relaxed) != before + 1) step = "fault-count";
            else if (probe_mismatch.load(std::memory_order_relaxed)) step = "fault-address";
            else if (SlotState(*range, 1) != SlotOwn || SlotState(*range, 0) != SlotZero) step = "state";
            else {
                // Back to the zero block, then written again: a slot comes and goes.
                LockSlot(*range, 1);
                ReturnSlot(*range, 1);
                UnlockSlot(*range, 1, SlotZero);
                if (*word != 0) step = "return";
                else {
                    *word = 7;
                    if (*word != 7 || SlotState(*range, 1) != SlotOwn) step = "again";
                }
            }
            if (std::strcmp(step, "ok") == 0) {
                // Fenced and unfenced: read while fenced, written after.
                const std::uintptr_t at = SlotAddress(*range, 1);
                Fence(at);
                if (*word != 7) step = "fence-read";
                Unfence(at);
                *word = 9;
                if (std::strcmp(step, "ok") == 0 && *word != 9) step = "unfence";
            }
            if (std::strcmp(step, "ok") == 0) {
                // Idle: no access until a read wakes it, with its data as it was, writable again.
                LockSlot(*range, 1);
                const bool idle = MakeIdle(*range, 1, 0);
                UnlockSlot(*range, 1, idle ? SlotIdle : SlotOwn);
                const auto before_wake = counters.faults.load(std::memory_order_relaxed);
                if (!idle) step = "idle";
                else if (*word != 9) step = "idle-read";
                else if (SlotState(*range, 1) != SlotOwn || counters.faults.load(std::memory_order_relaxed) != before_wake + 1)
                    step = "idle-wake";
                else {
                    *word = 9; // written again without a fault
                    if (counters.faults.load(std::memory_order_relaxed) != before_wake + 1) step = "idle-write";
                }
            }
            if (std::strcmp(step, "ok") == 0) {
                // Two slots of the same bytes: one block, then copied apart by a write, then the last
                // one takes the block back.
                auto* other = reinterpret_cast<volatile std::uint64_t*>(static_cast<std::uint8_t*>(base) + 64);
                *other = 9;
                const bool shared = ScanShare(*range, 1, 0);
#ifdef PS5_NATIVE
                if (!shared || SlotState(*range, 0) != SlotShared || SlotState(*range, 1) != SlotShared) step = "share";
                else if (*other != 9 || *word != 9) step = "share-read";
                else {
                    *other = 10; // a copy of its own
                    if (*other != 10 || *word != 9 || SlotState(*range, 0) != SlotOwn) step = "share-copy";
                    else {
                        *word = 11; // the last one: the block is its own again
                        if (*word != 11 || *other != 10 || SlotState(*range, 1) != SlotOwn) step = "share-last";
                    }
                }
#else
                if (shared) step = "share-host";
#endif
            }
            if (std::strcmp(step, "ok") == 0) {
                // Slot 1 with one page of data at page 3: Fine (one 16 KiB page kept), read in place,
                // then a write makes it whole again with every byte where it was.
                LockSlot(*range, 1);
                if (SlotState(*range, 1) != SlotZero) ReturnSlot(*range, 1);
                UnlockSlot(*range, 1, SlotZero);
                auto* page3 = reinterpret_cast<volatile std::uint64_t*>(static_cast<std::uint8_t*>(base) + SparseSlot + 3 * FinePage + 8);
                *page3 = 0x0f1e2d3c4b5a6978ull;
                const auto held = guest_committed.load(std::memory_order_relaxed);
                if (!ScanFine(*range, 1) || SlotState(*range, 1) != SlotFine) step = "fine";
                else if (*page3 != 0x0f1e2d3c4b5a6978ull || *word != 0) step = "fine-read";
                else if (held - guest_committed.load(std::memory_order_relaxed) != SparseSlot - FinePage) step = "fine-held";
                else {
                    *word = 13; // page 0: the slot is whole again
                    if (*word != 13 || *page3 != 0x0f1e2d3c4b5a6978ull || SlotState(*range, 1) != SlotOwn ||
                        (range->fine[1] & 0xf00) == 0)
                        step = "fine-write";
                }
            }
            for (std::size_t slot = 0; slot < 2; ++slot)
                if (SlotState(*range, slot) != SlotZero) {
                    LockSlot(*range, slot);
                    ReturnSlot(*range, slot);
                    UnlockSlot(*range, slot, SlotZero);
                }
            probe_range.store(nullptr, std::memory_order_release);
        }
        FreeSparsePages(base, 2 * SparseSlot);
    }
    ResetCounters();
    const bool ok = std::strcmp(step, "ok") == 0;
    service_refused = step;
    char line[128];
    const int length = std::snprintf(line, sizeof(line), "EDEN_CRAM_CHECK ok=%d step=%s fault_ns=%lld\n", ok ? 1 : 0,
                                     step, fault_ns);
    if (length > 0) Report(line);
    service_state.store(ok ? 1 : 2, std::memory_order_release);
    return ok;
}

// The guest range starts being a service (when the platform passed the check).
void ServiceStart(SparseRange& range) noexcept {
    // A refusal belongs to the session it ended: a later crash must not report it again.
    refused_address.store(0, std::memory_order_relaxed);
    if (service_range.load(std::memory_order_acquire) != nullptr) return; // a second guest block stays plain
    const auto gate = ::Eden::GuestMemory::ResolveScannerGate(
        service_requested.load(std::memory_order_relaxed),
        scan_requested.load(std::memory_order_relaxed), ScannerOff());
    if (!gate.service || !ServiceAvailable() || !AddStates(range)) {
        char line[96];
        const int length = std::snprintf(line, sizeof(line), "EDEN_CRAM off: %s\n",
                                         !service_requested.load() ? "switched-off" : service_refused);
        if (length > 0) Report(line);
        return;
    }
    ResetCounters();
    range.promote = true;
#ifdef PS5_NATIVE
    FillReserve(ReserveAtStart);
    FillPackSpares();
#endif
    service_range.store(&range, std::memory_order_release);
    Eden::Fastmem::guest_write_fault.store(&HandleGuestWriteFault, std::memory_order_release);
    {
        const std::lock_guard lock{scanner_mutex};
        scanner_stop = false;
    }
    scanner = std::thread(ScannerLoop, &range);
#ifdef PS5_NATIVE
    keeper = std::thread(ReserveKeeper);
#endif
    char line[128];
    const int length = std::snprintf(line, sizeof(line), "EDEN_CRAM on: scan=%d dedup=%d fine=%d reserve=%zuMiB\n",
                                     gate.scan_pass ? 1 : 0, dedup_requested.load() ? 1 : 0,
                                     fine_requested.load() ? 1 : 0,
                                     reserve_count.load() * (SparseSlot >> 20));
    if (length > 0) Report(line);
}

void ServiceStop(SparseRange& range) noexcept {
    if (service_range.load(std::memory_order_acquire) != &range) return;
    {
        const std::lock_guard lock{scanner_mutex};
        scanner_stop = true;
    }
    scanner_wake.notify_all();
    if (scanner.joinable()) scanner.join();
#ifdef PS5_NATIVE
    if (keeper.joinable()) keeper.join();
#endif
    ServiceReport(range, "end");
    MeasureFinePages(range);
    service_range.store(nullptr, std::memory_order_release);
    // A request for memory that is at the range's slots now (the driver's or the heap's, on a thread
    // of its own) holds pack_mutex: it is waited for here, and those that come later find no range
    // (RecoverMemory). The tables it reads go after this (ReleaseServiceBlocks).
    if (!holding_pack) {
        const std::lock_guard pack_lock{pack_mutex};
    }
    // Packed data goes with the range (ReleaseServiceBlocks drops what is still packed after this).
#ifdef PS5_NATIVE
    EmptyReserve();
    EmptyPackSpares();
#endif
}

// What a guest range keeps when it is given back: each block once, shared ones too.
void ReleaseServiceBlocks(SparseRange& range) noexcept {
#ifdef PS5_NATIVE
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        DropSlotAliases(range, slot);
        const auto state = SlotState(range, slot);
        if (state == SlotFine) {
            const std::size_t kept = FineKept(range, slot);
            if (kept != 0 && sceKernelReleaseDirectMemory(range.physical[slot], kept * FinePage) != 0) std::abort();
            guest_committed.fetch_sub(kept * FinePage, std::memory_order_relaxed);
        } else if (state == SlotOwn || state == SlotIdle || state == SlotClean) {
            if (state != SlotOwn && range.guest) ForgetPacked(slot); // (guest_range is cleared by now)
            if (sceKernelReleaseDirectMemory(range.physical[slot], SparseSlot) != 0) std::abort();
        } else if (state == SlotPacked) {
            ForgetPacked(slot);
        } else if (state == SlotShared && UnshareBlock(range.physical[slot]) == 0) {
            if (sceKernelReleaseDirectMemory(range.physical[slot], SparseSlot) != 0) std::abort();
            guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
        }
        if (state == SlotOwn || state == SlotIdle || state == SlotClean) guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
        range.owned[slot].store(false, std::memory_order_relaxed);
    }
    if (&range == guest_range.load(std::memory_order_acquire) || service_range.load(std::memory_order_acquire) == nullptr) {
        store_current = StoreBlocks; // every packed slot was forgotten above: all blocks go back
        StoreReclaim();
        delete[] packed_slots.exchange(nullptr, std::memory_order_acq_rel);
        cold_hash.clear();
        cold_since.clear();
        pack_times.clear();
        // (The swap store stays as it is, open: its slots are found by their contents, by the next
        // game of this session and by later sessions.)
        swap_slots.store(0, std::memory_order_relaxed);
        delete[] std::exchange(swap_units, nullptr);
        delete[] std::exchange(swap_absent, nullptr);
        delete[] std::exchange(idle_since, nullptr);
        delete[] std::exchange(touch_since, nullptr);
        delete[] std::exchange(touch_times, nullptr);
        delete[] std::exchange(pack_raw, nullptr);
        delete[] std::exchange(swap_rewritten, nullptr);
        delete[] std::exchange(rewrite_noted, nullptr);
        delete[] std::exchange(swap_age_class, nullptr);
        delete[] std::exchange(unit_slots, nullptr);
        delete[] std::exchange(unit_bytes, nullptr);
        delete[] std::exchange(unit_poor, nullptr);
        delete[] std::exchange(unit_memo, nullptr);
        delete[] std::exchange(unit_memo_values, nullptr);
        unit_memo_slots = 0;
        UnitMapFree(); // (EDEN_SWAP_UNIT_MAP: every table, and the maps of the ones it replaced)
    }
#else
    const std::size_t slots = (range.end - range.begin.load(std::memory_order_relaxed)) / SparseSlot;
    for (std::size_t slot = 0; slot < slots; ++slot) {
        if (SlotState(range, slot) == SlotOwn) guest_committed.fetch_sub(SparseSlot, std::memory_order_relaxed);
        if (SlotState(range, slot) == SlotFine) guest_committed.fetch_sub(FineKept(range, slot) * FinePage, std::memory_order_relaxed);
        range.owned[slot].store(false, std::memory_order_relaxed);
    }
#endif
}
} // namespace

// The driver ran out of device memory (vulkan_memory_allocator.cpp): packs the coldest slots now,
// those unwritten for 10 s or more, until `bytes` went back. Returns what went back.
std::atomic<std::uint64_t> recover_calls{0}, recovered_bytes{0};
namespace {
#ifdef PS5_NATIVE
// The last resort of RecoverMemory: blocks the service holds idle (kept for unpacking, then the
// guest's reserve) go back to the pool. Late in a long session without Pro memory the heap and
// the JIT were refused their next piece and the app ended, while 768 MiB sat in these two; a
// guest write or unpack that later finds the pool empty asks for packing as before.
std::size_t GiveBackIdleBlocks(std::size_t bytes, bool quiet = false) noexcept {
    std::size_t freed = 0;
    while (freed < bytes) {
        std::int64_t physical = -1;
        Spin(unpack_keep_lock);
        if (const std::size_t count = unpack_keep_count.load(std::memory_order_relaxed); count > 0) {
            physical = unpack_keep[count - 1];
            unpack_keep_count.store(count - 1, std::memory_order_relaxed);
        }
        unpack_keep_lock.clear(std::memory_order_release);
        if (physical < 0) {
            Spin(reserve_lock);
            if (const std::size_t count = reserve_count.load(std::memory_order_relaxed); count > 0) {
                physical = reserve[count - 1];
                reserve_count.store(count - 1, std::memory_order_relaxed);
            }
            reserve_lock.clear(std::memory_order_release);
        }
        if (physical < 0) break;
        if (sceKernelReleaseDirectMemory(physical, SparseSlot) != 0) std::abort();
        freed += SparseSlot;
    }
    if (freed != 0) {
        reserve_hold_ns.store(SwapNow() + 2'000'000'000ull, std::memory_order_relaxed);
        idle_given_back.fetch_add(freed, std::memory_order_relaxed);
        if (idle_give_back_calls.fetch_add(1, std::memory_order_relaxed) < 24 && !quiet) {
            char line[96];
            const int length = std::snprintf(line, sizeof(line), "EDEN_CRAM idle blocks given back: %zu MiB\n", freed >> 20);
            if (length > 0) Report(line);
        }
    }
    return freed;
}
#endif
std::atomic<std::uint64_t> recover_short{0};
constexpr unsigned RecoverSlotBits = 23;      // a slot's number in an entry of recover_order
#ifdef PS5_NATIVE
// (EglantinePS5) EDEN_SWAP_KEEPER_RUN_ADJACENT, the keeper's call while the pool's largest free
// block is under EDEN_SWAP_KEEPER_RUN_MIB. The order of recover_order says nothing of where a
// slot's block lies in the pool, so 64 MiB given back are 32 pieces anywhere and the largest free
// block stays what it was. Here the pool is read as pieces that are free (run_free_map), pieces
// that are a candidate's block, and the rest. Among the stretches of free and candidate pieces
// that are `target` pieces long, the one with the fewest candidates is the cheapest run to make;
// when no stretch is that long, the longest one is taken. Its candidates go first in
// recover_order, in the pool's order; the others follow in the order they had.
//
// Only the order changes: each step still takes only the slots it may (RecoverMemory), and
// PackSlot looks at every slot again under its lock. A candidate's block is read without the
// slot's lock: a slot touched since it was listed has the same block, and one whose block went
// is refused by PackSlot; a stale place costs one misplaced entry. pack_mutex held.
//
// `free_map`: the pool's free pieces as the caller read them (run_free_map: the keeper's;
// recover_free_map: a failed allocation's request, EDEN_SWAP_RECOVER_RUN_ADJACENT).
// `no_write`: the call may not write to the swap store (the keeper without EDEN_SWAP_KEEPER, or
// before its 3 s). A candidate PackSlot is known to refuse then counts as a piece in use, so no
// stretch is chosen that it would break: a slot in units that keeps too little without a write
// (unit_poor: PackSlotUnits), or, with slots packed whole, one that did not compress and that the
// store did not hold (pack_raw and swap_absent). These marks are read without the slot's lock, as
// the block is: a stale one costs one misplaced entry.
//
// pack_mutex protected: run_piece_slot, keeper_run_pieces and recover_free_map have no lock of
// their own. Both callers of this function (`RecoverMemory`'s keeper branch and its recover-run
// branch) hold pack_mutex by the time they call it; a caller that lifts RunFirst out of that
// region must take the lock first.
void RunFirst(const SparseRange& range, std::size_t target, const std::uint64_t* free_map = run_free_map,
              bool no_write = false) noexcept {
    if (target == 0 || range.physical == nullptr || recover_order.empty()) return;
    std::memset(run_piece_slot, 0, sizeof(run_piece_slot));
    const PackedSlot* const packed = no_write ? packed_slots.load(std::memory_order_acquire) : nullptr;
    const bool in_units = packed != nullptr && UnitsReady();
    std::size_t top = 0; // one past the last piece that is free or a candidate
    for (std::size_t i = 0; i < recover_order.size(); ++i) {
        const std::size_t slot = recover_order[i];
        const std::int64_t physical = range.physical[slot];
        if (physical < 0 || physical % std::int64_t(SparseSlot) != 0) continue;
        if (packed != nullptr && packed[slot].swap == 0 &&
            (in_units ? unit_poor[slot] != 0
                      : pack_raw != nullptr && pack_raw[slot] != 0 && swap_absent != nullptr && swap_absent[slot] != 0))
            continue;
        const std::size_t piece = static_cast<std::size_t>(physical) / SparseSlot;
        if (piece >= RunMapPieces) continue;
        run_piece_slot[piece] = static_cast<std::uint32_t>(i + 1);
        top = std::max(top, piece + 1);
    }
    if (top == 0) return;
    const auto is_free = [free_map](std::size_t piece) noexcept { return (free_map[piece / 64] >> (piece % 64) & 1) != 0; };
    for (std::size_t word = RunMapPieces / 64; word-- > top / 64;)
        if (free_map[word] != 0) {
            top = std::max(top, (word + 1) * 64);
            break;
        }
    // The cheapest stretch of `target` pieces, and the longest stretch that holds a candidate.
    std::size_t best_at = 0, best_cost = ~std::size_t{0}, long_at = 0, long_pieces = 0, long_cost = 0;
    for (std::size_t at = 0; at < top;) {
        if (!is_free(at) && run_piece_slot[at] == 0) {
            ++at;
            continue;
        }
        std::size_t end = at, cost = 0, window = 0;
        for (; end < top && (is_free(end) || run_piece_slot[end] != 0); ++end) {
            const bool candidate = !is_free(end) && run_piece_slot[end] != 0;
            cost += candidate;
            window += candidate;
            if (end - at >= target) {
                const std::size_t gone = end - target;
                window -= !is_free(gone) && run_piece_slot[gone] != 0;
            }
            if (end + 1 - at >= target && window != 0 && window < best_cost) {
                best_cost = window;
                best_at = end + 1 - target;
            }
        }
        if (cost != 0 && (end - at > long_pieces || (end - at == long_pieces && cost < long_cost))) {
            long_at = at;
            long_pieces = end - at;
            long_cost = cost;
        }
        at = end;
    }
    const std::size_t from = best_cost != ~std::size_t{0} ? best_at : long_at;
    const std::size_t to = best_cost != ~std::size_t{0} ? best_at + target : long_at + long_pieces;
    if (to == from) return;
    // Each entry carries its place, then the slot (as the order above is made): the stretch's
    // candidates by their piece, then the others by the place they had.
    static_assert(RunMapPieces <= std::size_t{1} << RecoverSlotBits);
    for (std::size_t i = 0; i < recover_order.size(); ++i) recover_order[i] |= std::size_t{1} << 63 | i << RecoverSlotBits;
    for (std::size_t piece = from; piece < to; ++piece) {
        if (is_free(piece) || run_piece_slot[piece] == 0) continue;
        std::size_t& entry = recover_order[run_piece_slot[piece] - 1];
        entry = piece << RecoverSlotBits | (entry & ((std::size_t{1} << RecoverSlotBits) - 1));
    }
    std::sort(recover_order.begin(), recover_order.end());
    for (std::size_t& entry : recover_order) entry &= (std::size_t{1} << RecoverSlotBits) - 1;
}
#endif
// The time of one RecoverMemory call that is not the keeper's: the frame's allocation wait, the
// longest of an interval (EDEN_SWAP_TIMERS only).
class FrameAllocWait {
public:
    explicit FrameAllocWait(int keeper) noexcept : start_(keeper == 0 && SwapTimersOn() ? SwapNow() : 0) {}
    ~FrameAllocWait() {
        if (start_ != 0) RaiseMax(swap_frame_alloc_wait_max_ns, SwapNow() - start_);
    }
    FrameAllocWait(const FrameAllocWait&) = delete;
    FrameAllocWait& operator=(const FrameAllocWait&) = delete;

private:
    std::uint64_t start_;
};
constexpr std::size_t LargeRequest = std::size_t{64} << 20; // see RecoverMemory
constexpr std::uint32_t KeeperColdSeconds = 60; // see RecoverMemory
// `driver`: the driver may be asked to trim (not from a fault handler: the thread may be in the driver).
// `keeper`: the keeper's own call (KeepFree): no memory was refused yet; it never waits for the lock,
// takes nothing from the blocks kept for the guest, and prints nothing. 1: it only packs; 2: it may
// write to the swap store too.
// `deadline_ns` (EDEN_RECOVER_DEADLINE_MS, by way of eden_memory_recover_for; 0: none): a time on
// SwapNow's clock. A call that waits for pack_mutex tries the lock until then, not without end; and
// no slot is packed or written once it has passed: the call gives back the idle blocks (step 2,
// which writes nothing) and returns what it freed so far. It is looked at between two slots, of
// the list and of UnitSweep, every 64 slots of the two probe loops, and before the store's start
// (SwapStart). One slot's packing or write, a SwapStart that has begun, the listing and sort of
// the candidates and SlabCompact are not cut short.
std::size_t RecoverMemory(std::size_t bytes, bool wait, bool driver = true, int keeper = 0,
                          std::uint64_t deadline_ns = 0) noexcept {
    const FrameAllocWait alloc_wait{keeper};
#ifdef PS5_NATIVE
    SparseRange* const range = service_range.load(std::memory_order_acquire);
    // (A driver's call reports the store's room for the retry. It reads 0 until the end below: a
    // path that returns early gave nothing back, so the retry must not go on.)
    const bool report_store_room = driver && keeper == 0;
    if (report_store_room) store_can_take.store(0, std::memory_order_relaxed);
    // (The recover line's first new field: the largest free run the pool had before this call
    // changed anything. The pieces it may hold are counted apart, in pool_free.)
    const std::size_t run_before = ::Eden::GuestMemory::LargestRunBytes();
    // Device memory no resource uses goes back first: it costs nothing later (packing makes the
    // guest fault its data back).
    std::size_t trimmed = 0;
    if (driver && &eden_radv_private_radv_ps5_eden_trim != nullptr)
        trimmed = static_cast<std::size_t>(eden_radv_private_radv_ps5_eden_trim(bytes));
    if (trimmed >= bytes) {
        if (keeper) KeeperEnded(KeeperEnd::Target);
        return trimmed;
    }
    bytes -= trimmed;
    if (range == nullptr || !PackEnabled() || pack_refused.load(std::memory_order_relaxed) || holding_pack) {
        if (keeper) KeeperEnded(KeeperEnd::NoneIdle);
        return trimmed + (keeper ? 0 : GiveBackIdleBlocks(bytes, !driver));
    }
    std::unique_lock pack_lock{pack_mutex, std::defer_lock};
    if (keeper) {
        if (!pack_lock.try_lock()) { // a pass or a request is at it: again in 200 ms
            KeeperEnded(KeeperEnd::Waiter);
            return trimmed;
        }
    } else if (wait) {
        const std::uint64_t wait_start = PackWaitStart();
        PackWaiter waiter{keeper != 0}; // (keeper is 0 here: the keeper branch above does not reach this)
        if (deadline_ns == 0) {
            pack_lock.lock();
        } else {
            // (EDEN_RECOVER_DEADLINE_MS) The lock is tried every millisecond until the deadline, as
            // the heap's requests try it below. Without the lock the idle blocks still go back.
            while (!pack_lock.try_lock()) {
                if (SwapNow() >= deadline_ns) {
                    PackWaitTook(wait_start, true);
                    recover_lock_cuts.fetch_add(1, std::memory_order_relaxed);
                    return trimmed + GiveBackIdleBlocks(bytes, !driver);
                }
                const timespec pause{0, 1'000'000};
                nanosleep(&pause, nullptr);
            }
        }
        waiter.Held();
        PackWaitTook(wait_start, true);
    } else {
        // The heap and the fault handlers: never a wait without end (whoever packs may be waiting for
        // the heap's lock), but up to half a second: a pass writing to the swap store holds the lock
        // that long, and the heap's growth that found it taken got nothing back and failed
        // (std::bad_alloc ended a Mario Kart World session with 1.3 GB of the budget unused.)
        // A thread that tries the lock shows itself too (EDEN_SWAP_KEEPER_YIELD): it does not
        // block, but it can spin here for half a second, and pack_wait_max_us reports that wait.
        // One PackWaiter is one atomic RMW for the call, beside the slot scans the call does.
        const std::uint64_t wait_start = PackWaitStart();
        PackWaiter waiter{keeper != 0}; // (keeper is 0 here: the keeper branch above does not reach this)
        for (unsigned tries = 0; !pack_lock.try_lock(); ++tries) {
            if (tries == 500) {
                PackWaitTook(wait_start, true);
                recover_try_timeouts.fetch_add(1, std::memory_order_relaxed);
                return trimmed + GiveBackIdleBlocks(bytes, !driver);
            }
            const timespec pause{0, 1'000'000};
            nanosleep(&pause, nullptr);
        }
        waiter.Held();
        PackWaitTook(wait_start, true);
    }
    holding_pack = true;
    struct Held { ~Held() { holding_pack = false; } } held;
    const PackHold pack_hold; // (the lock's hold, for pack_hold_max_us and pack_hold_p99_us)
    // (A game's end clears service_range and then takes this lock once, before the range's tables
    // go: ServiceStop. A request that was on its way here finds that out now.)
    if (service_range.load(std::memory_order_acquire) != range) {
        if (keeper) KeeperEnded(KeeperEnd::NoneIdle);
        return trimmed;
    }
    if (packed_slots.load(std::memory_order_acquire) == nullptr || cold_since.empty() ||
        recover_order.capacity() < cold_since.size() || cold_since.size() >> RecoverSlotBits != 0) {
        if (keeper) KeeperEnded(KeeperEnd::NoneIdle);
        return trimmed + (keeper ? 0 : GiveBackIdleBlocks(bytes, !driver));
    }
    // What is asked for is all the taker needs, and the pool may have part of it: the driver asks
    // for the whole 560 MiB of one image and 16 more (a texture array of Mario Kart World's, at a
    // track's load), again at each of its tries, and 574 MiB of the guest's memory gave their
    // blocks up each time, up to 250 MiB of them by way of the swap store, whatever the pool had
    // free. Only what the pool lacks is taken now (and no less than LargeRequest, for the takers
    // that come in between): src/guest_recovery_plan.h, which the switch EDEN_CRAM_RECOVER_PIECES
    // also reads.
    // (EglantinePS5) EDEN_SWAP_RECOVER_RUN_ADJACENT (0: off; each time: per-title default): the
    // request of a failed allocation (every call that waits: Eden::Recovery::Retry, and the heap's,
    // a pipeline build's and the code area's eden_memory_recover) orders its candidates
    // toward one run of what was asked, as the keeper's call does (RunFirst). The pool is walked
    // once either way: the same walk fills recover_free_map in place of only counting.
    const bool recover_run = driver && wait && !keeper && EnvOr("EDEN_SWAP_RECOVER_RUN_ADJACENT", 0) != 0;
    const std::size_t pool_free = driver && !keeper ? (recover_run ? PoolFreeMap(recover_free_map) : PoolFreePieces()) : 0;
    const std::size_t asked = bytes;
    // EDEN_CRAM_RECOVER_PIECES=1: the whole ask, in any pieces (the driver's allocator takes 2 MiB
    // pieces), so packing that falls short goes on to the swap store instead of ending there. Off:
    // only what the pool lacks, as before. (The keeper takes nothing for a failed allocation.)
    bytes = ::Eden::GuestMemory::RecoverTarget(asked, pool_free, RecoverPieces() && keeper == 0);
    // Only slots nothing touches are taken: Idle for UrgentIdleSeconds or more, the longest idle
    // first. It used to take Own slots unwritten for 10 s as well, and when those ran out, for 3 s.
    // Unwritten is not unread: at a race start of Mario Kart World such slots were the game's own
    // working memory. Its threads faulted them back in at once (20,000 unpacks in two minutes, each
    // needing a block that the next request took from another such slot), the game held 2.4 GB of
    // the 4.4 GB it uses, and frames took three times as long for the rest of the race. A request
    // that finds no such slot now gets nothing, and its allocation waits or fails.
    // (A slot's state may change while this runs: PackSlot looks at it again under the slot's lock.)
    const std::uint32_t now = ColdNow();
    const bool idle_mode = IdleEnabled() && idle_since != nullptr;
    recover_order.clear();
    if (idle_mode) {
        // (The keeper, with no allocation failed yet, takes what the scanner's own passes would.)
        const std::size_t idle_for = keeper ? IdleSeconds() : UrgentIdleSeconds();
        for (std::size_t slot = 0; slot < cold_since.size(); ++slot)
            if (SlotState(*range, slot) == SlotIdle && now - idle_since[slot] >= idle_for)
                recover_order.push_back(slot);
        // Slots the swap store already has first (giving their blocks up writes nothing). Then those
        // that were never written again after a while unwritten, before memory the game reuses
        // (swap_rewritten), and of each kind the longest unwritten first. The order is fixed here,
        // from what the slots are now (fault handlers change them while this runs): each entry
        // carries its place, then the slot.
        PackedSlot* const in_file = packed_slots.load(std::memory_order_acquire);
        for (std::size_t& entry : recover_order) {
            const std::size_t slot = entry;
            entry = (in_file[slot].swap == 0 ? std::size_t{1} << 63 : 0) | std::size_t{Rewritten(slot)} << 55 |
                    std::size_t{cold_since[slot]} << RecoverSlotBits | slot;
        }
        std::sort(recover_order.begin(), recover_order.end());
        for (std::size_t& entry : recover_order) entry &= (std::size_t{1} << RecoverSlotBits) - 1;
        // (EDEN_SWAP_KEEPER_RUN_ADJACENT: the keeper's call for a run; keeper_run_pieces is the
        // keeper's own, and 0 in every other call.)
        // (EDEN_SWAP_KEEPER=0, or before the keeper may write: no_write, see RunFirst.)
        if (keeper && keeper_run_pieces != 0) RunFirst(*range, keeper_run_pieces, run_free_map, keeper == 1);
        // (EDEN_SWAP_RECOVER_RUN_ADJACENT: a run of what the taker asked, 2 MiB at least; not with
        // the caller's time already up. A pool with no free piece, or one that could not be read,
        // leaves the map empty: the stretch is then made of candidates' blocks alone. Every step
        // may take these slots, the later ones with a write, so none is left out.)
        else if (recover_run && (deadline_ns == 0 || SwapNow() < deadline_ns))
            RunFirst(*range, std::min((asked + SparseSlot - 1) / SparseSlot, RunMapPieces), recover_free_map, false);
        // More of them for the requests that follow: every slot unwritten for a while is probed now
        // (once a second at most), not at the scanner's next pass.
        static std::uint32_t probed_at = 0;
        if (probed_at != now) {
            probed_at = now;
            std::size_t made = 0;
            for (std::size_t slot = 0; slot < cold_since.size() && made < 4 * IdlePerPass; ++slot) {
                // (EDEN_RECOVER_DEADLINE_MS, every 64 slots. The next call probes again, in this
                // second too: a slot that is Idle already costs it one look, and without that a
                // call that arrives late each second would leave the slots after the cut unprobed.)
                if (deadline_ns != 0 && (slot & 63) == 63 && SwapNow() >= deadline_ns) {
                    probed_at = now - 1;
                    break;
                }
                made += ProbeSlot(*range, slot, now);
            }
        }
    } else {
        // Without Idle slots (EDEN_CRAM_IDLE=0), as before them: Own slots unwritten for 10 s.
        for (std::size_t slot = 0; slot < cold_since.size(); ++slot)
            if (SlotState(*range, slot) == SlotOwn && now - cold_since[slot] >= 10) recover_order.push_back(slot);
        std::sort(recover_order.begin(), recover_order.end(), [](std::size_t a, std::size_t b) { return cold_since[a] < cold_since[b]; });
    }
    // A load can take the pool from comfortable to empty between two scanner passes: the swap store
    // is made ready here then (the driver's call: a thread that may allocate and print).
    // (EDEN_RECOVER_DEADLINE_MS: not begun once the time is up; the next call or pass starts it.
    // Once begun it is not cut short.)
    if (driver && (wait || keeper) && idle_mode && !(deadline_ns != 0 && SwapNow() >= deadline_ns)) (void)SwapStart();
    // (EDEN_SWAP_INDEX_BATCH: one index.bin write for every slot this call appends, before it lets
    // pack_mutex go. EDEN_SWAP_DATA_BATCH: one store.bin write for their bytes.)
    SwapIndexBatch index_batch;
    SwapDataBatch data_batch;
    // Four steps, each only if the ones before did not give enough:
    //   0. What costs no write: slots that compress go to the packed store, and slots whose bytes
    //      the swap store holds (all of them: found by their contents) give their blocks up.
    //   1. Slots that were never written again after a while unwritten (swap_rewritten) go to the
    //      swap store with what it lacks of them written, the longest unwritten first.
    //   2. The blocks the service keeps idle go back (GiveBackIdleBlocks).
    //   3. For a request that would otherwise get nothing, the slots the game reuses go the same
    //      way: the budget is what limits the writes, and inside it an allocation that fails ends
    //      the session.
    // The keeper (no allocation failed yet) stops after step 0, or after step 1 when it may write.
    std::size_t freed = 0, given = 0, to_file = 0, last_resort = 0;
    bool yielded = false; // the keeper gave the lock up to a waiter between two slots
    // (The store's own byte counter, the atomic SwapOutSlot's write grows: wrote_mib below is this
    // delta, so a call that pages 64 MiB reports 64 MiB, whatever to_file counted separately.)
    bool cut = false;     // the deadline passed (EDEN_RECOVER_DEADLINE_MS): only step 2 is left
    const std::uint64_t written_before = swap_written.load(std::memory_order_relaxed);
    for (int step = 0; step < 4 && freed + given < bytes; ++step) {
        if (step == 2) {
            if (keeper) break;
            given = GiveBackIdleBlocks(bytes - freed, !driver);
            continue;
        }
        if (cut || (deadline_ns != 0 && SwapNow() >= deadline_ns)) {
            cut = true;
            continue;
        }
        if (step != 0 && (!idle_mode || keeper == 1 || SwapOffNow())) continue;
        static const bool last_resort_on = EnvOr("EDEN_SWAP_LAST_RESORT", 1) != 0;
        if (step == 3 && !last_resort_on) break;
        // (The keeper leaves the quarter of the burst that is kept for failed allocations, and writes
        // only slots unwritten for KeeperColdSeconds.)
        const Swap swap = step == 0 ? Swap::Reuse : keeper ? Swap::Yes : Swap::Urgent;
        PackedSlot* const entries = packed_slots.load(std::memory_order_acquire);
        recovering = true;
        swap_refused = false;
        swap_refused_room = false;
        for (const std::size_t slot : recover_order) {
            // (Enough, or the budget or the store's room has said no: the slots left would be hashed for nothing.)
            if (freed + given >= bytes || (step != 0 && swap_refused)) break;
            const bool in_file = entries[slot].swap != 0;
            if (step != 0 && !in_file) {
                if ((Rewritten(slot) != 0) != (step == 3)) continue;
                if (keeper && now - cold_since[slot] < KeeperColdSeconds) continue;
            }
            // Between two slots: a thread that waits for pack_mutex gets the lock now, and the next
            // keeper tick carries on toward the same free target (EDEN_SWAP_KEEPER_YIELD).
            if (keeper && SwapKeeperYield() && pack_waiters.load(std::memory_order_relaxed) != 0) {
                yielded = true;
                break;
            }
            // Between two slots too: the caller's time is up, and it gets what went back so far.
            if (deadline_ns != 0 && SwapNow() >= deadline_ns) {
                cut = true;
                break;
            }
            if (PackSlot(*range, slot, swap)) {
                if (pack_released) freed += SparseSlot;
                if (!in_file && entries[slot].swap != 0) {
                    ++to_file;
                    last_resort += step == 3;
                }
                cold_since[slot] = now;
                if (pack_times[slot] < 255) ++pack_times[slot];
            }
        }
        // Slots in units: their idle units go too, with what the store lacks of them written from
        // step 1 on. (Not when a thread waits: it gets the lock now.)
        if (!yielded && !cut && freed + given < bytes && step < 2 && !(step != 0 && swap_refused) && UnitsReady())
            freed += UnitSweep(*range, now, keeper ? IdleSeconds() : UrgentIdleSeconds(), false,
                               step == 0 ? SwapWrites::None : keeper ? SwapWrites::Budget : SwapWrites::Urgent,
                               bytes - freed - given, deadline_ns, &cut);
        recovering = false;
        if (yielded) break;
    }
    // A block the writer gives back after its writes (EDEN_SWAP_WRITER) is free only then: a call
    // that must have the memory waits for the writes it queued, so that what it returns is free.
    // This comes before either return below, so a keeper call that was asked to wait (wait) counts
    // only blocks the pool has too. (A keeper call that was not does not wait: its blocks come free
    // in the background.)
    if (wait && freed != 0 && SwapWriterOn()) swap_writer->Drain();
    if (keeper) {
        if (freed + given >= bytes) KeeperEnded(KeeperEnd::Target);
        else if (yielded) KeeperEnded(KeeperEnd::Yield);
        else if (swap_refused) KeeperEnded(swap_refused_room ? KeeperEnd::Room : KeeperEnd::Budget);
        else KeeperEnded(KeeperEnd::NoneIdle);
        keeper_calls.fetch_add(1, std::memory_order_relaxed);
        keeper_bytes.fetch_add(freed, std::memory_order_relaxed);
        return trimmed + freed;
    }
    swap_last_resort.fetch_add(last_resort, std::memory_order_relaxed);
    if (cut) recover_deadline_cuts.fetch_add(1, std::memory_order_relaxed);
    // (EglantinePS5) EDEN_SWAP_LAST_RESORT_PROBE_S (0: off). Every step above takes Idle slots
    // only, and a slot is made Idle only once the time it is left alone after a touch has run out
    // (5 to 40 s: ProbeSlot). Ocarina of Time, 2026-12-08: requests found candidates=0 while the
    // guest held 720 Own slots, the step for memory the game reuses had no slot to take, and a
    // 64 MiB buffer failed. With the switch a request that got less than it asked makes Idle the
    // Own slots unwritten for that many seconds and the Clean slots, whatever their last touch:
    // twice what the request lacks, once a second at most, from where the last such call stopped.
    // Nothing is taken here. A slot the game uses is touched and is its own again (one fault); one
    // that stays untouched for UrgentIdleSeconds is a candidate of the tries that follow.
    if (idle_mode && freed + given < bytes) {
        static const std::size_t forced_cold = EnvOr("EDEN_SWAP_LAST_RESORT_PROBE_S", 0);
        static std::uint32_t forced_at = 0; // (pack_mutex)
        static std::size_t forced_rotor = 0;
        if (forced_cold != 0 && forced_at != now) {
            forced_at = now;
            const std::size_t slots = cold_since.size();
            if (forced_rotor >= slots) forced_rotor = 0; // (another game's range)
            const std::size_t wanted = 2 * ((bytes - freed - given + SparseSlot - 1) / SparseSlot);
            std::size_t made = 0, looked = 0;
            for (; looked < slots && made < wanted; ++looked) {
                // (EDEN_RECOVER_DEADLINE_MS, every 64 slots: the rotor keeps where this call stopped.)
                if (deadline_ns != 0 && (looked & 63) == 63 && SwapNow() >= deadline_ns) break;
                made += ProbeSlot(*range, forced_rotor, now, forced_cold);
                forced_rotor = forced_rotor + 1 < slots ? forced_rotor + 1 : 0;
            }
            static unsigned forced_lines = 0;
            if (driver && made != 0 && forced_lines < 48) {
                ++forced_lines;
                char line[160];
                const int length = std::snprintf(line, sizeof(line),
                    "EDEN_CRAM_PACK forced_probe short=%zuMiB made_idle=%zuMiB looked=%zu cold_s=%zu\n",
                    (bytes - freed - given) >> 20, made * (SparseSlot >> 20), looked, forced_cold);
                if (length > 0) Report(line);
            }
        }
    }
    // (EglantinePS5) EDEN_SWAP_LAST_RESORT_OWN_S (0: off). The last thing a failed driver
    // allocation's request does (it waits: Eden::Recovery::Retry), when all of the above gave less
    // than it asked: slots unwritten for that many seconds give their blocks up now, with no wait
    // for them to stay untouched. Ocarina of Time, 2026-12-08: a 64 MiB buffer failed after 45
    // tries in 4 s; the requests reported candidates=0 while the guest held 720 Own slots. Unwritten is not
    // unread (see above): a slot the game reads comes back at its next touch, an unpack or a read
    // from the store each. That is a slow frame where the allocation's failure ends the session.
    //
    // Nothing here goes around a check. A slot is made Idle by ProbeSlot (the slot's lock; never a
    // slot the GPU keeps: GpuKeepsSlot; an Own slot only when its sampled hash stood still that
    // long), and then taken by PackSlot, which looks at it again under its lock and takes it only
    // if it is still Idle: a touch in between wakes it and PackSlot leaves it. From then on it is
    // what any Idle slot is to PackSlot; how long a slot has been Idle is a rule of the callers
    // (UrgentIdleSeconds), not something PackSlot depends on. Slots that are Idle already and too
    // young for the steps above go the same way, when the store holds them or they are unwritten
    // that long. What does not pack in memory is written to the store down to the budget's last
    // byte (Swap::Urgent), or not at all when the store is off or has failed.
    // Bounds: what the request still lacks, once a second, the caller's deadline between two slots,
    // and the budget (swap_refused). A slot can be taken and give no block back (the packed store
    // or the units' slabs kept it: pack_released), so the slots taken are bounded too: twice what
    // the request lacks, as the forced probe above.
    // (Every waiting request comes here, not the driver's alone: eden_memory_recover is also what
    // a failed heap allocation, a pipeline build and the code area's growth call. Each of them ends
    // the session when it gets nothing. EDEN_SWAP_FAULT_LAST_RESORT_OWN_S does the same for a
    // written slot's fault handler (WaitForBlock calls RecoverMemory with driver=false, wait=false,
    // issue #197), with the same bounds and risk.)
    std::size_t own_taken = 0;
    const std::size_t own_cold = ::Eden::GuestMemory::FaultReclaim::OwnColdSeconds(
        idle_mode, cut, freed, given, bytes, driver, wait,
        driver && wait ? RequestOwnColdSeconds() : 0,
        !driver && !wait ? FaultOwnColdSeconds() : 0);
    if (own_cold != 0) {
        static std::uint32_t own_at = 0; // (pack_mutex)
        static std::size_t own_rotor = 0;
        if (own_at != now) {
            own_at = now;
            const std::size_t slots = cold_since.size();
            if (own_rotor >= slots) own_rotor = 0; // (another game's range)
            const Swap swap = SwapOffNow() ? Swap::Reuse : Swap::Urgent;
            PackedSlot* const entries = packed_slots.load(std::memory_order_acquire);
            const std::size_t short_before = bytes - freed - given;
            const std::size_t own_most = 2 * ((short_before + SparseSlot - 1) / SparseSlot);
            std::size_t looked = 0, own_file = 0;
            recovering = true;
            swap_refused = false;
            swap_refused_room = false;
            for (; looked < slots && freed + given < bytes && own_taken < own_most && !swap_refused; ++looked) {
                if (deadline_ns != 0 && SwapNow() >= deadline_ns) {
                    cut = true;
                    recover_deadline_cuts.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
                const std::size_t slot = own_rotor;
                own_rotor = own_rotor + 1 < slots ? own_rotor + 1 : 0;
                const bool in_file = entries[slot].swap != 0;
                const bool idle = SlotState(*range, slot) == SlotIdle && (in_file || now - cold_since[slot] >= own_cold);
                if (!idle && !ProbeSlot(*range, slot, now, own_cold)) continue;
                if (!PackSlot(*range, slot, swap)) continue;
                if (pack_released) freed += SparseSlot;
                if (!in_file && entries[slot].swap != 0) ++own_file;
                cold_since[slot] = now;
                if (pack_times[slot] < 255) ++pack_times[slot];
                ++own_taken;
            }
            recovering = false;
            to_file += own_file;
            swap_last_resort.fetch_add(own_file, std::memory_order_relaxed);
            static unsigned own_lines = 0;
            if (own_lines < 48) {
                ++own_lines;
                char line[200];
                const int length = std::snprintf(line, sizeof(line),
                    "EDEN_CRAM_PACK last_resort_own short=%zuMiB took=%zuMiB to_swap=%zuMiB looked=%zu cold_s=%zu%s\n",
                    short_before >> 20, own_taken * (SparseSlot >> 20), own_file * (SparseSlot >> 20), looked, own_cold,
                    swap_refused ? (swap_refused_room ? " refused=room" : " refused=budget") : "");
                if (length > 0) Report(line);
            }
        }
    }
    const auto calls = recover_calls.fetch_add(1, std::memory_order_relaxed);
    recovered_bytes.fetch_add(freed, std::memory_order_relaxed);
    const bool fell_short = freed + given < bytes && recover_short.fetch_add(1, std::memory_order_relaxed) < 100;
    if (driver && (calls < 24 || fell_short || (to_file != 0 && calls < 400))) {
        // (The four fields after candidates are new (issue #18): the ask, the largest free run
        // before and after this call, and the MiB it wrote to the swap store. The fields before
        // them keep their names and places. A store that started over mid-call takes its count
        // back down: never a wrap.)
        const std::uint64_t written_now = swap_written.load(std::memory_order_relaxed);
        const std::uint64_t wrote = ::Eden::GuestMemory::WrittenMiB(written_before, written_now);
        const std::size_t run_after = ::Eden::GuestMemory::LargestRunBytes();
        char line[512];
        const int length = std::snprintf(line, sizeof(line),
            "EDEN_CRAM_PACK recover%s asked=%zuMiB pool_free=%zuMiB packed=%zuMiB idle_blocks=%zuMiB to_swap=%zuMiB "
            "last_resort=%zuMiB swap_written=%lluMiB candidates=%zu ask_mib=%zuMiB run_before_mib=%zuMiB "
            "run_after_mib=%zuMiB wrote_mib=%lluMiB%s\n",
            wait ? "" : "_try", asked >> 20, pool_free >> 20, freed >> 20, given >> 20, to_file * (SparseSlot >> 20),
            last_resort * (SparseSlot >> 20), (unsigned long long)wrote, recover_order.size(),
            asked >> 20, run_before >> 20, run_after >> 20, (unsigned long long)wrote,
            cut ? " deadline=cut" : "");
        if (length > 0) Report(line);
    }
    if (report_store_room) {
        // (The store can take pages while it is on and has room: the retry asks again then, instead
        // of ending at a fixed try. pack_mutex is still held here, so the two are the store's own.)
        const bool on = swap_state.load(std::memory_order_acquire) == 1;
        store_can_take.store(on && swap_count < swap_limit ? 1 : 0, std::memory_order_relaxed);
    }
    return trimmed + freed + given;
#else
    (void)bytes;
    (void)wait;
    (void)deadline_ns;
    return 0;
#endif
}
} // namespace

namespace {
// The pool is kept from running empty. Asked back only once an allocation had failed, memory came
// from the thread that draws: 30 requests in a row at a race start of Mario Kart World, each one
// packing slots while a frame waited. So five times a second the keeper's thread looks at what
// the pool has free in 2 MiB pieces, and under EDEN_CRAM_KEEP_FREE_MIB (512; 0: off) it has slots
// nothing has touched for IdleSeconds give their blocks up until 256 MiB more than that is free.
//
// It does that with what costs no write: slots that compress go to the packed store, and slots
// the swap store already has give their blocks up. It used to write slots to the store as well
// (once the pool had stayed under the mark for 3 s). That kept 512 MiB free at all times at the
// storage's cost: in a 30-minute Mario Kart World session the keeper had most of 3 GiB written,
// two thirds of it for slots the game wrote over within minutes, while requests after a failed
// allocation, the only ones that show memory is needed, came 42 times. Free memory also draws
// takers: the graphics caches keep more when the pool has more. EDEN_SWAP_KEEPER=1 lets it
// write again (slots unwritten for KeeperColdSeconds and never written again after a while).
// What the pool had free in 2 MiB pieces when the keeper last counted them (it does while the
// largest free block is under its mark), for eden_pool_free_pieces.
std::atomic<std::size_t> pool_free_seen{0};
std::atomic<std::uint64_t> pool_free_seen_ns{0};
std::size_t KeepFreeMark() noexcept {
    // (EglantinePS5) Read each time: per-title defaults are set once the game is known, after the
    // keeper has started.
    return EnvOr("EDEN_CRAM_KEEP_FREE_MIB", 512) << 20;
}
void KeepFree() noexcept {
#ifdef PS5_NATIVE
    const std::size_t mark = KeepFreeMark();
    if (mark == 0 || service_range.load(std::memory_order_acquire) == nullptr || !PackEnabled() ||
        packed_slots.load(std::memory_order_acquire) == nullptr)
        return;
    // One call first: a pool whose largest free block is that large has that much free.
    // (EglantinePS5) With EDEN_SWAP_KEEPER_RUN_MIB above the mark the keeper goes on until the
    // largest free block is that run: it used to stop here once the block reached the mark, so a
    // run longer than the mark was never worked for. (0, or a run under the mark: as before.)
    const std::size_t run = EnvOr("EDEN_SWAP_KEEPER_RUN_MIB", 0) << 20;
    const auto total = sceKernelGetDirectMemorySize();
    std::int64_t start = 0;
    std::size_t largest = 0;
    if (total <= 0 || &sceKernelAvailableDirectMemorySize == nullptr ||
        sceKernelAvailableDirectMemorySize(0, total, SparseSlot, &start, &largest) != 0 || largest >= std::max(mark, run))
        return;
    // (EglantinePS5) EDEN_SWAP_KEEPER_RUN_ADJACENT (0: off; each time: per-title default): with
    // EDEN_SWAP_KEEPER_RUN_MIB, the same count also notes which pieces are free, for RunFirst.
    const bool run_adjacent = run != 0 && largest < run && EnvOr("EDEN_SWAP_KEEPER_RUN_ADJACENT", 0) != 0;
    const std::size_t free_pieces = run_adjacent ? PoolFreeMap() : PoolFreePieces();
    pool_free_seen.store(free_pieces, std::memory_order_relaxed);
    pool_free_seen_ns.store(SwapNow(), std::memory_order_release);
    static std::uint64_t below_since = 0; // the keeper's thread only
    // (EglantinePS5) EDEN_SWAP_KEEPER_RUN_MIB (0: off): the pool can hold the mark in 2 MiB pieces
    // and no run that long. A descriptor pool then fails and the thread that draws asks for memory
    // (Ocarina of Time, 2026-12-08: largest free block 4 MiB, one frame of 15 s). With the switch
    // the keeper carries on while the largest free block is under that run, up to twice the mark
    // in free pieces: pieces given back do not have to be adjacent, so the work has an end.
    const bool run_short = run != 0 && largest < run && free_pieces < 2 * mark;
    if (free_pieces >= mark && !run_short) {
        below_since = 0;
        return;
    }
    // Packing in memory at once. To the swap store, when it may at all (EDEN_SWAP_KEEPER=1), only
    // when the pool has stayed under the mark for 3 s or has a quarter of it left: a race start
    // takes 2 GB and gives half of it back within seconds.
    const bool may_write = EnvOr("EDEN_SWAP_KEEPER", 0) != 0; // (EglantinePS5) each time: per-title default
    const std::uint64_t now = SwapNow();
    if (below_since == 0) below_since = now;
    const bool write = may_write && (now - below_since >= 3'000'000'000ull || free_pieces < mark / 4);
    // (EglantinePS5) At most EDEN_SWAP_KEEPER_CHUNK_MIB (64) a call: the call holds pack_mutex, and
    // a failed allocation's request waits for it. Asked for the whole 768 MiB at once, the keeper
    // wrote 596 MiB in one call and Ocarina of Time's GPU thread waited 6 s for it.
    static const std::size_t chunk = EnvOr("EDEN_SWAP_KEEPER_CHUNK_MIB", 64) << 20;
    // (Over the mark for the run's sake: one chunk a call, or 64 MiB with the chunk off.)
    std::size_t want = free_pieces >= mark ? std::size_t{64} << 20 : mark + (std::size_t{256} << 20) - free_pieces;
    if (chunk != 0) want = std::min(want, chunk);
    // (The run the call works for: RunFirst puts the candidates that make it first.)
    keeper_run_pieces = run_adjacent && run_short ? (run + SparseSlot - 1) / SparseSlot : 0;
    (void)RecoverMemory(want, false, true, write ? 2 : 1);
    keeper_run_pieces = 0;
#endif
}
} // namespace

// Waits for the scanner if it is packing (the driver's allocations).
// (EglantinePS5, 5863e62) The heap's empty pieces go back too when that was not enough
// (headless/heap_arenas.inc; not for the heap's own requests, which hold its growth lock and use
// eden_memory_recover_try).
extern "C" [[gnu::weak]] std::size_t eden_heap_trim(void);
extern "C" std::size_t eden_memory_recover(std::size_t bytes) noexcept {
    std::size_t freed = RecoverMemory(bytes, true);
    if (freed < bytes && &eden_heap_trim != nullptr) freed += eden_heap_trim();
    return freed;
}
// (EglantinePS5, EDEN_RECOVER_DEADLINE_MS) The same with a time limit, for a caller that has a
// deadline of its own (Eden::Recovery::Retry, video_core/eden_recovery.cpp): `budget_ms` from now
// the call stops waiting for pack_mutex and packs or writes no further slot, and returns what went
// back so far. 0: no limit (eden_memory_recover). The limit is a length, not a time of day: the
// two sides need not share a clock.
extern "C" std::size_t eden_memory_recover_for(std::size_t bytes, std::uint64_t budget_ms) noexcept {
    if (budget_ms == 0) return eden_memory_recover(bytes);
    // (At most ten minutes: the product must not wrap, and a deadline of 0 would mean none.)
    const std::uint64_t deadline_ns = SwapNow() + std::min<std::uint64_t>(budget_ms, 600'000) * 1'000'000ull;
    std::size_t freed = RecoverMemory(bytes, true, true, 0, deadline_ns);
    if (freed < bytes && &eden_heap_trim != nullptr) freed += eden_heap_trim();
    return freed;
}
// Never waits: for the heap, which may hold its growth lock while the scanner allocates.
extern "C" std::size_t eden_memory_recover_try(std::size_t bytes) noexcept { return RecoverMemory(bytes, false); }
// What the pool has free in 2 MiB pieces, as the keeper counted it within the last half second; 0
// when it has not (the largest free block is then above the keeper's mark, and says enough).
// headless/performance.cpp tells the graphics caches: the driver takes memory in such pieces
// (tools/patch-radv-pieces.py), so the largest free block alone understates what it can have. After
// PS5_Lichii's driver, whose budget and available memory "count the whole shared pool, in 2 MiB
// pieces" (docs/ps5/levers.md there).
extern "C" std::size_t eden_pool_free_pieces(void) noexcept {
#ifdef PS5_NATIVE
    const std::uint64_t seen = pool_free_seen_ns.load(std::memory_order_acquire);
    if (seen == 0 || SwapNow() - seen > 500'000'000ull) return 0;
    return pool_free_seen.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}
// The swap store as numbers, for the crash report (a signal handler: plain reads, no lock): MiB it
// holds, MiB it may hold, MiB written this session, slots the budget refused, slots its size
// refused. Returns 0 while it is not opened, 1 when it is on, 2 when it is off.
extern "C" int eden_swap_numbers(unsigned long long numbers[5]) noexcept {
    numbers[0] = std::uint64_t{swap_count} * SwapUnit >> 20;
    numbers[1] = std::uint64_t{swap_limit} * SwapUnit >> 20;
    numbers[2] = swap_written.load(std::memory_order_relaxed) >> 20;
    numbers[3] = swap_denied_rate.load(std::memory_order_relaxed);
    numbers[4] = swap_full.load(std::memory_order_relaxed);
    return SwapSessionGateOn() && !swap_session_allowed.load(std::memory_order_relaxed)
               ? 2
               : swap_state.load(std::memory_order_relaxed);
}

// At each launch, before the game runs: whether its session may use the swap store (Settings >
// Performance > Swap file, or the game's own choice; headless/main.cpp).
extern "C" void eden_swap_session(int allowed) noexcept {
    if (allowed != 0) {
        swap_session_allowed.store(true, std::memory_order_release);
        // This game may use the store: a refusal of the game before is forgotten and the store is
        // as one not started, so SwapStart opens it for this game.
        if (swap_session_refused.exchange(false, std::memory_order_acq_rel)) {
            swap_state.store(0, std::memory_order_release);
            swap_off_why.store("not needed yet", std::memory_order_release);
        }
        return;
    }
    swap_session_allowed.store(false, std::memory_order_release);
    if (swap_state.load(std::memory_order_acquire) != 1) return;
    // This game's Swap file is off while the store the game before opened is still up: flush what
    // it wrote, stop its writer and give the files back. The lock keeps a pack out while the files
    // close; at a launch no game thread uses the store. A caller that holds the lock already (the
    // host's check does) would deadlock the one thread on itself: holding_pack says it is ours.
    {
        std::unique_lock lock{pack_mutex, std::defer_lock};
        if (!holding_pack) lock.lock();
        if (swap_writer != nullptr) {
            swap_writer->Stop();
            delete swap_writer;
            swap_writer = nullptr;
        }
        if (swap_store_fd >= 0) {
            (void)fsync(swap_store_fd);
            close(swap_store_fd);
            swap_store_fd = -1;
        }
        if (swap_index_fd >= 0) {
            (void)fsync(swap_index_fd);
            close(swap_index_fd);
            swap_index_fd = -1;
        }
        if (swap_hits_fd >= 0) {
            (void)fsync(swap_hits_fd);
            close(swap_hits_fd);
            swap_hits_fd = -1;
        }
    }
    swap_session_refused.store(true, std::memory_order_release);
    SwapOff("the Swap file is off");
}
// Whether the last driver's recovery left the swap store room for more pages (1) or full (0): what
// RecoverMemory reported, for the retry (Eglantine/src/video_core/eden_recovery.cpp).
extern "C" int eden_memory_recover_store_can_take() noexcept {
    return store_can_take.load(std::memory_order_relaxed);
}
// The store's written bytes this session, raw: the retry tells a try that wrote from one that did
// not, even under one MiB.
extern "C" unsigned long long eden_swap_written_bytes() noexcept {
    return swap_written.load(std::memory_order_relaxed);
}


// ---- What the guest's kernel tells the service ----

// Development switches (dev-settings cram=off, cram_scan=off, cram_dedup=off), before the guest's
// memory is taken.
void SetGuestMemoryService(bool on, bool scan, bool dedup) noexcept {
    service_requested.store(on, std::memory_order_relaxed);
    scan_requested.store(scan, std::memory_order_relaxed);
    dedup_requested.store(dedup, std::memory_order_relaxed);
}

// Settings > Performance > Compact memory (off unless chosen): written slots with many pages of
// zeroes keep only the others. It gives back more memory, and a game that writes such a slot again
// waits for it to be made whole (a fault and a 2 MiB copy, about 0.3 ms).
void SetGuestMemoryFine(bool on) noexcept {
    fine_requested.store(on, std::memory_order_relaxed);
}

// The guest's kernel hands pages out: they are committed now only without the service.
void CommitGuestMemoryOnHandOut(std::uint64_t offset, std::size_t bytes) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range != nullptr && range->promote) return;
    CommitGuestMemory(offset, bytes);
}

// The guest's kernel fills pages (`at` is the backing at `offset`). With the service, a fill with
// zeroes leaves Zero slots alone and gives whole Own or Shared slots back; anything else is written.
void ClearGuestMemory(std::uint8_t* at, std::uint64_t offset, std::size_t bytes, int fill) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr || !range->promote || fill != 0) {
        if (range != nullptr && !range->promote) CommitGuestMemory(offset, bytes);
        std::memset(at, fill, bytes); // (with the service, a write to a Zero slot promotes it)
        return;
    }
    const std::uint64_t end = offset + bytes;
    for (std::uint64_t cursor = offset; cursor < end;) {
        const std::size_t slot = static_cast<std::size_t>(cursor / SparseSlot);
        const std::uint64_t slot_end = (cursor / SparseSlot + 1) * SparseSlot;
        const std::uint64_t piece_end = std::min(end, slot_end);
        const bool whole = cursor % SparseSlot == 0 && piece_end == slot_end;
        if (whole) {
            LockSlot(*range, slot);
            const auto state = SlotState(*range, slot);
            if (state != SlotZero) {
                ReturnSlot(*range, slot);
                counters.returns_clear.fetch_add(1, std::memory_order_relaxed);
            }
            UnlockSlot(*range, slot, SlotZero);
        } else if (SlotState(*range, slot) != SlotZero) {
            std::memset(at + (cursor - offset), 0, static_cast<std::size_t>(piece_end - cursor));
        }
        cursor = piece_end;
    }
}

// A page the guest's kernel fills one at a time (optimized allocation): the same rule.
void FillGuestMemory(std::uint8_t* at, int fill, std::size_t bytes) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range != nullptr && range->promote && fill == 0) {
        const auto begin = range->begin.load(std::memory_order_relaxed);
        const auto address = reinterpret_cast<std::uintptr_t>(at);
        if (address >= begin && address < range->end && SlotState(*range, (address - begin) / SparseSlot) == SlotZero)
            return;
    }
    std::memset(at, fill, bytes);
}

// The guest's kernel freed pages (a free block of 2 MiB or more in its page heap): every slot they
// cover whole goes back. EDEN_GUEST_FREE_RETURN=0 keeps freed slots held until they are reused.
bool ReturnFreedSlots() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_GUEST_FREE_RETURN");
        return value == nullptr || value[0] != '0';
    }();
    return on;
}

void GuestMemoryFreed(std::uint64_t offset, std::size_t bytes) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr || !range->promote || bytes < SparseSlot || !ReturnFreedSlots()) return;
    const std::uint64_t first = (offset + SparseSlot - 1) / SparseSlot;
    const std::uint64_t last = (offset + bytes) / SparseSlot; // exclusive
    for (std::uint64_t slot = first; slot < last; ++slot) {
        LockSlot(*range, static_cast<std::size_t>(slot));
        if (SlotState(*range, static_cast<std::size_t>(slot)) != SlotZero) {
            ReturnSlot(*range, static_cast<std::size_t>(slot));
            counters.returns_free.fetch_add(1, std::memory_order_relaxed);
        }
        UnlockSlot(*range, static_cast<std::size_t>(slot), SlotZero);
    }
}

// The guest's kernel freed pages that do not make a free block of 2 MiB (a region's tail, a page
// group's blocks): GuestMemoryFreed never sees them, and the slot they sit in stays held whole.
// MKW unmaps ~1.7 GB in a 5-minute session in pieces of ~370 KiB, and ~640 MiB of it was never
// given back. Nothing in the guest can read freed pages (the kernel fills or hands them out again
// before use), so they are cleared where the slot has a block of its own; the scanner then gives
// back the slot (all zero) or its pages of zeroes (Fine). EDEN_GUEST_FREE_ZERO=0 leaves them.
bool ZeroFreedParts() noexcept {
    static const bool on = [] {
        const char* value = std::getenv("EDEN_GUEST_FREE_ZERO");
        return value == nullptr || value[0] != '0';
    }();
    return on;
}

void GuestMemoryFreedPart(std::uint64_t offset, std::size_t bytes) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr || !range->promote || bytes == 0 || !ZeroFreedParts()) return;
    const std::size_t slots = (range->end - range->begin.load(std::memory_order_relaxed)) / SparseSlot;
    freed_part_calls.fetch_add(1, std::memory_order_relaxed);
    for (std::uint64_t at = offset, end = offset + bytes; at < end;) {
        const std::size_t slot = static_cast<std::size_t>(at / SparseSlot);
        const std::uint64_t slot_end = std::min<std::uint64_t>(end, (at / SparseSlot + 1) * SparseSlot);
        if (slot >= slots) break;
        LockSlot(*range, slot);
        const std::uint8_t state = SlotState(*range, slot);
        if (state == SlotOwn) {
            std::memset(reinterpret_cast<void*>(SlotAddress(*range, slot) + at % SparseSlot), 0,
                        static_cast<std::size_t>(slot_end - at));
            freed_part_bytes.fetch_add(slot_end - at, std::memory_order_relaxed);
        }
        UnlockSlot(*range, slot, state);
        at = slot_end;
    }
}

// Host memory behind [offset, offset + bytes) of the guest's memory (the memory report splits it
// by the guest kernel's pools). Whole slots count 2 MiB, Fine slots their kept pages.
std::size_t GuestMemoryHeldIn(std::uint64_t offset, std::size_t bytes) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr || range->state == nullptr || bytes == 0) return 0;
    const std::size_t slots = (range->end - range->begin.load(std::memory_order_relaxed)) / SparseSlot;
    std::size_t held = 0;
    const std::size_t last = std::min<std::size_t>(slots, (offset + bytes + SparseSlot - 1) / SparseSlot);
    for (std::size_t slot = static_cast<std::size_t>(offset / SparseSlot); slot < last; ++slot) {
        const auto state = SlotState(*range, slot);
        if (state == SlotOwn || state == SlotShared || state == SlotIdle || state == SlotClean) held += SparseSlot;
        else if (state == SlotFine) held += FineKept(*range, slot) * FinePage;
    }
    return held;
}

// For the host checks: one scan pass now, and a slot's state (0 Zero, 1 Own, 2 Shared, -1 none).
void GuestMemoryScanNow() noexcept {
    if (SparseRange* const range = service_range.load(std::memory_order_acquire)) ScanPass(*range);
}
int GuestMemorySlotState(std::uint64_t offset) noexcept {
    SparseRange* const range = guest_range.load(std::memory_order_acquire);
    if (range == nullptr || range->state == nullptr) return -1;
    return SlotState(*range, static_cast<std::size_t>(offset / SparseSlot));
}

// ---- The 64-bit fastmem window (src/host_memory.cpp, Window64; backported from ProsperoEden) ----

// From a JIT fault in the window: shows the slot at `backing` (2 MiB aligned) at `window_at`. An Own
// slot shows its block, read-write when `writable`; a Zero or Shared slot shows its block read-only
// for a read. A write to a slot without a block of its own sets `promote` and shows nothing: the
// caller promotes it as a write to the backing would and asks again. False otherwise (the access
// then takes the page-table path).
bool AliasGuestSlot(std::uintptr_t backing, std::uintptr_t window_at, bool writable, bool write, bool* promote) noexcept {
#ifdef PS5_NATIVE
    auto* range = guest_range.load(std::memory_order_acquire);
    if (!range || !range->state || !range->aliases) return false;
    if (!window_seen.load(std::memory_order_relaxed)) window_seen.store(true, std::memory_order_relaxed);
    const std::uintptr_t begin = range->begin.load(std::memory_order_relaxed);
    if (backing < begin || backing >= range->end || (backing - begin) % SparseSlot || window_at % SparseSlot) return false;
    const std::size_t slot = (backing - begin) / SparseSlot;
    LockSlot(*range, slot);
    const std::uint8_t state = SlotState(*range, slot);
    std::int64_t physical = -1;
    if (state == SlotOwn) {
        physical = range->physical[slot];
    } else if (write || state == SlotPacked || state == SlotIdle) {
        *promote = true; // (a Packed or Idle slot is woken by any access, as through the backing)
    } else if (state == SlotZero) {
        physical = zero_block, writable = false;
    } else if (state == SlotShared || state == SlotClean) {
        physical = range->physical[slot], writable = false;
    }
    bool shown = false;
    if (physical >= 0) {
        const int protection = writable ? PROT_READ | PROT_WRITE : PROT_READ;
        const std::uintptr_t entry = window_at | (writable ? 0 : AliasReadOnly);
        std::uintptr_t* free_entry = nullptr;
        bool known = false;
        for (unsigned i = 0; i < AliasesPerSlot; ++i) {
            auto& alias = range->aliases[slot * AliasesPerSlot + i];
            if ((alias & ~AliasFlags) == window_at) {
                // Another core showed it first, or it shows it read-only or in pieces.
                known = true;
                shown = alias == entry || (MapSlot(window_at, protection, physical) && ((alias = entry), true));
                break;
            }
            if (!alias && !free_entry) free_entry = &alias;
        }
        if (!known && free_entry && MapSlot(window_at, protection, physical)) {
            *free_entry = entry;
            shown = true;
            aliases_made.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!shown) aliases_refused.fetch_add(1, std::memory_order_relaxed);
    UnlockSlot(*range, slot, state);
    return shown;
#else
    (void)backing, (void)window_at, (void)writable, (void)write, (void)promote;
    return false; // the host's guest memory is private: nothing to alias
#endif
}

// From a JIT fault in a window region that cannot show a whole block (not on a 2 MiB boundary of the
// backing, or partly protected): shows the 16 KiB at `backing` of an Own slot at `at`, inside the
// window region `region_at`. The slot's entry names the whole region, so any change of the slot voids
// it. A write to a slot that is not Own sets `promote`, as for AliasGuestSlot.
bool AliasGuestPage(std::uintptr_t backing, std::uintptr_t at, std::uintptr_t region_at, bool writable, bool write,
                    bool* promote) noexcept {
#ifdef PS5_NATIVE
    auto* range = guest_range.load(std::memory_order_acquire);
    if (!range || !range->state || !range->aliases) return false;
    if (!window_seen.load(std::memory_order_relaxed)) window_seen.store(true, std::memory_order_relaxed);
    const std::uintptr_t begin = range->begin.load(std::memory_order_relaxed);
    if (backing < begin || backing >= range->end || (backing - begin) % FinePage || at % FinePage) return false;
    const std::size_t slot = (backing - begin) / SparseSlot;
    LockSlot(*range, slot);
    const std::uint8_t state = SlotState(*range, slot);
    bool shown = false;
    // A Zero slot shows the zero block and a Shared one its shared block, read-only; a write there
    // promotes the slot first (the caller). A Fine slot keeps its pages apart: not shown.
    const std::size_t offset = backing - SlotAddress(*range, slot);
    std::int64_t physical = -1;
    if (state == SlotOwn || (!write && (state == SlotShared || state == SlotClean))) {
        physical = range->physical[slot] >= 0 ? range->physical[slot] + std::int64_t(offset) : -1;
    } else if (!write && state == SlotZero) {
        physical = zero_block + std::int64_t(offset);
    } else if (write || state == SlotPacked || state == SlotIdle) {
        *promote = true;
    }
    if (state != SlotOwn) writable = false;
    if (physical >= 0) {
        std::uintptr_t* entry = nullptr;
        bool known = false;
        for (unsigned i = 0; i < AliasesPerSlot && !known; ++i) {
            auto& alias = range->aliases[slot * AliasesPerSlot + i];
            if ((alias & ~AliasFlags) == region_at) entry = &alias, known = true;
            else if (!alias && !entry) entry = &alias;
        }
        void* address = reinterpret_cast<void*>(at);
        if (entry && sceKernelMapDirectMemory(&address, FinePage, writable ? PROT_READ | PROT_WRITE : PROT_READ, MAP_FIXED,
                                              physical, FinePage) == 0 && address == reinterpret_cast<void*>(at)) {
            if (!known) aliases_made.fetch_add(1, std::memory_order_relaxed);
            *entry = region_at | AliasSmall;
            shown = true;
        }
    }
    if (!shown) aliases_refused.fetch_add(1, std::memory_order_relaxed);
    UnlockSlot(*range, slot, state);
    return shown;
#else
    (void)backing, (void)at, (void)region_at, (void)writable, (void)write, (void)promote;
    return false;
#endif
}

// The window region at `window_at` no longer shows the slot at `backing` (guest unmap, protection).
// True when it did.
bool DropGuestAlias(std::uintptr_t backing, std::uintptr_t window_at) noexcept {
    auto* range = guest_range.load(std::memory_order_acquire);
    if (!range || !range->state || !range->aliases) return false;
    if (!window_seen.load(std::memory_order_relaxed)) window_seen.store(true, std::memory_order_relaxed);
    const std::uintptr_t begin = range->begin.load(std::memory_order_relaxed);
    if (backing < begin || backing >= range->end) return false;
    const std::size_t slot = (backing - begin) / SparseSlot;
    bool dropped = false;
    LockSlot(*range, slot);
    for (unsigned i = 0; i < AliasesPerSlot; ++i)
        if (auto& alias = range->aliases[slot * AliasesPerSlot + i]; alias && (alias & ~AliasFlags) == window_at) {
            VoidWindowRegion(window_at);
            alias = 0;
            dropped = true;
            aliases_dropped.fetch_add(1, std::memory_order_relaxed);
        }
    UnlockSlot(*range, slot, SlotState(*range, slot));
    return dropped;
}

void GuestAliasCounts(std::uint64_t* made, std::uint64_t* dropped, std::uint64_t* refused) noexcept {
    *made = aliases_made.load(std::memory_order_relaxed);
    *dropped = aliases_dropped.load(std::memory_order_relaxed);
    *refused = aliases_refused.load(std::memory_order_relaxed);
}
