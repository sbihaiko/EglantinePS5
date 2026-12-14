// SPDX-License-Identifier: GPL-3.0-or-later
// The guest's memory service (src/memory_pages.cpp).
//
// The guest's kernel announces each range it hands to the guest before the guest writes it
// (kernel.cpp). A slot the announced range covers has real memory behind it from then on, so the
// write is legal whatever signal handlers the process has installed. The fixtures that stand in
// for the kernel announce the pages they map the same way.
#pragma once

#include <cstddef>
#include <cstdint>

namespace Common {

/// Gives the guest's memory behind [offset, offset + bytes) real slots now, as the kernel does for
/// each range it hands out.
void CommitGuestMemory(std::uint64_t offset, std::size_t bytes) noexcept;

} // namespace Common
