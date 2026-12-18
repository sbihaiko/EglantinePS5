// SPDX-License-Identifier: GPL-3.0-or-later
// The Switch generation the library shows in place of the file extension (game_format.h, #184).
#include "game_format.h"
#include <cassert>
#include <cstdio>
#include <string>

int main() {
    using Eden::GameFormat::Generation;
    using Eden::GameFormat::Label;
    using Eden::GameFormat::SplitFormat;

    // Switch 1: NSP and XCI. Switch 2: NUP and DIR. Anything else is unknown.
    assert(Generation("NSP") == 1);
    assert(Generation("XCI") == 1);
    assert(Generation("NUP") == 2);
    assert(Generation("DIR") == 2);
    assert(Generation("ROM") == 0 && Generation("") == 0 && Generation("nsp") == 0);

    // A source tag stays beside the label; only the format body maps.
    const auto tagged = SplitFormat("NFS NUP");
    assert(tagged.tag == "NFS " && tagged.body == "NUP");
    const auto plain = SplitFormat("NSP");
    assert(plain.tag.empty() && plain.body == "NSP");
    assert(Label("NSP", "Switch 1", "Switch 2") == "Switch 1");
    assert(Label("XCI", "Switch 1", "Switch 2") == "Switch 1");
    assert(Label("NUP", "Switch 1", "Switch 2") == "Switch 2");
    assert(Label("DIR", "Switch 1", "Switch 2") == "Switch 2");
    assert(Label("NFS NUP", "Switch 1", "Switch 2") == "NFS Switch 2");
    assert(Label("USB NSP", "Switch 1", "Switch 2") == "USB Switch 1");
    assert(Label("NTFS XCI", "Switch 1", "Switch 2") == "NTFS Switch 1");
    assert(Label("NFS DIR", "Switch 1", "Switch 2") == "NFS Switch 2");

    // A value that is neither names the generation nor a tag: shown as it is.
    assert(Label("ROM", "Switch 1", "Switch 2") == "ROM");
    assert(Label("NFS ROM", "Switch 1", "Switch 2") == "NFS ROM");
    assert(Label("", "Switch 1", "Switch 2").empty());

    // The mapping is presentation-only: the format string the library reads is not changed by a
    // label lookup. (Game::format itself is never written by game_format.h: it takes a view.)
    const std::string raw = "NFS NUP";
    (void)Label(raw, "Switch 1", "Switch 2");
    assert(raw == "NFS NUP");

    // The label follows the language: the caller passes its own words.
    assert(Label("NUP", "Switch 1", "Switch 2") == "Switch 2");
    assert(Label("NUP", "Switch 1 (pt)", "Switch 2 (pt)") == "Switch 2 (pt)");

    std::puts("Game format: Switch 1 and Switch 2 labels, source tags kept PASS");
    return 0;
}
