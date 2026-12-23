// EglantinePS5 - Check the Store's titles: the merge of the sources' games and their labels.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/store_titles.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace
{

int failures = 0;

void expect(bool ok, const char *what)
{
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok)
        ++failures;
}

}

int main()
{
    using pe::ui::store::Label;
    using pe::ui::store::SourceGame;
    using pe::ui::store::Title;

    // Two sample sources, Home and Office. Lighthouse Keeper is on both; Rune Gardens is on the
    // console; Orbit Postman is on the console and has an update offered; Quiet Harbour is on
    // Office only.
    const std::vector<SourceGame> games = {
        {"title:0100000000010000", "Lighthouse Keeper", "covers/lighthouse.tga", "Home", false, false},
        {"title:0100000000010000", "Lighthouse Keeper", "", "Office", false, false},
        {"title:0100B00000001000", "Rune Gardens", "covers/rune.tga", "Office", true, false},
        {"title:0100B00000002000", "Orbit Postman", "covers/orbit.tga", "Home", true, true},
        {"title:0100000000030000", "Quiet Harbour", "", "Office", false, false},
    };
    const std::vector<Title> titles = pe::ui::store::Merge(games);

    expect(titles.size() == 4, "five copies on two sources make four titles");
    if (titles.size() == 4)
    {
        const Title &lighthouse = titles[0];
        expect(lighthouse.name == "Lighthouse Keeper", "the first title is Lighthouse Keeper");
        expect(lighthouse.sources == std::vector<std::string>({"Home", "Office"}),
               "a title on both sources lists both, in the order given");
        expect(lighthouse.cover == "covers/lighthouse.tga", "the cover is the first copy's cover");
        expect(lighthouse.label == Label::none, "a title not on the console has no label");

        const Title &rune = titles[1];
        expect(rune.label == Label::installed, "a title on the console shows Installed");
        expect(rune.sources == std::vector<std::string>({"Office"}), "Rune Gardens is on Office");

        const Title &orbit = titles[2];
        expect(orbit.label == Label::update_available,
               "an installed title with an offered update shows Update available");

        const Title &quiet = titles[3];
        expect(quiet.name == "Quiet Harbour" && quiet.cover.empty(),
               "a title with no cover keeps an empty cover");
        expect(quiet.label == Label::none, "Quiet Harbour has no label");
    }

    const std::vector<SourceGame> sized = {
        {"title:0100000000010000", "Lighthouse Keeper", "", "Home", false, false, 0, 1},
        {"title:0100000000010000", "Lighthouse Keeper", "", "Office", false, false, 4096, 2},
    };
    const std::vector<Title> sized_titles = pe::ui::store::Merge(sized);
    expect(sized_titles.size() == 1, "two copies of one title make one title");
    if (sized_titles.size() == 1)
    {
        expect(sized_titles[0].size == 4096, "the size is the first copy's size that is known");
        expect(sized_titles[0].updates == 2, "the updates are the most any copy offers");
    }

    using pe::ui::store::Action;
    expect(pe::ui::store::DefaultSource({"Home", "Office"}, {"Office", "Home"}) == "Office",
           "the default source is the first source of Settings that has the title");
    expect(pe::ui::store::DefaultSource({"Office"}, {"Home", "Office"}) == "Office",
           "a title on one source defaults to that source");
    expect(pe::ui::store::DefaultSource({"Cloud"}, {"Home", "Office"}).empty(),
           "no default source when no source of Settings has the title");
    expect(pe::ui::store::DefaultSource({}, {"Home"}).empty(), "no default source for a title with no source");

    expect(pe::ui::store::TitleAction(false) == Action::download,
           "a title that is not Installed downloads from the Store");
    expect(pe::ui::store::TitleAction(true) == Action::none,
           "an Installed title starts nothing from the Store");

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
