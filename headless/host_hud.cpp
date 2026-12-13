// SPDX-License-Identifier: GPL-3.0-or-later
// The host test build with the Vulkan renderer (EDEN_HOST_VULKAN, CI's lavapipe job, #62). The
// desktop renderer reads the HUD (renderer_vulkan.cpp and present/window_adapt_pass.cpp), and the
// console defines those two calls in graphics.cpp, which draws its window through the PS5 SDK and
// cannot compile for the host. The host build presents no frame and draws no HUD, so the counter
// stays still and the reading stays empty.
#include "hud.h"

/// The Vulkan scheduler asks its frontend whether the notify-one handoff experiment is on
/// (vk_scheduler.cpp). The console answers it in tools/linux/port-support.cpp, which this host
/// build does not link; the host tests run the desktop scheduler's standard notify-all path.
extern "C" bool eden_vulkan_handoff_enabled() {
    return false;
}

namespace Eden {
void CountPresentedFrame() {}
HudSnapshot GetVulkanHud() {
    return HudSnapshot{};
}
} // namespace Eden
