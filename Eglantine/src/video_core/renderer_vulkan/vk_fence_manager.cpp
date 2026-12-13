#include "performance.h"
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <source_location>

#include "common/logging.h"
#include "video_core/gpu_split.h"
#include "video_core/nx2_port_switches.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#include "video_core/renderer_vulkan/vk_fence_manager.h"
#include "video_core/renderer_vulkan/vk_query_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/vulkan_common/vulkan_device.h"

namespace Vulkan {

InnerFence::InnerFence(Scheduler& scheduler_, bool is_stubbed_)
    : FenceBase{is_stubbed_}, scheduler{scheduler_} {}

InnerFence::~InnerFence() = default;

void InnerFence::Queue() {
    if (is_stubbed) {
        return;
    }
    // Get the current tick so we can wait for it
    wait_tick = scheduler.CurrentTick();
    // The cause names this site in EDEN_NX2_SUBMIT_SITES and the GPU profile while the report is
    // on. With it off, the profile's Submits line keeps the cause it had ("-").
    const char* const cause = SubmitSitesEnabled() ? "fence queue" : nullptr;
    if (!scheduler.DeferFlush(cause)) {
        scheduler.Flush({}, {}, std::source_location::current(), cause);
    }
}

bool InnerFence::IsSignaled() const {
    if (is_stubbed) {
        return true;
    }
    return scheduler.IsFree(wait_tick);
}

void InnerFence::Wait() {
    if (is_stubbed) {
        return;
    }
    // A deferred fence flush (Scheduler::DeferFlush) may not be submitted yet. Only the
    // split's back may submit; other threads (the fencing thread) ask it to and wait. If the back
    // has stopped, nothing else uses the scheduler and Wait below submits it.
    const bool owns_scheduler = VideoCore::PortSwitches::Phase12()
                                    ? VideoCommon::GpuSplit::OwnsScheduler()
                                    : VideoCommon::GpuSplit::OnBackThread();
    if (!scheduler.IsSubmitted(wait_tick) && VideoCommon::GpuSplit::Get().Active() &&
        !owns_scheduler && scheduler.WaitSubmitted(wait_tick)) {
        scheduler.GetMasterSemaphore().Wait(wait_tick);
        return;
    }
    { auto timer = Eden::Performance::VulkanTimer(6); scheduler.Wait(wait_tick); }
}

FenceManager::FenceManager(VideoCore::RasterizerInterface& rasterizer_, Tegra::GPU& gpu_,
                           TextureCache& texture_cache_, BufferCache& buffer_cache_,
                           QueryCache& query_cache_, const Device& device_, Scheduler& scheduler_)
    : GenericFenceManager{rasterizer_, gpu_, texture_cache_, buffer_cache_, query_cache_},
      scheduler{scheduler_} {}

FenceManager::~FenceManager() {
    StopFenceThread();
}

Fence FenceManager::CreateFence(bool is_stubbed) {
    return std::make_shared<InnerFence>(scheduler, is_stubbed);
}

void FenceManager::QueueFence(Fence& fence) {
    fence->Queue();
}

bool FenceManager::IsFenceSignaled(Fence& fence) const {
    return fence->IsSignaled();
}

void FenceManager::WaitFence(Fence& fence) {
    fence->Wait();
}

void FenceManager::SubmitDeferredWork() {
    if (VideoCore::PortSwitches::Phase12() ? VideoCommon::GpuSplit::OwnsScheduler()
                                           : VideoCommon::GpuSplit::OnBackThread()) {
        scheduler.FlushDeferred("fence wait");
    }
}

void FenceManager::SubmitDelayedFenceWork() {
    // EDEN_NX2_FENCE_KICK_DEFER=1 (issue #115): a fence delayed by setting leaves its submission
    // to the flush window (Scheduler::DeferFlush) instead of submitting it at once. Ocarina of
    // Time delays every fence that writes a query report, so the window never batched them. The
    // fencing thread asks the back for the submission when it waits for the fence
    // (InnerFence::Wait, Scheduler::WaitSubmitted), and the back serves it between ring entries
    // or before it sleeps. A forced wait still submits for itself (WaitPendingFences).
    static const bool defer = [] {
        const char* const value = std::getenv("EDEN_NX2_FENCE_KICK_DEFER");
        const bool on = value != nullptr && std::strtol(value, nullptr, 10) != 0;
        if (on) {
            std::fprintf(stderr, "EDEN_NX2_FENCE_KICK_DEFER=%s\n", value);
        }
        return on;
    }();
    // The new causes name the two kicks in EDEN_NX2_SUBMIT_SITES and the GPU profile. With both
    // switches off, keep the cause this path had through SubmitDeferredWork ("fence wait"), so
    // the profile's Submits lines do not change.
    const bool named = defer || SubmitSitesEnabled();
    const char* const cause =
        named ? (VideoCore::g_signaling_query_report_fence ? "fence kick (query report)"
                                                          : "fence kick (setting)")
              : "fence wait";
    // With the switch on, leave the submission to the flush window (Scheduler::DeferFlush), which
    // sets flush_pending so the back serves it before it sleeps or when another thread asks. If
    // the window has passed or the caller is not the back, DeferFlush declines and the submit
    // below runs, as it does with the switch off.
    if (defer && scheduler.DeferFlush(cause)) {
        return;
    }
    if (VideoCore::PortSwitches::Phase12() ? VideoCommon::GpuSplit::OwnsScheduler()
                                           : VideoCommon::GpuSplit::OnBackThread()) {
        scheduler.FlushDeferred(cause);
    }
}

} // namespace Vulkan
