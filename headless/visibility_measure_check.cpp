// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the app.db writer measurement (visibility_measure.h, spec #195, issue #237). No
// console is needed: the expected lines are literal text written from the measurement format.
#include "visibility_measure.h"

#include <cstdio>
#include <string>

using namespace Eden::VisibilityMeasure;

namespace {

int failures = 0;

void Expect(bool condition, const char* label) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++failures;
}

void CheckCaseLabel() {
    Expect(ValidCaseLabel("shadowmountplus-registration"), "case label accepts a hyphenated name");
    Expect(ValidCaseLabel("forwarder_sweep"), "case label accepts an underscored name");
    Expect(!ValidCaseLabel(""), "case label refuses an empty name");
    Expect(!ValidCaseLabel("has space"), "case label refuses a space");
    Expect(!ValidCaseLabel("slash/name"), "case label refuses a slash");
    Expect(ValidCaseLabel(std::string(32, 'a')), "case label accepts 32 characters");
    Expect(!ValidCaseLabel(std::string(33, 'a')), "case label refuses 33 characters");
}

void CheckDelaySeconds() {
    int seconds = -1;
    Expect(ParseDelaySeconds("", seconds) && seconds == 0, "an empty delay is 0 seconds");
    Expect(ParseDelaySeconds("0", seconds) && seconds == 0, "a delay of 0 seconds is accepted");
    Expect(ParseDelaySeconds("1", seconds) && seconds == 1, "a delay of 1 second is accepted");
    Expect(ParseDelaySeconds("600", seconds) && seconds == 600,
           "a delay of 600 seconds is accepted");
    Expect(!ParseDelaySeconds("601", seconds), "a delay above 600 seconds is refused");
    Expect(!ParseDelaySeconds("99999999999999999999", seconds), "a delay that overflows is refused");
    Expect(!ParseDelaySeconds("-1", seconds), "a negative delay is refused");
    Expect(!ParseDelaySeconds("+5", seconds), "a signed delay is refused");
    Expect(!ParseDelaySeconds("10s", seconds), "a delay with a unit is refused");
    Expect(!ParseDelaySeconds("ten", seconds), "a delay that is not a number is refused");
}

void CheckLockCodes() {
    Tally tally;
    tally.OnLock(0, kCodeOk);
    tally.OnLock(250, kCodeBusy);
    tally.OnLock(500, kCodeLocked);
    tally.OnLock(750, 1);
    const Totals& totals = tally.totals();
    Expect(totals.lock_probes == 4 && totals.lock_ok == 1 && totals.lock_busy == 1 &&
               totals.lock_locked == 1 && totals.lock_other == 1,
           "lock probes count ok, busy, locked and other results");
}

void CheckReadsAndChanges() {
    Tally tally;
    const std::vector<std::string> at_500 = tally.OnRead(500, {kCodeOk, 0});
    Tally sequence;
    sequence.OnRead(0, {kCodeOk, 1});
    sequence.OnRead(250, {kCodeOk, 1});
    const std::vector<std::string> change_down = sequence.OnRead(500, {kCodeOk, 0});
    const std::vector<std::string> busy = sequence.OnRead(750, {kCodeBusy, -1});
    sequence.OnRead(1000, {kCodeOk, 1});
    const std::vector<std::string> same = sequence.OnRead(1250, {kCodeOk, 1});
    const Totals& totals = sequence.totals();
    Expect(change_down.size() == 1 &&
               change_down[0] == "TILE_FILTER measure change at_ms=500 from=1 to=0",
           "a visible change from 1 to 0 logs one change line");
    Expect(busy.size() == 1 && busy[0] == "TILE_FILTER measure read_code at_ms=750 code=5",
           "a busy read logs its code and no change");
    Expect(same.empty(), "a read equal to the last value logs nothing");
    Expect(at_500.empty(), "the first valid read sets the baseline and logs nothing");
    Expect(totals.reads == 6 && totals.read_ok == 5 && totals.read_busy == 1,
           "reads count ok and busy results");
    Expect(totals.changes == 2 && totals.resets_to_visible == 1,
           "the change back to 1 counts as a reset and the change to 0 does not");
}

void CheckRegistrationReset() {
    Tally tally;
    tally.OnRead(0, {kCodeOk, 1});
    tally.OnRead(250, {kCodeOk, 0});
    const std::vector<std::string> reset = tally.OnRead(500, {kCodeOk, 1});
    Expect(reset.size() == 1 && reset[0] == "TILE_FILTER measure change at_ms=500 from=0 to=1",
           "a change from 0 back to 1 logs a change line");
    Expect(tally.totals().changes == 2 && tally.totals().resets_to_visible == 1,
           "a change from 0 to 1 counts as a registration reset");
}

void CheckNoRowAndErrors() {
    Tally tally;
    tally.OnRead(0, {kCodeOk, 1});
    const std::vector<std::string> no_row = tally.OnRead(250, {kCodeOk, -1});
    const std::vector<std::string> error = tally.OnRead(500, {1, -1});
    Expect(no_row.size() == 1 &&
               no_row[0] == "TILE_FILTER measure read_code at_ms=250 code=0 visible=none",
           "a read with no valid row logs visible=none");
    Expect(error.size() == 1 && error[0] == "TILE_FILTER measure read_code at_ms=500 code=1",
           "a failed read logs its code");
    Expect(tally.totals().read_other == 2 && tally.totals().changes == 0,
           "a read with no valid row or an error counts as other and is not a change");
}

void CheckWriterStamps() {
    Tally tally;
    const std::vector<std::string> first = tally.OnStamp(0, "a");
    const std::vector<std::string> same = tally.OnStamp(250, "a");
    const std::vector<std::string> changed = tally.OnStamp(500, "b");
    Expect(first.size() == 1 && first[0] == "TILE_FILTER measure writer at_ms=0 stamp=a",
           "the first writer stamp logs one writer line");
    Expect(same.empty(), "an unchanged writer stamp logs nothing");
    Expect(changed.size() == 1 && changed[0] == "TILE_FILTER measure writer at_ms=500 stamp=b",
           "a changed writer stamp logs one writer line");
    Expect(tally.totals().writer_changes == 2, "writer changes count each logged stamp");
}

void CheckSummary() {
    Tally tally;
    tally.OnRead(0, {kCodeOk, 1});
    tally.OnRead(250, {kCodeOk, 1});
    tally.OnRead(500, {kCodeOk, 0});
    tally.OnRead(750, {kCodeBusy, -1});
    tally.OnRead(1000, {kCodeOk, 1});
    tally.OnRead(1250, {kCodeOk, 1});
    const std::string expected =
        "TILE_FILTER measure summary at_ms=1250 reads=6 read_ok=5 read_busy=1 read_locked=0 "
        "read_other=0 changes=2 resets_to_visible=1 lock_probes=0 lock_ok=0 lock_busy=0 "
        "lock_locked=0 lock_other=0 writer_changes=0";
    Expect(tally.Summary(1250) == expected, "the summary line holds every total in order");
}

} // namespace

int main() {
    CheckCaseLabel();
    CheckDelaySeconds();
    CheckLockCodes();
    CheckReadsAndChanges();
    CheckRegistrationReset();
    CheckNoRowAndErrors();
    CheckWriterStamps();
    CheckSummary();
    if (failures != 0) {
        std::printf("FAIL %d check(s)\n", failures);
        return 1;
    }
    std::printf("PASS visibility measure checks\n");
    return 0;
}
