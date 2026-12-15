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
void ExpectPairwiseOrder(Lang chosen, const std::array<Lang, N>& firmware, const std::array<Lang, N>& expected) {
    for (std::size_t i = 0; i < N; ++i) {
        assert(ResolveGameLanguage(chosen, LanguageFlag(expected[i]), firmware) == expected[i]);
        for (std::size_t j = i + 1; j < N; ++j) {
            const uint32_t supported = LanguageFlag(expected[i]) | LanguageFlag(expected[j]);
            assert(ResolveGameLanguage(chosen, supported, firmware) == expected[i]);
        }
    }
}
} // namespace

int main() {
    // Criterion 1: Brazilian Portuguese first, then European Portuguese, American English, British English.
    ExpectPairwiseOrder(Lang::BrazilianPortuguese, kBrazilianPortugueseFirmware, kBrazilianPortugueseOrder);
    assert(ResolveGameLanguage(Lang::BrazilianPortuguese, LanguageFlag(Lang::Portuguese) | LanguageFlag(Lang::AmericanEnglish),
                               kBrazilianPortugueseFirmware) == Lang::Portuguese);
    assert(ResolveGameLanguage(Lang::BrazilianPortuguese, LanguageFlag(Lang::BritishEnglish) | LanguageFlag(Lang::Spanish),
                               kBrazilianPortugueseFirmware) == Lang::BritishEnglish);

    // Criterion 2: Latin American Spanish and Spanish come after both English entries.
    const uint32_t spanish = LanguageFlag(Lang::LatinAmericanSpanish) | LanguageFlag(Lang::Spanish);
    assert(ResolveGameLanguage(Lang::BrazilianPortuguese, spanish | LanguageFlag(Lang::BritishEnglish),
                               kBrazilianPortugueseFirmware) == Lang::BritishEnglish);
    assert(ResolveGameLanguage(Lang::BrazilianPortuguese, spanish | LanguageFlag(Lang::AmericanEnglish),
                               kBrazilianPortugueseFirmware) == Lang::AmericanEnglish);

    // Criterion 3: any other chosen language keeps the firmware order.
    ExpectPairwiseOrder(Lang::Japanese, kJapaneseFirmware, kJapaneseFirmware);
    assert(ResolveGameLanguage(Lang::Japanese, LanguageFlag(Lang::Spanish) | LanguageFlag(Lang::LatinAmericanSpanish),
                               kJapaneseFirmware) == Lang::LatinAmericanSpanish);

    // No supported language: the chosen one stays.
    assert(ResolveGameLanguage(Lang::BrazilianPortuguese, 0, kBrazilianPortugueseFirmware) == Lang::BrazilianPortuguese);
    assert(ResolveGameLanguage(Lang::Japanese, 0, kJapaneseFirmware) == Lang::Japanese);
    return 0;
}
