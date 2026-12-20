// SPDX-License-Identifier: GPL-3.0-or-later
// The loading scene's per-game backdrop (#218): a 1920x1080 RGBA8 card that both graphics
// backends bind to the loading scene when EDEN_LOADING_TEXTURE is on and a card is set. Rows
// run from the top of the picture down, as PNG files and the launcher's cards do. The holder
// keeps one card at a time; each Set gives it a new serial so the backends upload it once.
// Read once at start, off by default. Later work supplies the cards through Set; with no card
// or the switch off, the shader draws its own backdrop as before.
#pragma once

#include "env_file.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace Eden::LoadingTexture {

inline constexpr const char* kSwitch = "EDEN_LOADING_TEXTURE";
inline constexpr uint32_t kWidth = 1920;
inline constexpr uint32_t kHeight = 1080;
inline constexpr size_t kPixelBytes = size_t(kWidth) * size_t(kHeight) * 4;

struct Card {
    std::vector<uint8_t> rgba;
    uint64_t serial = 0;
};

/// Whether a switch value asks for the textured loading scene (set, non-empty and not "0").
inline bool Requested(const char* value) {
    return EnvFile::Truthy(value);
}

/// Whether EDEN_LOADING_TEXTURE was on when the app started.
inline bool Enabled() {
    static const bool on = Requested(std::getenv(kSwitch));
    return on;
}

inline std::mutex& Mutex() {
    static std::mutex mutex;
    return mutex;
}

inline std::shared_ptr<const Card>& Slot() {
    static std::shared_ptr<const Card> card;
    return card;
}

inline uint64_t& LastSerial() {
    static uint64_t serial = 0;
    return serial;
}

/// Sets the card the loading scene shows. An image that is not 1920x1080 RGBA8 is refused
/// (returns 0) and leaves the current card as it was. Returns the new card's nonzero serial.
inline uint64_t Set(std::vector<uint8_t> rgba) {
    if (rgba.size() != kPixelBytes) return 0;
    std::lock_guard<std::mutex> lock(Mutex());
    auto card = std::make_shared<Card>();
    card->rgba = std::move(rgba);
    const uint64_t serial = ++LastSerial();
    card->serial = serial;
    Slot() = std::move(card);
    return serial;
}

/// Removes the card, so the loading scene draws its own backdrop again.
inline uint64_t Clear() {
    std::lock_guard<std::mutex> lock(Mutex());
    Slot().reset();
    return 0;
}

/// The card to show, or null when none is set.
inline std::shared_ptr<const Card> Current() {
    std::lock_guard<std::mutex> lock(Mutex());
    return Slot();
}

} // namespace Eden::LoadingTexture
