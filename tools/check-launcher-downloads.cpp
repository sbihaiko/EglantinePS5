// EglantinePS5 - Host check of the Downloads screen's rules (pe/ui/downloads_rules.hpp).
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Build and run: c++ -std=c++20 -Iheadless tools/check-launcher-downloads.cpp -o downloads-check

#include "eglantineps5/pe/ui/downloads_rules.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace rules = pe::ui::downloads_rules;

namespace {

int failures = 0;

void check(bool ok, const char *what)
{
    if (!ok)
    {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

} // namespace

int main()
{
    using Tab = rules::Tab;

    check(rules::TabOf(false, false) == Tab::active, "an item that is not failed or finished is on Active");
    check(rules::TabOf(true, false) == Tab::failed, "a failed item is on Failed");
    check(rules::TabOf(false, true) == Tab::finished, "a finished item is on Finished");

    check(rules::Percent(0, 0) == 0, "percent is 0 when the total is not known");
    check(rules::Percent(50, 200) == 25, "percent of 50 of 200 is 25");
    check(rules::Percent(200, 200) == 100, "percent of a whole download is 100");
    check(rules::Percent(300, 200) == 100, "percent does not pass 100");

    check(rules::EtaSeconds(400, 1000, 100) == 6, "ETA is the bytes left over the rate: 600 at 100 a second is 6 s");
    check(rules::EtaSeconds(400, 1000, 0) == 0, "ETA is 0 when the rate is not known");
    check(rules::EtaSeconds(400, 0, 100) == 0, "ETA is 0 when the total is not known");
    check(rules::EtaSeconds(1000, 1000, 100) == 0, "ETA is 0 when nothing is left");

    const std::vector<bool> waiting{true, false, true, true};
    check(rules::MoveTarget(waiting, 2, -1) == 0, "a waiting item moves up to the waiting item before it");
    check(rules::MoveTarget(waiting, 2, 1) == 3, "a waiting item moves down to the waiting item after it");
    check(rules::MoveTarget(waiting, 0, -1) == -1, "the first waiting item cannot move up");
    check(rules::MoveTarget(waiting, 3, 1) == -1, "the last waiting item cannot move down");
    check(rules::MoveTarget(waiting, 1, -1) == -1, "an item that is not waiting cannot move");

    check(rules::CanStep(false, false), "a waiting item moves in the queue");
    check(!rules::CanStep(true, false), "a paused item does not move in the queue");
    check(!rules::CanStep(false, true), "a failed item does not move in the queue");

    check(rules::BytesLabel(3ull << 30) == "3.0 GB", "a size of 3 GB reads 3.0 GB");
    check(rules::BytesLabel(5ull << 20) == "5.0 MB", "a size of 5 MB reads 5.0 MB");
    check(rules::RateLabel(2ull << 20) == "2.0 MB/s", "a speed of 2 MB a second reads 2.0 MB/s");
    check(rules::RateLabel(512ull << 10) == "512 KB/s", "a speed of 512 KB a second reads 512 KB/s");

    check(rules::HasOtherSource({"Home", "Office"}, "Home"), "another source has the title");
    check(!rules::HasOtherSource({"Home"}, "Home"), "one source alone has no other source");
    check(!rules::HasOtherSource({}, "Home"), "no sources have no other source");

    check(rules::LibraryKeeps(false, true, false), "with the switch off, a game only on a source stays in the Library");
    check(!rules::LibraryKeeps(true, true, false), "with the switch on, a game only on a source leaves the Library");
    check(rules::LibraryKeeps(true, true, true), "with the switch on, a queued game stays in the Library");
    check(rules::LibraryKeeps(true, false, false), "with the switch on, a game on the console stays in the Library");

    check(rules::QueuedRowOpensDownloads(true, true, true), "with the switch on, Triangle on a queued row opens Downloads");
    check(!rules::QueuedRowOpensDownloads(false, true, true), "with the switch off, Triangle on a queued row does nothing new");
    check(!rules::QueuedRowOpensDownloads(true, false, true), "with the switch on, Triangle on a row not queued does nothing new");
    check(!rules::QueuedRowOpensDownloads(true, true, false), "without the Downloads screen, Triangle does not open it");

    if (failures == 0)
        std::printf("launcher downloads rules: all checks passed\n");
    else
        std::printf("launcher downloads rules: %d checks failed\n", failures);
    return failures == 0 ? 0 : 1;
}
