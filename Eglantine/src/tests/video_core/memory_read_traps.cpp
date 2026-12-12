// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>

#include <catch2/catch_test_macros.hpp>

#include "common/page_table.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/nx2_port_switches.h"

namespace {

void SetupProcessMemory(Core::System& system, Kernel::KProcess& process, u64 vaddr, u64 size,
                        u64 dram_offset) {
    auto& table = process.GetPageTable().GetImpl();
    table.Resize(20, 12);
    auto& memory = process.GetMemory();
    memory.SetCurrentPageTable(process);
    // ReadTrapsEnabled() needs a fastmem arena. SetCurrentPageTable() gives a test process none,
    // so name the device memory's view directly. A host that cannot reserve that view still runs
    // the trap bookkeeping: its protection calls return at once, and this test reads the
    // bookkeeping, not the host's page protection.
    auto& buffer = system.DeviceMemory().buffer;
    table.fastmem_arena = buffer.VirtualBasePointer();
    if (table.fastmem_arena == nullptr) {
        table.fastmem_arena = buffer.BackingBasePointer();
    }
    memory.MapMemoryRegion(table, vaddr, size, Core::DramMemoryMap::Base + dram_offset,
                           Common::MemoryPermission::ReadWrite, false);
}

} // namespace

TEST_CASE("Memory keeps armed read traps across uncache and recache and forgets them on unmap",
          "[core][memory][read_traps]") {
    ScopedSystemTestContext context;
    // EDEN_NX2_READ_TRAP_RETENTION is off by default: the test turns on the path it checks.
    const bool prev_retention = VideoCore::PortSwitches::g_read_trap_retention.exchange(
        true, std::memory_order_relaxed);
    const bool prev_reactive = Settings::values.use_reactive_flushing.GetValue();
    const bool prev_force = Settings::values.force_reactive_flushing;
    const auto prev_backend = Settings::values.cpu_backend.GetValue();
    SCOPE_EXIT {
        VideoCore::PortSwitches::g_read_trap_retention.store(prev_retention,
                                                             std::memory_order_relaxed);
        Settings::values.use_reactive_flushing.SetValue(prev_reactive);
        Settings::values.force_reactive_flushing = prev_force;
        Settings::values.cpu_backend.SetValue(prev_backend);
    };
    // The host read traps replace reactive flushing, so arming needs the flush off.
    Settings::values.use_reactive_flushing.SetValue(false);
    Settings::values.force_reactive_flushing = false;
    Settings::values.cpu_backend.SetValue(Settings::CpuBackend::Dynarmic);

    Core::System system;
    system.Initialize();
    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };

    constexpr u64 base = 0x4000;
    constexpr u64 page_size = Core::Memory::LICHII_PAGESIZE;
    SetupProcessMemory(system, process, base, page_size * 2, 0x10000);
    auto& memory = process.GetMemory();
    auto& table = process.GetPageTable().GetImpl();

    INFO("arena " << static_cast<const void*>(table.fastmem_arena) << ", reactive flushing "
                  << Settings::ReactiveFlushing() << ", page type "
                  << static_cast<int>(table.entries.GetUnchecked(base >> 12).Type()));
    memory.RasterizerMarkRegionCached(base, page_size * 2, true);
    memory.RasterizerArmReadTraps(base + page_size, page_size);
    REQUIRE_FALSE(memory.IsReadTrapArmed(base, page_size));
    REQUIRE(memory.IsReadTrapArmed(base + page_size, page_size));

    // Temporarily uncaching (e.g. when a CPU write untracks the page) must not discard armed read
    // traps for GPU-modified data that has not been downloaded yet.
    memory.RasterizerMarkRegionCached(base, page_size * 2, false);
    memory.RasterizerMarkRegionCached(base, page_size * 2, true);
    REQUIRE_FALSE(memory.IsReadTrapArmed(base, page_size));
    REQUIRE(memory.IsReadTrapArmed(base + page_size, page_size));

    // Unmapping the guest VMA itself still forgets armed read traps.
    memory.UnmapRegion(table, base, page_size * 2, false);
    REQUIRE_FALSE(memory.IsReadTrapArmed(base + page_size, page_size));
}
