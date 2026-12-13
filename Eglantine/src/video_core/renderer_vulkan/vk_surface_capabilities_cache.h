// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdlib>

#include <vulkan/vulkan_core.h>

namespace Vulkan {

/// Reads EDEN_CACHE_SURFACE_CAPS once; the cache is off by default. With it off the presenter
/// queries the surface capabilities on every acquire, as it did before the switch existed.
inline bool CacheSurfaceCapabilitiesFromEnvironment() {
    static const bool enabled = [] {
        const char* value = std::getenv("EDEN_CACHE_SURFACE_CAPS");
        return value != nullptr && value[0] == '1';
    }();
    return enabled;
}

/// Caches the surface capabilities the presenter reads on every acquire. A surface's answer
/// changes only when the surface is created or resized, or its format or color space changes, so
/// Swapchain::Create invalidates the cache on those events and primes it with the answer that
/// creation reads. A failed query keeps the answer the surface already gave, so the presenter
/// does not lose it when an acquire-time query fails.
class SurfaceCapabilitiesCache {
public:
    /// The last answer a surface gave. `valid` is false until the first successful query.
    struct Entry {
        VkSurfaceCapabilitiesKHR capabilities{};
        bool valid{};
    };

    explicit SurfaceCapabilitiesCache(bool enabled_ = false) : enabled{enabled_} {}

    bool Enabled() const {
        return enabled;
    }

    /// Returns the cached answer for `surface`, querying it when the cache holds none, the
    /// surface changed, or Invalidate was called since. `query` returns the Vulkan result and
    /// fills the structure; a failed query changes nothing, so the cached values stay.
    /// One answer is kept: the swapchain presents to one surface at a time, and a new surface
    /// starts empty because the old surface's answer does not describe it.
    template <typename Query>
    const Entry& Get(VkSurfaceKHR surface, Query&& query) {
        if (surface != cached_surface) {
            entry = {};
            cached_surface = surface;
            needs_query = true;
        }
        if (needs_query) {
            VkSurfaceCapabilitiesKHR capabilities{};
            if (query(surface, capabilities) == VK_SUCCESS) {
                entry.capabilities = capabilities;
                entry.valid = true;
                needs_query = false;
            } else if (entry.valid) {
                // Keep the values the surface already gave; the next change queries again, so a
                // failing surface is not queried on every acquire.
                needs_query = false;
            }
        }
        return entry;
    }

    /// The surface was created or resized, or its format or color space changed: the next Get
    /// queries the driver again.
    void Invalidate() {
        needs_query = true;
    }

    /// The answer the swapchain creation just read, so the first acquire for it does not query
    /// the surface again.
    void Store(VkSurfaceKHR surface, const VkSurfaceCapabilitiesKHR& capabilities) {
        cached_surface = surface;
        entry.capabilities = capabilities;
        entry.valid = true;
        needs_query = false;
    }

private:
    const bool enabled;
    Entry entry;
    VkSurfaceKHR cached_surface{};
    bool needs_query{false};
};

} // namespace Vulkan
