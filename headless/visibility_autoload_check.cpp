// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the autoload start gate (spec #195, issue #216): the bounded retry count, the
// persisted failed-start counter that a success resets, and the disable sentinel that prevents the
// start. The pure gate runs against a fake store; the file adapter runs against a scratch folder.
// Issue #252 adds the watch start: the counter resets on the first good apply of the watch.
#include "tile_filter/autoload.h"
#include "tile_filter/switch.h"
#include "tile_filter/watch_start.h"
#include "visibility_autoload.h"

#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace {

namespace VL = Eden::VisibilityAutoload;
namespace TF = Eden::TileFilter;

int failures = 0;

void Expect(bool condition, const char* label) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++failures;
}

class FakeStore final : public VL::Store {
public:
    bool sentinel = false;
    bool exists = false;
    bool read_fails = false;
    bool write_fails = false;
    std::string text;
    int writes = 0;

    bool SentinelPresent() override { return sentinel; }
    bool ReadCounter(std::string& out, bool& present) override {
        if (read_fails) return false;
        present = exists;
        out = exists ? text : std::string();
        return true;
    }
    bool WriteCounter(const std::string& value) override {
        if (write_fails) return false;
        ++writes;
        exists = true;
        text = value;
        return true;
    }
    int Counter() const {
        int value = -1;
        if (!exists || !VL::ParseCounter(text, value)) return -1;
        return value;
    }
};

// One start through the gate. ran counts the runs, and exit_code is what the run returns.
VL::Outcome Start(FakeStore& store, bool enabled, int retries, int exit_code, int& ran) {
    return VL::Guard(store, enabled, retries, [&ran, exit_code]() {
        ++ran;
        return exit_code;
    });
}

void CheckRetriesSwitch() {
    int retries = 0;
    Expect(VL::ParseRetries(nullptr, retries) && retries == VL::kDefaultRetries,
           "unset retries switch gives the default");
    Expect(VL::ParseRetries("", retries) && retries == VL::kDefaultRetries,
           "empty retries switch gives the default");
    Expect(VL::ParseRetries("5", retries) && retries == 5, "retries switch 5 reads 5");
    Expect(VL::ParseRetries("1", retries) && retries == 1, "retries switch 1 reads 1");
    Expect(VL::ParseRetries("10", retries) && retries == 10, "retries switch 10 reads 10");
    Expect(!VL::ParseRetries("0", retries), "retries switch 0 is refused");
    Expect(!VL::ParseRetries("11", retries), "retries switch above the cap is refused");
    Expect(!VL::ParseRetries("-1", retries), "negative retries switch is refused");
    Expect(!VL::ParseRetries("3x", retries), "retries switch with trailing text is refused");
    Expect(!VL::ParseRetries("abc", retries), "retries switch with letters is refused");
}

void CheckCounterText() {
    int value = -1;
    Expect(VL::ParseCounter(VL::SerializeCounter(0), value) && value == 0, "counter 0 round trips");
    Expect(VL::ParseCounter(VL::SerializeCounter(7), value) && value == 7, "counter 7 round trips");
    Expect(!VL::ParseCounter("", value), "empty counter text is refused");
    Expect(!VL::ParseCounter("failed_starts=1\n", value), "counter without header is refused");
    Expect(!VL::ParseCounter(std::string(VL::kCounterHeader) + "\nfailed_starts=-1\n", value),
           "negative counter is refused");
    Expect(!VL::ParseCounter(std::string(VL::kCounterHeader) + "\nfailed_starts=x\n", value),
           "non-numeric counter is refused");
    Expect(!VL::ParseCounter(std::string(VL::kCounterHeader) + "\nfailed_starts=2", value),
           "truncated counter is refused");
}

void CheckOff() {
    FakeStore store;
    int ran = 0;
    const VL::Outcome outcome = Start(store, false, 3, 0, ran);
    Expect(outcome.gate == VL::Gate::off, "off: gate is off");
    Expect(ran == 0, "off: the payload does not run");
    Expect(store.writes == 0 && !store.exists, "off: no counter is written");
}

void CheckSentinel() {
    FakeStore store;
    store.sentinel = true;
    int ran = 0;
    const VL::Outcome outcome = Start(store, true, 3, 0, ran);
    Expect(outcome.gate == VL::Gate::sentinel, "sentinel: gate is sentinel");
    Expect(ran == 0, "sentinel: the payload does not run");
    Expect(store.writes == 0, "sentinel: no counter is written");

    FakeStore failed;
    failed.exists = true;
    failed.text = VL::SerializeCounter(1);
    failed.sentinel = true;
    Start(failed, true, 3, 0, ran);
    Expect(ran == 0 && failed.Counter() == 1, "sentinel: an existing counter stays unchanged");
}

void CheckSuccessResets() {
    FakeStore store;
    int ran = 0;
    const VL::Outcome outcome = Start(store, true, 3, 0, ran);
    Expect(outcome.gate == VL::Gate::start && ran == 1, "success: the payload runs once");
    Expect(outcome.exit_code == 0, "success: the exit code is the run's");
    Expect(store.Counter() == 0, "success: the counter is reset to 0");

    store.text = VL::SerializeCounter(2);
    Start(store, true, 3, 0, ran);
    Expect(ran == 2 && store.Counter() == 0, "success after two failures resets the counter");
}

void CheckBoundedRetries() {
    FakeStore store;
    int ran = 0;
    for (int start = 1; start <= 3; ++start) {
        const VL::Outcome outcome = Start(store, true, 3, 1, ran);
        Expect(outcome.gate == VL::Gate::start && outcome.exit_code == 1,
               "failing start runs while under the bound");
        Expect(store.Counter() == start, "failing start leaves the counter incremented");
    }
    Expect(ran == 3, "three failing starts ran three times");
    const VL::Outcome stopped = Start(store, true, 3, 1, ran);
    Expect(stopped.gate == VL::Gate::retries_exhausted, "fourth start stops at the bound");
    Expect(ran == 3, "a stopped start does not run the payload");
    Expect(store.Counter() == 3, "a stopped start leaves the counter at the bound");
    Expect(stopped.failed_starts == 3 && stopped.retries == 3, "the stop reports counter and bound");

    const VL::Outcome again = Start(store, true, 3, 0, ran);
    Expect(again.gate == VL::Gate::retries_exhausted && ran == 3,
           "a stopped start stays stopped on the next boot");

    const VL::Outcome raised = Start(store, true, 4, 0, ran);
    Expect(raised.gate == VL::Gate::start && ran == 4 && store.Counter() == 0,
           "a raised bound lets one more start run, and its success resets the counter");
}

void CheckCrashCounts() {
    FakeStore store;
    VL::Decision decision = VL::Begin(store, true, 3);
    Expect(decision.gate == VL::Gate::start, "crash: begin allows the start");
    Expect(store.Counter() == 1, "crash: the counter is persisted before the run");
    // The run crashes: Finish never runs. The next boot sees one failed start.
    decision = VL::Begin(store, true, 3);
    Expect(decision.gate == VL::Gate::start && decision.failed_starts == 1,
           "crash: the next start sees the crashed start as failed");
}

void CheckCounterFaults() {
    FakeStore corrupt;
    corrupt.exists = true;
    corrupt.text = "garbage";
    int ran = 0;
    VL::Outcome outcome = Start(corrupt, true, 3, 0, ran);
    Expect(outcome.gate == VL::Gate::counter_unreadable && ran == 0,
           "corrupt counter: the payload does not run");
    Expect(corrupt.writes == 0 && corrupt.text == "garbage", "corrupt counter: the file is kept");

    FakeStore unreadable;
    unreadable.read_fails = true;
    outcome = Start(unreadable, true, 3, 0, ran);
    Expect(outcome.gate == VL::Gate::counter_unreadable && ran == 0,
           "unreadable counter: the payload does not run");

    FakeStore readonly;
    readonly.write_fails = true;
    outcome = Start(readonly, true, 3, 0, ran);
    Expect(outcome.gate == VL::Gate::counter_write_failed && ran == 0,
           "counter write failure: the payload does not run");
}

void CheckGateNames() {
    Expect(std::string(VL::GateName(VL::Gate::start)) == "start", "gate name start");
    Expect(std::string(VL::GateName(VL::Gate::off)) == "off", "gate name off");
    Expect(std::string(VL::GateName(VL::Gate::sentinel)) == "sentinel", "gate name sentinel");
    Expect(std::string(VL::GateName(VL::Gate::retries_exhausted)) == "retries_exhausted",
           "gate name retries_exhausted");
    Expect(std::string(VL::GateName(VL::Gate::counter_unreadable)) == "counter_unreadable",
           "gate name counter_unreadable");
    Expect(std::string(VL::GateName(VL::Gate::counter_write_failed)) == "counter_write_failed",
           "gate name counter_write_failed");
}

const std::string kDirectory = "autoload-check";

void ResetDirectory() {
    mkdir(kDirectory.c_str(), 0777);
    for (const char* name : {TF::kAutoloadCounterFile, TF::kApplySentinelFile, TF::kAutoloadLogFile})
        std::remove((kDirectory + "/" + name).c_str());
}

std::string ReadFile(const std::string& path) {
    std::string text;
    TF::ReadText(path, text);
    return text;
}

void CheckFileAdapter() {
    ResetDirectory();
    int ran = 0;
    auto fail = [&ran]() {
        ++ran;
        return 1;
    };
    for (int start = 0; start < 2; ++start)
        Expect(TF::RunAutoload(kDirectory, true, 2, fail) == 1, "file: a failing start exits 1");
    {
        TF::AutoloadFileStore store(kDirectory);
        std::string text;
        bool present = false;
        int value = -1;
        Expect(store.ReadCounter(text, present) && present && VL::ParseCounter(text, value) &&
                   value == 2,
               "file: the counter persists across processes");
    }
    Expect(TF::RunAutoload(kDirectory, true, 2, fail) == 1 && ran == 2,
           "file: the start past the bound does not run");
    const std::string log = ReadFile(kDirectory + "/" + TF::kAutoloadLogFile);
    Expect(log.find("TILE_FILTER autoload gate=retries_exhausted failed_starts=2 retries=2") !=
               std::string::npos,
           "file: the log names the exhausted bound");

    std::remove((kDirectory + "/" + TF::kAutoloadCounterFile).c_str());
    auto succeed = [&ran]() {
        ++ran;
        return 0;
    };
    Expect(TF::RunAutoload(kDirectory, true, 2, succeed) == 0 && ran == 3,
           "file: a removed counter lets the start run");
    int value = -1;
    Expect(VL::ParseCounter(ReadFile(kDirectory + "/" + TF::kAutoloadCounterFile), value) &&
               value == 0,
           "file: a success writes counter 0");

    TF::WriteDurable(kDirectory + "/" + TF::kApplySentinelFile, "disabled\n");
    Expect(TF::RunAutoload(kDirectory, true, 2, succeed) == 0 && ran == 3,
           "file: the apply-disabled sentinel prevents the start");
    Expect(ReadFile(kDirectory + "/" + TF::kAutoloadLogFile).find("TILE_FILTER autoload gate=sentinel") !=
               std::string::npos,
           "file: the log names the sentinel");
    ResetDirectory();
}

// The watch start (issue #252). run gets the callback of the first good apply.
using GoodApply = std::function<void()>;
using Refuse = std::function<void(const std::string&)>;

void CheckWatchSwitch() {
    Expect(std::string(VL::kWatchSwitch) == "EDEN_VISIBILITY_AUTOLOAD_WATCH",
           "watch: the switch is EDEN_VISIBILITY_AUTOLOAD_WATCH");
}

void CheckWatchGate() {
    FakeStore off;
    int ran = 0;
    auto count = [&ran](const GoodApply&) {
        ++ran;
        return 0;
    };
    VL::Outcome outcome = VL::GuardWatch(off, false, 3, count);
    Expect(outcome.gate == VL::Gate::off && ran == 0 && off.writes == 0,
           "watch off: the watch does not run and no counter is written");

    FakeStore sentinel;
    sentinel.sentinel = true;
    outcome = VL::GuardWatch(sentinel, true, 3, count);
    Expect(outcome.gate == VL::Gate::sentinel && ran == 0 && sentinel.writes == 0,
           "watch sentinel: the sentinel prevents the watch start");

    FakeStore good;
    good.exists = true;
    good.text = VL::SerializeCounter(2);
    int counter_during_run = -1;
    int counter_before_apply = -1;
    outcome = VL::GuardWatch(good, true, 3, [&](const GoodApply& on_good_apply) {
        ++ran;
        counter_before_apply = good.Counter();
        on_good_apply();
        on_good_apply();
        counter_during_run = good.Counter();
        return 0;
    });
    Expect(outcome.gate == VL::Gate::start && ran == 1, "watch good: the watch runs once");
    Expect(counter_before_apply == 3, "watch good: the counter counts the start before the first apply");
    Expect(counter_during_run == 0, "watch good: the first good apply resets the counter while the watch runs");
    Expect(outcome.reset, "watch good: the outcome reports the reset");
    Expect(good.writes == 2, "watch good: a second good apply does not write the counter again");

    FakeStore failing;
    for (int start = 1; start <= 3; ++start) {
        outcome = VL::GuardWatch(failing, true, 3, [&ran](const GoodApply&) {
            ++ran;
            return 1;
        });
        Expect(outcome.gate == VL::Gate::start && failing.Counter() == start && !outcome.reset,
               "watch failing: a watch whose first apply fails keeps the counter");
    }
    outcome = VL::GuardWatch(failing, true, 3, count);
    Expect(outcome.gate == VL::Gate::retries_exhausted && ran == 4,
           "watch failing: the retry bound stops a failing watch start");

    FakeStore stopped;
    outcome = VL::GuardWatch(stopped, true, 3, count);
    Expect(outcome.gate == VL::Gate::start && outcome.exit_code == 0 && !outcome.reset &&
               stopped.Counter() == 1,
           "watch stopped: a watch that ends with no good apply keeps the counter");
}

void CheckWatchFileAdapter() {
    ResetDirectory();
    int ran = 0;
    Expect(TF::RunAutoloadWatch(kDirectory, true, 2,
                                [&ran](const GoodApply& on_good_apply, const Refuse&) {
                                    ++ran;
                                    on_good_apply();
                                    return 0;
                                }) == 0 &&
               ran == 1,
           "file watch: a good watch start exits 0");
    int value = -1;
    Expect(VL::ParseCounter(ReadFile(kDirectory + "/" + TF::kAutoloadCounterFile), value) && value == 0,
           "file watch: the first good apply writes counter 0");
    const std::string log = ReadFile(kDirectory + "/" + TF::kAutoloadLogFile);
    Expect(log.find("TILE_FILTER autoload gate=start failed_starts=0 retries=2\n") != std::string::npos,
           "file watch: the gate line is kept");
    Expect(log.find("TILE_FILTER autoload mode=watch\n") != std::string::npos,
           "file watch: the start appends one line that names the mode");
    Expect(log.find("TILE_FILTER autoload result=ok exit=0 counter=reset") != std::string::npos,
           "file watch: the result line is kept");

    ResetDirectory();
    for (int start = 0; start < 2; ++start)
        TF::RunAutoloadWatch(kDirectory, true, 2, [&ran](const GoodApply&, const Refuse&) {
            ++ran;
            return 1;
        });
    Expect(TF::RunAutoloadWatch(kDirectory, true, 2, [&ran](const GoodApply&, const Refuse&) {
               ++ran;
               return 0;
           }) == 1 &&
               ran == 3,
           "file watch: the bound stops a watch whose first apply fails");
    Expect(ReadFile(kDirectory + "/" + TF::kAutoloadLogFile).find("counter=kept") != std::string::npos,
           "file watch: a failing watch logs the kept counter");

    ResetDirectory();
    TF::WriteDurable(kDirectory + "/" + TF::kApplySentinelFile, "disabled\n");
    Expect(TF::RunAutoloadWatch(kDirectory, true, 2, [&ran](const GoodApply&, const Refuse&) {
               ++ran;
               return 0;
           }) == 0 &&
               ran == 3,
           "file watch: the apply-disabled sentinel prevents the watch start");
    Expect(ReadFile(kDirectory + "/" + TF::kAutoloadLogFile).find("mode=watch") == std::string::npos,
           "file watch: a prevented start logs no mode line");

    ResetDirectory();
    TF::RunAutoload(kDirectory, true, 2, []() { return 0; });
    Expect(ReadFile(kDirectory + "/" + TF::kAutoloadLogFile).find("mode=") == std::string::npos,
           "file apply-once: the apply-once start logs no mode line");
    ResetDirectory();
}

// Issue #298: every return of 1 or 2 in the watch start names its reason in autoload.log.
void CheckWatchRefusalLines() {
    ResetDirectory();
    Expect(TF::RunAutoloadWatch(kDirectory, true, 2, [](const GoodApply&, const Refuse&) { return 1; }) == 1,
           "refusal: a watch start that returns 1 exits 1");
    const std::string log = ReadFile(kDirectory + "/" + TF::kAutoloadLogFile);
    Expect(log.find("TILE_FILTER autoload refused reason=watch_failed\n") != std::string::npos,
           "refusal: an exit 1 with no named reason is logged as watch_failed");
    Expect(log.find("TILE_FILTER autoload refused reason=watch_failed\n"
                    "TILE_FILTER autoload result=failed exit=1 counter=kept\n") != std::string::npos,
           "refusal: the refused line comes before the result line");

    ResetDirectory();
    TF::RunAutoloadWatch(kDirectory, true, 1, [](const GoodApply&, const Refuse&) { return 1; });
    int ran = 0;
    Expect(TF::RunAutoloadWatch(kDirectory, true, 1, [&ran](const GoodApply&, const Refuse&) {
               ++ran;
               return 0;
           }) == 1 && ran == 0,
           "refusal: the retry bound stops the watch start with exit 1");
    Expect(ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
               .find("TILE_FILTER autoload refused reason=retries_exhausted\n") != std::string::npos,
           "refusal: the retry bound is logged as retries_exhausted");
    ResetDirectory();
}

// Issue #298: the watch start hashes the installed ELF even when argv[0] is a bare name that does not
// open, and each refusal of the start names its reason in autoload.log.
TF::WatchStartInputs ValidStartInputs() {
    TF::WatchStartInputs in;
    in.argv0 = "tile-filter.elf";
    in.installed_elfs = {kDirectory + "/installed.elf"};
    in.fetch_switch = "1";
    in.cache_switch = "autoload-check/cache.csv";
    in.catalog_switch = "autoload-check/catalog.txt";
    return in;
}

void PrepareStartFiles() {
    ResetDirectory();
    TF::WriteDurable(kDirectory + "/installed.elf", "tile-filter autoload test\n");
    TF::WriteDurable(kDirectory + "/catalog.txt", "");
    TF::WriteDurable(kDirectory + "/cache.csv", "");
}

int StartWatch(const TF::WatchStartInputs& in) {
    return TF::RunAutoloadWatch(kDirectory, true, 3, [&in](const GoodApply&, const Refuse& refuse) {
        const TF::WatchStart start = TF::CheckWatchStart(in);
        if (start.refusal != nullptr) {
            refuse(start.refusal);
            return start.exit_code;
        }
        return 0;
    });
}

void CheckWatchStartElfPath() {
    PrepareStartFiles();
    const TF::WatchStart bare = TF::CheckWatchStart(ValidStartInputs());
    Expect(bare.refusal == nullptr, "elf path: a bare argv0 that does not open still starts");
    Expect(bare.elf_sha256 == "57047e4a46d095c9f82269281f1d79705daf3976d8454d0fa49f30168fac7959",
           "elf path: the start hashes the installed ELF, not argv0");

    TF::WatchStartInputs missing_argv = ValidStartInputs();
    missing_argv.argv0 = "/nonexistent/autoload-check/tile-filter.elf";
    const TF::WatchStart nonexistent = TF::CheckWatchStart(missing_argv);
    Expect(nonexistent.refusal == nullptr &&
               nonexistent.elf_sha256 == "57047e4a46d095c9f82269281f1d79705daf3976d8454d0fa49f30168fac7959",
           "elf path: a nonexistent argv0 path still hashes the installed ELF");

    TF::WatchStartInputs fallback = ValidStartInputs();
    fallback.installed_elfs = {kDirectory + "/absent.elf"};
    fallback.argv0 = kDirectory + "/installed.elf";
    const TF::WatchStart from_argv = TF::CheckWatchStart(fallback);
    Expect(from_argv.refusal == nullptr &&
               from_argv.elf_sha256 == "57047e4a46d095c9f82269281f1d79705daf3976d8454d0fa49f30168fac7959",
           "elf path: argv0 hashes the ELF when no installed copy opens");
    ResetDirectory();
}

void CheckWatchStartRefusals() {
    PrepareStartFiles();
    TF::WatchStartInputs no_elf = ValidStartInputs();
    no_elf.argv0 = "tile-filter.elf";
    no_elf.installed_elfs = {kDirectory + "/absent.elf"};
    Expect(StartWatch(no_elf) == 1 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
                   .find("TILE_FILTER autoload refused reason=elf_unhashable\n") != std::string::npos,
           "refusal: an ELF that cannot be hashed exits 1 with elf_unhashable");

    PrepareStartFiles();
    TF::WatchStartInputs endpoint = ValidStartInputs();
    endpoint.endpoint_switch = "bogus";
    Expect(StartWatch(endpoint) == 2 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
                   .find("TILE_FILTER autoload refused reason=endpoint_invalid\n") != std::string::npos,
           "refusal: an invalid endpoint switch exits 2 with endpoint_invalid");

    PrepareStartFiles();
    TF::WatchStartInputs unlisted = ValidStartInputs();
    unlisted.unlisted_switch = "27847793";
    Expect(StartWatch(unlisted) == 1 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
                   .find("TILE_FILTER autoload refused reason=unlisted_invalid\n") != std::string::npos,
           "refusal: an invalid unlisted-users switch exits 1 with unlisted_invalid");

    PrepareStartFiles();
    TF::WatchStartInputs unlisted_needs = ValidStartInputs();
    unlisted_needs.unlisted_switch = "278477937";
    Expect(StartWatch(unlisted_needs) == 1 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
                   .find("TILE_FILTER autoload refused reason=unlisted_needs_native_ownership\n") !=
                   std::string::npos,
           "refusal: unlisted users without native and ownership exit 1 with a named reason");

    PrepareStartFiles();
    TF::WatchStartInputs cache = ValidStartInputs();
    cache.cache_switch = nullptr;
    Expect(StartWatch(cache) == 1 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
                   .find("TILE_FILTER autoload refused reason=cache_unset\n") != std::string::npos,
           "refusal: an unset cache switch exits 1 with cache_unset");

    PrepareStartFiles();
    TF::WatchStartInputs catalog = ValidStartInputs();
    catalog.catalog_switch = "autoload-check/absent-catalog.txt";
    Expect(StartWatch(catalog) == 1 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile)
                   .find("TILE_FILTER autoload refused reason=catalog_unreadable\n") != std::string::npos,
           "refusal: an unreadable catalog exits 1 with catalog_unreadable");

    PrepareStartFiles();
    Expect(StartWatch(ValidStartInputs()) == 0 &&
               ReadFile(kDirectory + "/" + TF::kAutoloadLogFile).find("refused") == std::string::npos,
           "refusal: a valid start logs no refusal line");
    ResetDirectory();
}

void CheckWatchStartOneGateLine() {
    PrepareStartFiles();
    StartWatch(ValidStartInputs());
    const std::string log = ReadFile(kDirectory + "/" + TF::kAutoloadLogFile);
    std::size_t gates = 0;
    for (std::size_t at = log.find("gate=start"); at != std::string::npos;
         at = log.find("gate=start", at + 1))
        ++gates;
    Expect(gates == 1, "one start writes one gate=start line");
    ResetDirectory();
}

// Issue #299: the watch start finds its installed ELF on any USB port, and the app folder copy comes last.
void CheckInstalledElfCandidates() {
    const std::vector<std::string> candidates = TF::InstalledElfCandidates();
    Expect(candidates.size() == 9, "installed elf: eight USB ports and the app folder copy are candidates");
    for (std::size_t port = 0; port < 8; ++port) {
        const std::string path = "/mnt/usb" + std::to_string(port) + "/ps5_autoloader/tile-filter.elf";
        Expect(port < candidates.size() && candidates[port] == path,
               "installed elf: every USB port from usb0 to usb7 is a candidate in port order");
    }
    Expect(!candidates.empty() && candidates.back() == "/data/homebrew/PPSA98515/tile-filter.elf",
           "installed elf: the app folder copy is the last candidate");
}

void CheckWatchStartChecks() {
    CheckWatchStartElfPath();
    CheckWatchStartRefusals();
    CheckWatchStartOneGateLine();
    CheckInstalledElfCandidates();
}

} // namespace

int main() {
    CheckRetriesSwitch();
    CheckCounterText();
    CheckOff();
    CheckSentinel();
    CheckSuccessResets();
    CheckBoundedRetries();
    CheckCrashCounts();
    CheckCounterFaults();
    CheckGateNames();
    CheckFileAdapter();
    CheckWatchSwitch();
    CheckWatchGate();
    CheckWatchFileAdapter();
    CheckWatchRefusalLines();
    CheckWatchStartChecks();
    if (failures != 0) {
        std::printf("%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("visibility autoload check passed\n");
    return EXIT_SUCCESS;
}
