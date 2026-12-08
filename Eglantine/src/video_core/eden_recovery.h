// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Eden PS5 port: one device allocation that failed asks the guest memory service for memory back
// and tries again (Eden::Recovery::Retry). The allocator uses it for images and buffers; the
// wrapper uses it for the raw calls the emulator makes itself, such as a descriptor pool.
//
// The service gives back only memory nothing has touched for a while, so the retry waits between
// tries: 50 ms when nothing came back, 10 ms when less than was asked did. It stops after 4 s by
// the clock or after 8 tries that brought all they asked for (an allocation that still fails then
// does not fail for want of memory in the pool). The full reasoning is on the definition.

#include <cstdint>
#include <functional>

#include <vulkan/vulkan_core.h>

namespace Eden::Recovery {

/// Tries `allocate` again while it answers VK_ERROR_OUT_OF_DEVICE_MEMORY, asking `bytes` back
/// from the guest memory service between tries. Returns the last result. A no-op outside PS5.
VkResult Retry(VkResult result, std::uint64_t bytes,
               const std::function<VkResult()>& allocate) noexcept;

} // namespace Eden::Recovery
