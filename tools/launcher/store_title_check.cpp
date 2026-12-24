// EglantinePS5 - Check the Store title page's rules: the default source of a download and the
// launch guard for a title that is not on the console.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/store_title.hpp"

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
    using pe::ui::store::DefaultSourceIndex;
    using pe::ui::store::LaunchAllowed;

    const std::vector<std::string> settings = {"Home", "Office"};

    expect(DefaultSourceIndex(settings, {"Home", "Office"}) == 0,
           "a title on both sources defaults to the first source in Settings order");
    expect(DefaultSourceIndex(settings, {"Office", "Home"}) == 1,
           "the Settings order wins over the order the title's copies come in");
    expect(DefaultSourceIndex(settings, {"Office"}) == 0,
           "a title on one source defaults to that source, at its place in the title's copies");
    expect(DefaultSourceIndex({"Office", "Home", "Cellar"}, {"Cellar", "Home"}) == 1,
           "the first source in Settings order that has the title is chosen, not the first one of the title");
    expect(DefaultSourceIndex({"Cellar", "Home"}, {"Office"}) == -1,
           "a title on no configured source has no default source");
    expect(DefaultSourceIndex(settings, {}) == -1, "a title with no source has no default source");
    expect(DefaultSourceIndex({}, {"Home"}) == -1, "no configured source gives no default source");

    expect(!LaunchAllowed(false), "a title that is not installed does not start from the Store");
    expect(LaunchAllowed(true), "an installed title starts from the Store");

    using pe::ui::store::Action;
    using pe::ui::store::RequestOf;

    const auto download = RequestOf(Action::download);
    expect(!download.first && !download.everything,
           "Download queues the game file last, and opens no dialog");
    const auto play = RequestOf(Action::download_and_play);
    expect(play.first && !play.everything, "Download and play queues the title first");
    const auto everything = RequestOf(Action::get_everything);
    expect(!everything.first && everything.everything,
           "Get everything queues the game file, each update and each DLC last");

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
