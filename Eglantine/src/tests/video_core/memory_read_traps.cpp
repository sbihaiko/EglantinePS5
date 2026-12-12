// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cstdlib>
#include <optional>
#include <string>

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

// The page size of the table SetupProcessMemory makes: Resize(20, 12) gives 4 KiB pages.
constexpr u64 PageSize = u64{1} << 12;

void SetupProcessMemory(Core::System& system, Kernel::KProcess& process, u64 vaddr, u64 size,
                        u64 dram_offset) {
    auto& table = process.GetPageTable().GetImpl();
    table.Resize(20, 12);
    auto& memory = process.GetMemory();
    memory.SetCurrentPageTable(process);
    // ReadTrapsEnabled() needs a fastmem arena. SetCurrentPageTable() gives a test process none,
    // so name the device memory's view directly. The host-tests runner reserves no fastmem view
    // (HostMemory::HostMemory sets virtual_base to null when Init fails), so name the backing
    // base there: its protection calls return at once, and this test reads the trap bookkeeping,
    // not the host's page protection. Fail the test when neither base exists: a null arena would
    // make every arming call return early and mask the bookkeeping.
    auto& buffer = system.DeviceMemory().buffer;
    table.fastmem_arena = buffer.VirtualBasePointer();
    if (table.fastmem_arena == nullptr) {
        table.fastmem_arena = buffer.BackingBasePointer();
    }
    REQUIRE(table.fastmem_arena != nullptr);
    memory.MapMemoryRegion(table, vaddr, size, Core::DramMemoryMap::Base + dram_offset,
                           Common::MemoryPermission::ReadWrite, false);
}

} // namespace

TEST_CASE("Memory keeps armed read traps across a recache and a remap, and forgets them on unmap",
          "[core][memory][read_traps]") {
    ScopedSystemTestContext context;
    // EDEN_NX2_READ_TRAP_RETENTION is off by default: arm it the way a user does, through the
    // environment and the central switch read, and restore both afterwards.
    const char* const prev_env = std::getenv("EDEN_NX2_READ_TRAP_RETENTION");
    const std::optional<std::string> prev_env_value =
        prev_env != nullptr ? std::optional<std::string>{prev_env} : std::nullopt;
    setenv("EDEN_NX2_READ_TRAP_RETENTION", "1", 1);
    VideoCore::PortSwitches::ReadSwitch();
    const bool prev_reactive = Settings::values.use_reactive_flushing.GetValue();
    const bool prev_force = Settings::values.force_reactive_flushing;
    const auto prev_backend = Settings::values.cpu_backend.GetValue();
    SCOPE_EXIT {
        if (prev_env_value) {
            setenv("EDEN_NX2_READ_TRAP_RETENTION", prev_env_value->c_str(), 1);
        } else {
            unsetenv("EDEN_NX2_READ_TRAP_RETENTION");
        }
        VideoCore::PortSwitches::ReadSwitch();
        Settings::values.use_reactive_flushing.SetValue(prev_reactive);
        Settings::values.force_reactive_flushing = prev_force;
        Settings::values.cpu_backend.SetValue(prev_backend);
    };
    REQUIRE(VideoCore::PortSwitches::ReadTrapRetention());
    // The host read traps replace reactive flushing, so arming needs the flush off.
    Settings::values.use_reactive_flushing.SetValue(false);
    Settings::values.force_reactive_flushing = false;
    Settings::values.cpu_backend.SetValue(Settings::CpuBackend::Dynarmic);
    REQUIRE_FALSE(Settings::ReactiveFlushing());

    Core::System system;
    system.Initialize();
    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };

    constexpr u64 base = 0x4000;
    SetupProcessMemory(system, process, base, PageSize * 2, 0x10000);
    auto& memory = process.GetMemory();
    auto& table = process.GetPageTable().GetImpl();

    INFO("arena " << static_cast<const void*>(table.fastmem_arena) << ", reactive flushing "
                  << Settings::ReactiveFlushing() << ", page type "
                  << static_cast<int>(table.entries.GetUnchecked(base >> 12).Type()));
    memory.RasterizerMarkRegionCached(base, PageSize * 2, true);
    memory.RasterizerArmReadTraps(base + PageSize, PageSize);
    REQUIRE_FALSE(memory.IsReadTrapArmed(base, PageSize));
    REQUIRE(memory.IsReadTrapArmed(base + PageSize, PageSize));

    // Temporarily uncaching (e.g. when a CPU write untracks the page) must not discard armed read
    // traps for GPU-modified data that has not been downloaded yet.
    memory.RasterizerMarkRegionCached(base, PageSize * 2, false);
    memory.RasterizerMarkRegionCached(base, PageSize * 2, true);
    REQUIRE_FALSE(memory.IsReadTrapArmed(base, PageSize));
    REQUIRE(memory.IsReadTrapArmed(base + PageSize, PageSize));

    // Mapping the region again while it is mapped must not discard the traps either: the map
    // resets the pages' host protection, so the trap must stay armed and keep that protection.
    memory.MapMemoryRegion(table, base, PageSize * 2, Core::DramMemoryMap::Base + 0x10000,
                           Common::MemoryPermission::ReadWrite, false);
    REQUIRE(memory.IsReadTrapArmed(base + PageSize, PageSize));

    // Unmapping the guest VMA itself still forgets armed read traps.
    memory.UnmapRegion(table, base, PageSize * 2, false);
    REQUIRE_FALSE(memory.IsReadTrapArmed(base + PageSize, PageSize));
}
