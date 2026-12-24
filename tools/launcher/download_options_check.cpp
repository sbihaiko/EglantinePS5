// EglantinePS5 - Check the Download options panel's rules: when it opens, which row it starts on,
// and which source it marks as the default.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/download_options.hpp"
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
    using pe::ui::download_options_rules::IsDefault;
    using pe::ui::download_options_rules::Opens;
    using pe::ui::download_options_rules::StartRow;
    using pe::ui::store::DefaultSourceIndex;

    expect(!Opens(0), "a title with no source does not open Download options");
    expect(!Opens(1), "a title with one source does not open Download options");
    expect(Opens(2), "a title with two sources opens Download options");
    expect(Opens(4), "a title with four sources opens Download options");

    const std::vector<std::string> settings = {"Home", "Office"};
    const int office_first = DefaultSourceIndex(settings, {"Office", "Home"});
    expect(office_first == 1, "the default of a title is the first source in Settings order");
    expect(StartRow(office_first) == 1, "the panel starts on the default source");
    expect(IsDefault(1, office_first), "the panel marks the default source");
    expect(!IsDefault(0, office_first), "the panel does not mark a source that is not the default");

    expect(StartRow(-1) == 0, "a title with no default source starts on the first row");
    expect(!IsDefault(0, -1), "a title with no default source marks no row");

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
