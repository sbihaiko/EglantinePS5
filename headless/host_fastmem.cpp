// SPDX-License-Identifier: GPL-3.0-or-later
// The full host test target uses the desktop HostMemory (Eglantine/src/common/host_memory.cpp)
// instead of the port's windowed allocator. The core still calls the fastmem selectors through
// src/fastmem.h when EDEN_A32_FASTMEM is set, and the A64 JIT asks for the window base; with no
// port window there is no 64-bit window base and the page-table path serves the guest.
#include "../src/fastmem.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace {
std::atomic<bool> window_requested{false};
// Eden's desktop core enables fastmem for 64-bit applications; match it in the host tests.
std::atomic<bool> window64_requested{true};
} // namespace

namespace Eden::Fastmem {

void Request(bool enabled) noexcept {
    window_requested.store(enabled, std::memory_order_relaxed);
}

bool Requested() noexcept {
    return window_requested.load(std::memory_order_relaxed);
}

void RequestA64(bool enabled) noexcept {
    window64_requested.store(enabled, std::memory_order_relaxed);
}

bool RequestedA64() noexcept {
    return window64_requested.load(std::memory_order_relaxed);
}

std::uint64_t Window64Base() noexcept {
    return 0;
}

void Window64Report(char* out, std::size_t size) noexcept {
    if (out != nullptr && size != 0) {
        out[0] = '\0';
    }
}

Stats WindowStats() noexcept {
    return {};
}

// The Linux A32 fastmem build gets this from headless/fastmem_handler.cpp.
#if !defined(EDEN_A32_FASTMEM) || !defined(__linux__)
std::uint64_t Faults() noexcept {
    return 0;
}
#endif

} // namespace Eden::Fastmem
