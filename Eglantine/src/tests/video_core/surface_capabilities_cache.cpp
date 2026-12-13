// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <initializer_list>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "video_core/renderer_vulkan/vk_surface_capabilities_cache.h"

namespace {

VkSurfaceCapabilitiesKHR Capabilities(u32 width, u32 height) {
    VkSurfaceCapabilitiesKHR capabilities{};
    capabilities.currentExtent = {width, height};
    capabilities.maxImageExtent = {width, height};
    return capabilities;
}

VkSurfaceKHR Surface(std::uintptr_t value) {
    return reinterpret_cast<VkSurfaceKHR>(value);
}

} // Anonymous namespace

TEST_CASE("The surface capabilities cache returns the cached values",
          "[video_core][surface_capabilities_cache]") {
    Vulkan::SurfaceCapabilitiesCache cache{true};
    const VkSurfaceKHR surface = Surface(1);
    int queries = 0;
    const auto first = [&](VkSurfaceKHR, VkSurfaceCapabilitiesKHR& capabilities) {
        ++queries;
        capabilities = Capabilities(1920, 1080);
        return VK_SUCCESS;
    };

    const auto& entry = cache.Get(surface, first);
    REQUIRE(entry.valid);
    REQUIRE(entry.capabilities.currentExtent.width == 1920);
    REQUIRE(queries == 1);

    // The surface would answer differently now, but the cache does not ask it again.
    const auto second = [&](VkSurfaceKHR, VkSurfaceCapabilitiesKHR& capabilities) {
        ++queries;
        capabilities = Capabilities(1280, 720);
        return VK_SUCCESS;
    };
    const auto& cached = cache.Get(surface, second);
    REQUIRE(cached.capabilities.currentExtent.width == 1920);
    REQUIRE(queries == 1);
}

TEST_CASE("The surface capabilities cache queries again after each invalidation",
          "[video_core][surface_capabilities_cache]") {
    Vulkan::SurfaceCapabilitiesCache cache{true};
    const VkSurfaceKHR surface = Surface(1);
    u32 width = 1920;
    int queries = 0;
    const auto query = [&](VkSurfaceKHR, VkSurfaceCapabilitiesKHR& capabilities) {
        ++queries;
        capabilities = Capabilities(width, 1080);
        return VK_SUCCESS;
    };

    REQUIRE(cache.Get(surface, query).capabilities.currentExtent.width == 1920);
    REQUIRE(queries == 1);
    // Swapchain::Create invalidates for a surface that is created, resized, or changes format or
    // color space; each of those asks the surface again.
    for (const u32 next : {1280u, 1600u, 2560u, 3840u}) {
        width = next;
        cache.Invalidate();
        REQUIRE(cache.Get(surface, query).capabilities.currentExtent.width == next);
    }
    REQUIRE(queries == 5);
}

TEST_CASE("The surface capabilities cache keeps the answer of each surface",
          "[video_core][surface_capabilities_cache]") {
    Vulkan::SurfaceCapabilitiesCache cache{true};
    int queries = 0;
    const auto query = [&](VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR& capabilities) {
        ++queries;
        capabilities =
            Capabilities(static_cast<u32>(reinterpret_cast<std::uintptr_t>(surface)), 1080);
        return VK_SUCCESS;
    };

    REQUIRE(cache.Get(Surface(1), query).capabilities.currentExtent.width == 1);
    REQUIRE(cache.Get(Surface(1), query).capabilities.currentExtent.width == 1);
    REQUIRE(queries == 1);
    // A new surface is not described by the old surface's answer: the cache asks again.
    REQUIRE(cache.Get(Surface(2), query).capabilities.currentExtent.width == 2);
    REQUIRE(queries == 2);
}

TEST_CASE("A failed surface capabilities query keeps the cached values",
          "[video_core][surface_capabilities_cache]") {
    Vulkan::SurfaceCapabilitiesCache cache{true};
    const VkSurfaceKHR surface = Surface(1);
    const auto good = [](VkSurfaceKHR, VkSurfaceCapabilitiesKHR& capabilities) {
        capabilities = Capabilities(1920, 1080);
        return VK_SUCCESS;
    };
    REQUIRE(cache.Get(surface, good).capabilities.currentExtent.height == 1080);

    cache.Invalidate();
    bool queried = false;
    const auto fail = [&](VkSurfaceKHR, VkSurfaceCapabilitiesKHR& capabilities) {
        queried = true;
        capabilities = Capabilities(0, 0);
        return VK_ERROR_SURFACE_LOST_KHR;
    };
    const auto& entry = cache.Get(surface, fail);
    REQUIRE(queried);
    REQUIRE(entry.valid);
    REQUIRE(entry.capabilities.currentExtent.width == 1920);
    REQUIRE(entry.capabilities.currentExtent.height == 1080);
}

TEST_CASE("A surface capabilities cache with no answer stays invalid after a failed query",
          "[video_core][surface_capabilities_cache]") {
    Vulkan::SurfaceCapabilitiesCache cache{true};
    const auto fail = [](VkSurfaceKHR, VkSurfaceCapabilitiesKHR&) {
        return VK_ERROR_SURFACE_LOST_KHR;
    };
    REQUIRE_FALSE(cache.Get(Surface(1), fail).valid);
}
