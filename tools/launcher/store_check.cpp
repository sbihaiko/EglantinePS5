// EglantinePS5 - Check the Store's titles: the merge of the sources' games, their labels, and the
// search and filters of the grid.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/store_filter.hpp"
#include "pe/ui/store_titles.hpp"

#include <cstddef>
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
    using pe::ui::store::Query;
    using pe::ui::store::SourceGame;
    using pe::ui::store::StateFilter;
    using pe::ui::store::Title;
    using Places = std::vector<std::size_t>;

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

    // The same four titles with their title IDs and formats, for the search and the filters.
    const std::vector<SourceGame> filtered = {
        {"title:0100000000010000", "Lighthouse Keeper", "", "Home", false, false, "0100000000010000", "Home NSP"},
        {"title:0100000000010000", "Lighthouse Keeper", "", "Office", false, false, "0100000000010000", "NSP"},
        {"title:0100B00000001000", "Rune Gardens", "", "Office", true, false, "0100B00000001000", "xci"},
        {"title:0100B00000002000", "Orbit Postman", "", "Home", true, true, "0100B00000002000", "NSP"},
        {"title:0100000000030000", "Quiet Harbour", "", "Office", false, false, "0100000000030000", ""},
    };
    const std::vector<Title> store_titles = pe::ui::store::Merge(filtered);

    expect(store_titles.size() == 4 && store_titles[0].title_id == "0100000000010000",
           "a title keeps its title ID from its first copy");
    expect(store_titles.size() == 4 && store_titles[0].format == "NSP" && store_titles[1].format == "XCI",
           "a title's format is the last word of its file format, in capitals");

    expect(pe::ui::store::FormatOf("Home NSP") == "NSP", "FormatOf keeps the last word of Home NSP");
    expect(pe::ui::store::FormatOf("xci") == "XCI", "FormatOf capitalises the format");
    expect(pe::ui::store::FormatOf("").empty(), "FormatOf of nothing is empty");

    expect(pe::ui::store::SourceNames(store_titles) == std::vector<std::string>({"Home", "Office"}),
           "the source names are each source once, in the order they first appear");

    expect(pe::ui::store::Visible(store_titles, Query{}) == Places({0, 1, 2, 3}),
           "an empty query keeps every title");

    expect(pe::ui::store::Visible(store_titles, Query{.text = "keeper"}) == Places({0}),
           "a search by part of a name keeps the title it is in");
    expect(pe::ui::store::Visible(store_titles, Query{.text = "RUNE"}) == Places({1}),
           "a search by name ignores the case");
    expect(pe::ui::store::Visible(store_titles, Query{.text = "00B00000002"}) == Places({2}),
           "a search by part of a title ID keeps the title with that ID");
    expect(pe::ui::store::Visible(store_titles, Query{.text = "0100000000"}) == Places({0, 3}),
           "a search by the start of a title ID keeps each title that has it");
    expect(pe::ui::store::Visible(store_titles, Query{.text = "nothing like it"}).empty(),
           "a search with no match keeps no title");

    expect(pe::ui::store::Visible(store_titles, Query{.source = "Office"}) == Places({0, 1, 3}),
           "the source filter keeps the titles on that source");
    expect(pe::ui::store::Visible(store_titles, Query{.source = "Home"}) == Places({0, 2}),
           "the source filter keeps the titles on Home");

    expect(pe::ui::store::Visible(store_titles, Query{.format = "NSP"}) == Places({0, 2}),
           "the format filter NSP keeps the NSP titles");
    expect(pe::ui::store::Visible(store_titles, Query{.format = "XCI"}) == Places({1}),
           "the format filter XCI keeps the XCI titles");

    expect(pe::ui::store::Visible(store_titles, Query{.updates_only = true}) == Places({2}),
           "the kind filter update keeps the titles with an update offered");

    expect(pe::ui::store::Visible(store_titles, Query{.state = StateFilter::available}) == Places({0, 3}),
           "the state filter available keeps the titles not on the console");
    expect(pe::ui::store::Visible(store_titles, Query{.state = StateFilter::installed}) == Places({1, 2}),
           "the state filter installed keeps the titles on the console, with or without an update");
    expect(pe::ui::store::Visible(store_titles, Query{.state = StateFilter::update_available}) == Places({2}),
           "the state filter update available keeps the titles with an update offered");

    expect(pe::ui::store::Visible(store_titles, Query{.text = "o", .source = "Office", .format = "NSP"}) ==
               Places({0}),
           "the search and the filters together keep the titles that match all of them");
    expect(pe::ui::store::Visible(store_titles, Query{.format = "XCI", .state = StateFilter::available}).empty(),
           "a combination that matches no title keeps none");

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
