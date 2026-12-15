// SPDX-License-Identifier: GPL-3.0-or-later
// The language a game uses for the chosen language (metadata_bridge.cpp, and the launcher label through it).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// The first language of the priority list that the game supports, else the chosen language. The list starts
// with the chosen language. flag_of gives a language's bit in supported (NS::GetSupportedLanguageFlag).
// Brazilian Portuguese order: issue #147.
template <typename Lang, std::size_t N, typename FlagOf>
Lang ResolveGameLanguage(uint32_t supported, const std::array<Lang, N>& priorities, FlagOf flag_of) {
    const Lang chosen = priorities.front();
    if (chosen == Lang::BrazilianPortuguese)
        for (const Lang lang : {Lang::BrazilianPortuguese, Lang::Portuguese, Lang::AmericanEnglish, Lang::BritishEnglish})
            if (supported & flag_of(lang)) return lang;
    for (const Lang lang : priorities)
        if (supported & flag_of(lang)) return lang;
    return chosen;
}
