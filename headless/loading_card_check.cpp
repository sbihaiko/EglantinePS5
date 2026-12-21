// SPDX-License-Identifier: GPL-3.0-or-later
// Layout check of the per-game loading card (#221): the switch, the text sizes and colour, the
// fact rows that hide when a fact is missing, and the collection text.
#include "loading_card.h"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

bool SameRows(const std::vector<Eden::LoadingCard::Row>& rows,
              const std::vector<std::pair<std::string, std::string>>& expected) {
    if (rows.size() != expected.size()) return false;
    for (std::size_t i = 0; i < rows.size(); ++i)
        if (rows[i].label != expected[i].first || rows[i].value != expected[i].second) return false;
    return true;
}

} // namespace

int main() {
    using namespace Eden::LoadingCard;

    Check(std::string(kSwitch) == "EDEN_LOADING_CARD", "the switch is EDEN_LOADING_CARD");
    Check(!Requested(nullptr) && !Requested("") && !Requested("0"), "an unset switch is off");
    Check(Requested("1") && Requested("true"), "a truthy switch is on");

    Check(kLabelPx == 24 && kValuePx == 32 && kCountPx == 44, "text sizes are 24, 32 and 44 px");
    Check(kLabelColor[0] == 0xB8 && kLabelColor[1] == 0xB0 && kLabelColor[2] == 0xB6,
          "labels are #B8B0B6");

    Eden::Igdb::Facts full;
    full.year = 2026;
    full.developer = "Estúdio Exemplo";
    full.publisher = "Editora Exemplo";
    full.platforms = {"Nintendo Switch", "PC"};
    Check(SameRows(FactRows(full),
                   {{"ANO", "2026"},
                    {"DESENVOLVEDORA", "Estúdio Exemplo"},
                    {"PUBLICADORA", "Editora Exemplo"},
                    {"PLATAFORMAS", "Nintendo Switch, PC"}}),
          "all four facts show as rows in order");

    Eden::Igdb::Facts partial;
    partial.developer = "Estúdio Exemplo";
    partial.platforms = {"Nintendo Switch"};
    Check(SameRows(FactRows(partial),
                   {{"DESENVOLVEDORA", "Estúdio Exemplo"}, {"PLATAFORMAS", "Nintendo Switch"}}),
          "a missing fact hides its row and leaves no placeholder");

    Check(FactRows(Eden::Igdb::Facts{}).empty(), "no facts give no rows");

    Check(CollectionText(3, 120) == "3 / 120", "collection shows n / total");
    Check(CollectionText(0, 120).empty() && CollectionText(3, 0).empty() &&
              CollectionText(121, 120).empty(),
          "an unknown position shows no collection text");

    if (failures != 0) return 1;
    std::puts("loading card layout PASS");
    return 0;
}
