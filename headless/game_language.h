// SPDX-License-Identifier: GPL-3.0-or-later
// The language a game uses for the chosen language (metadata_bridge.cpp, and the launcher label through it).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

template <typename Lang>
constexpr uint32_t LanguageFlag(Lang lang) {
    return 1U << static_cast<uint32_t>(lang);
}

// First supported language in the chosen language's order, else chosen. Brazilian Portuguese order: issue #147.
template <typename Lang, std::size_t N>
Lang ResolveGameLanguage(Lang chosen, uint32_t supported, const std::array<Lang, N>& firmware) {
    if (chosen == Lang::BrazilianPortuguese)
        for (const Lang lang : {Lang::BrazilianPortuguese, Lang::Portuguese, Lang::AmericanEnglish, Lang::BritishEnglish})
            if (supported & LanguageFlag(lang)) return lang;
    for (const Lang lang : firmware)
        if (supported & LanguageFlag(lang)) return lang;
    return chosen;
}
