// SPDX-License-Identifier: GPL-3.0-or-later
// The loading fades (EDEN_LOADING_FADE; issue #224): the fade from black into the loading screen,
// the one settle movement of the featured card and the fade out into the first game frame. The
// timing lives here so host tests can reach it. The switch is read once at start and is off by
// default; off, the loading screen keeps the shader's own fade-in and is cut at the first game
// frame. Reduced motion (Settings > Accessibility) removes the settle movement and keeps the fades.
#pragma once

#include "env_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace Eden::LoadingFade {

inline constexpr const char* kSwitch = "EDEN_LOADING_FADE";
inline constexpr double kBaseFadeInSeconds = 0.5; // loading_scene.glsl's fade-in with the switch off
inline constexpr double kFadeInSeconds = 0.8;
inline constexpr double kSettlePixels = 12.0;
inline constexpr double kSettleSeconds = 0.35;
inline constexpr double kFadeOutSeconds = 0.4;
inline constexpr double kCalmSeconds = 1000.0; // added to the loading time for reduced motion (loading_scene.glsl)

inline bool SwitchEnabled(const char* value) {
    return EnvFile::Truthy(value);
}

/// Whether EDEN_LOADING_FADE was on when the app started.
inline bool Enabled() {
    static const bool on = SwitchEnabled(std::getenv(kSwitch));
    return on;
}

/// Seconds the loading screen takes to arrive from black.
inline double FadeInSeconds(bool enabled) {
    return enabled ? kFadeInSeconds : kBaseFadeInSeconds;
}

/// Pixels the featured card sits off its rest place, `seconds` after loading began. It eases
/// to rest over kSettleSeconds and does not move again; calm (reduced motion) keeps it at rest.
inline double SettleOffset(bool enabled, bool calm, double seconds) {
    if (!enabled || calm || seconds >= kSettleSeconds) return 0.0;
    const double t = std::clamp(std::max(seconds, 0.0) / kSettleSeconds, 0.0, 1.0);
    const double remaining = 1.0 - t;
    return kSettlePixels * remaining * remaining * remaining;
}

/// SettleOffset for a loading time that carries kCalmSeconds when reduced motion is on.
inline double SettleOffsetAt(bool enabled, double seconds) {
    const bool calm = seconds >= kCalmSeconds;
    return SettleOffset(enabled, calm, calm ? seconds - kCalmSeconds : seconds);
}

/// The bits of a float, for the Vulkan HUD's words: vulkan_hud.frag reads them back as floats.
inline std::uint32_t FloatWord(double value) {
    const float single = static_cast<float>(value);
    std::uint32_t bits{};
    std::memcpy(&bits, &single, sizeof bits);
    return bits;
}

/// Opacity of the loading screen, `seconds_after_game` after the first game frame. It stays
/// opaque before that frame. Off, it is cut to nothing at that frame; on, it fades over
/// kFadeOutSeconds and the game shows through.
inline double LoadingOpacity(bool enabled, double seconds_after_game) {
    if (seconds_after_game < 0.0) return 1.0;
    if (!enabled) return 0.0;
    const double t = std::clamp(seconds_after_game / kFadeOutSeconds, 0.0, 1.0);
    return 1.0 - t * t * (3.0 - 2.0 * t);
}

} // namespace Eden::LoadingFade
