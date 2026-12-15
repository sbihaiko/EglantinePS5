// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 AudioOut stream readiness (EDEN_PS5_SYSMIX_READY, issue #172).
//
// Eden::AudioStream did not override SinkStream::IsReady(), whose base returns false. nx2
// SysmixOutput::Open requires the host stream to be ready and returns ResultOperationFailed
// (0x499, printed 2153-0002) otherwise, which makes the guest call SetTerminateResult and abort.
// The switch is read once at start and defaults off: only "1" reports an open, healthy AudioOut
// stream ready. This header holds the pure decision so host tests can reach it.
#pragma once
#include <string_view>

namespace Eden::AudioOut {

inline constexpr const char* kSwitch = "EDEN_PS5_SYSMIX_READY";

// Exact "1" turns the switch on; unset or any other value leaves it off.
inline bool SwitchEnabled(const char* value) noexcept {
    return value != nullptr && std::string_view{value} == "1";
}

inline bool StreamReady(bool switch_enabled, int handle, bool failed) noexcept {
    return switch_enabled && handle >= 0 && !failed;
}

} // namespace Eden::AudioOut
