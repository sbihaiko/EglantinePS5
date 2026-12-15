// SPDX-License-Identifier: GPL-3.0-or-later
// Language order a game gets (game_language.h); firmware lists from Eglantine/src/core/hle/service/ns/language.cpp.
#include "game_language.h"
#include <cassert>
#include <cstdint>

namespace {
enum class Lang : uint8_t {
    AmericanEnglish = 0,
    BritishEnglish,
    Japanese,
    French,
    German,
    LatinAmericanSpanish,
    Spanish,
    Italian,
    Dutch,
    CanadianFrench,
    Portuguese,
    Russian,
    Korean,
    TraditionalChinese,
    SimplifiedChinese,
    BrazilianPortuguese,
    Polish,
    Thai,
};

// Stands in for NS::GetSupportedLanguageFlag, which the host check cannot include.
uint32_t Flag(Lang lang) {
    return 1U << static_cast<uint32_t>(lang);
}

constexpr std::array<Lang, 18> kBrazilianPortugueseFirmware = {
    Lang::BrazilianPortuguese, Lang::Portuguese, Lang::LatinAmericanSpanish, Lang::AmericanEnglish,
    Lang::BritishEnglish, Lang::Japanese, Lang::French, Lang::German, Lang::Spanish, Lang::Italian,
    Lang::Dutch, Lang::CanadianFrench, Lang::Russian, Lang::Korean, Lang::SimplifiedChinese,
    Lang::TraditionalChinese, Lang::Polish, Lang::Thai,
};

constexpr std::array<Lang, 17> kJapaneseFirmware = {
    Lang::Japanese, Lang::AmericanEnglish, Lang::BritishEnglish, Lang::LatinAmericanSpanish,
    Lang::CanadianFrench, Lang::French, Lang::German, Lang::Spanish, Lang::Italian, Lang::Dutch,
    Lang::Portuguese, Lang::Russian, Lang::SimplifiedChinese, Lang::TraditionalChinese, Lang::Korean,
    Lang::Polish, Lang::Thai,
};

// Brazilian Portuguese: the order the owner set in issue #147.
constexpr std::array<Lang, 18> kBrazilianPortugueseOrder = {
    Lang::BrazilianPortuguese, Lang::Portuguese, Lang::AmericanEnglish, Lang::BritishEnglish,
    Lang::LatinAmericanSpanish, Lang::Japanese, Lang::French, Lang::German, Lang::Spanish,
    Lang::Italian, Lang::Dutch, Lang::CanadianFrench, Lang::Russian, Lang::Korean,
    Lang::SimplifiedChinese, Lang::TraditionalChinese, Lang::Polish, Lang::Thai,
};

// Each pair resolves to its earlier language, which fixes the whole order.
template <std::size_t N>
void ExpectPairwiseOrder(const std::array<Lang, N>& priorities, const std::array<Lang, N>& expected) {
    for (std::size_t i = 0; i < N; ++i) {
        assert(ResolveGameLanguage(Flag(expected[i]), priorities, Flag) == expected[i]);
        for (std::size_t j = i + 1; j < N; ++j) {
            const uint32_t supported = Flag(expected[i]) | Flag(expected[j]);
            assert(ResolveGameLanguage(supported, priorities, Flag) == expected[i]);
        }
    }
}
} // namespace

int main() {
    // Criterion 1: Brazilian Portuguese first, then European Portuguese, American English, British English.
    ExpectPairwiseOrder(kBrazilianPortugueseFirmware, kBrazilianPortugueseOrder);
    assert(ResolveGameLanguage(Flag(Lang::Portuguese) | Flag(Lang::AmericanEnglish), kBrazilianPortugueseFirmware, Flag) ==
           Lang::Portuguese);
    assert(ResolveGameLanguage(Flag(Lang::BritishEnglish) | Flag(Lang::Spanish), kBrazilianPortugueseFirmware, Flag) ==
           Lang::BritishEnglish);

    // Criterion 2: Latin American Spanish and Spanish come after both English entries.
    const uint32_t spanish = Flag(Lang::LatinAmericanSpanish) | Flag(Lang::Spanish);
    assert(ResolveGameLanguage(spanish | Flag(Lang::BritishEnglish), kBrazilianPortugueseFirmware, Flag) ==
           Lang::BritishEnglish);
    assert(ResolveGameLanguage(spanish | Flag(Lang::AmericanEnglish), kBrazilianPortugueseFirmware, Flag) ==
           Lang::AmericanEnglish);

    // Criterion 3: any other chosen language keeps the firmware order.
    ExpectPairwiseOrder(kJapaneseFirmware, kJapaneseFirmware);
    assert(ResolveGameLanguage(Flag(Lang::Spanish) | Flag(Lang::LatinAmericanSpanish), kJapaneseFirmware, Flag) ==
           Lang::LatinAmericanSpanish);

    // No supported language: the chosen one stays.
    assert(ResolveGameLanguage(0, kBrazilianPortugueseFirmware, Flag) == Lang::BrazilianPortuguese);
    assert(ResolveGameLanguage(0, kJapaneseFirmware, Flag) == Lang::Japanese);
    return 0;
}
