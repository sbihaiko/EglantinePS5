// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the resident primary-user probe payload log fields (spec #195, issue #228).
// The expected values are literal log lines from the spec of issue #205, not computed here.
// Build with /usr/bin/c++ on the host; the release workflow builds the payload ELF.
#include "primary_user_probe.h"
#include "primary_user_probe_payload.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace Eden::PrimaryUserProbe;

int failures = 0;

void ExpectText(const std::string& actual, const std::string& expected, const char* what) {
    if (actual != expected) {
        std::fprintf(stderr, "FAIL: %s\n  expected: %s\n  actual:   %s\n", what, expected.c_str(),
                     actual.c_str());
        ++failures;
    }
}

void Expect(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

Sample ValidSample(std::int64_t t_ms) {
    Sample sample;
    sample.t_ms = t_ms;
    sample.home_group = 0;
    sample.home_users = {10000001};
    sample.foreground = 10000001;
    sample.launcher = 10000001;
    sample.controllers = {10000001};
    sample.octet = {10000001, -1, -1, -1};
    return sample;
}

void CheckPayloadSampleFormat() {
    PayloadSample sample;
    sample.t_ms = 1250;
    sample.login_rc = 0;
    sample.login = {10000001, 10000002};
    ExpectText(FormatPayloadSample(sample),
               "EDEN_PRIMARY_USER_PAYLOAD t_ms=1250 login_rc=0x0 login=10000001,10000002",
               "payload sample line with two login users");

    PayloadSample empty;
    empty.t_ms = 1500;
    empty.login_rc = 0x80960002u;
    ExpectText(FormatPayloadSample(empty),
               "EDEN_PRIMARY_USER_PAYLOAD t_ms=1500 login_rc=0x80960002 login=-",
               "payload sample line without login users");
}

void CheckPayloadSampleParse() {
    PayloadSample parsed;
    Expect(ParsePayloadSample(
               "EDEN_PRIMARY_USER_PAYLOAD t_ms=1250 login_rc=0x0 login=10000001,10000002", parsed),
           "payload sample line parses");
    Expect(parsed.t_ms == 1250, "payload sample t_ms is 1250");
    Expect(parsed.login_rc == 0, "payload sample login_rc is 0");
    Expect(parsed.login.size() == 2 && parsed.login[0] == 10000001 &&
               parsed.login[1] == 10000002,
           "payload sample login users are 10000001 and 10000002");

    PayloadSample extra;
    Expect(!ParsePayloadSample(
               "EDEN_PRIMARY_USER_PAYLOAD t_ms=1250 login_rc=0x0 login=- extra=1", extra),
           "payload sample line with an unknown key is rejected");
}

void CheckParsersDoNotCross() {
    const std::string payload_line =
        "EDEN_PRIMARY_USER_PAYLOAD t_ms=1250 login_rc=0x0 login=10000001";
    Sample sample;
    Expect(!ParseSample(payload_line, sample), "the #205 parser rejects a payload line");

    PayloadSample payload;
    const std::string probe_line = FormatSample(ValidSample(250));
    Expect(!ParsePayloadSample(probe_line, payload),
           "the payload parser rejects a #205 sample line");
}

void CheckProbeSampleFromPayloadParses() {
    Sample parsed;
    Expect(ParseSample(FormatSample(ValidSample(250)), parsed),
           "a #205 sample written by the payload parses with the #205 parser");
    Expect(parsed.t_ms == 250, "the parsed #205 sample keeps t_ms 250");
}

void CheckStopLine() {
    ExpectText(FormatStop(5000), "EDEN_PRIMARY_USER_STOP t_ms=5000", "stop line on TERM");
}

const char* NoSwitches(const char*) {
    return nullptr;
}

const char* OnlyShellSwitchOn(const char* name) {
    return std::strcmp(name, kShellSwitch) == 0 ? "1" : nullptr;
}

void CheckSwitches() {
    Expect(ReadSwitch(kShellSwitch, OnlyShellSwitchOn), "the shell switch reads 1 as on");
    Expect(!ReadSwitch(kShellSwitch, NoSwitches), "the shell switch is off when unset");
}

void CheckWalkableRecord() {
    constexpr std::size_t kMin = 100;
    Expect(IsWalkableRecord(100, 0, 1000, kMin), "a record of the minimum size is walkable");
    Expect(IsWalkableRecord(900, 100, 1000, kMin), "a record that ends at the buffer end is walkable");
    Expect(!IsWalkableRecord(99, 0, 1000, kMin), "a record smaller than the fields read is rejected");
    Expect(!IsWalkableRecord(0, 0, 1000, kMin), "a zero-size record is rejected");
    Expect(!IsWalkableRecord(-1, 0, 1000, kMin), "a negative size is rejected");
    Expect(!IsWalkableRecord(901, 100, 1000, kMin),
           "a record that runs past the buffer end is rejected");
    Expect(!IsWalkableRecord(100, 1001, 1000, kMin), "an offset past the buffer is rejected");
}

void CheckShellProcessNames() {
    Expect(IsShellProcess("SceShellUI"), "SceShellUI is the shell process");
    Expect(IsShellProcess("SceShellCore"), "SceShellCore is the shell process");
    Expect(!IsShellProcess("SceAppDbUi"), "another system process is not the shell process");
    Expect(!IsShellProcess("SceShellUIX"), "a longer name is not the shell process");
}

void CheckShellSampleFormat() {
    ShellSample found;
    found.t_ms = 1250;
    found.process = "SceShellUI";
    found.pid = 812;
    found.user = 10000001;
    found.rc = 0;
    ExpectText(FormatShellSample(found),
               "EDEN_PRIMARY_USER_SHELL t_ms=1250 process=SceShellUI pid=812 user=10000001 rc=0x0",
               "shell line with the shell process found");

    ShellSample missing;
    missing.t_ms = 1500;
    missing.rc = 0x16;
    ExpectText(FormatShellSample(missing),
               "EDEN_PRIMARY_USER_SHELL t_ms=1500 process=- pid=-1 user=-1 rc=0x16",
               "shell line without a shell process");
}

void CheckShellSampleParse() {
    ShellSample parsed;
    Expect(ParseShellSample(
               "EDEN_PRIMARY_USER_SHELL t_ms=1250 process=SceShellCore pid=812 user=10000001 rc=0x0",
               parsed),
           "shell line parses");
    Expect(parsed.t_ms == 1250 && parsed.process == "SceShellCore" && parsed.pid == 812 &&
               parsed.user == 10000001 && parsed.rc == 0,
           "shell line fields parse to 1250, SceShellCore, 812, 10000001 and 0");

    ShellSample other;
    Expect(!ParseShellSample(
               "EDEN_PRIMARY_USER_SHELL t_ms=1250 process=SceAppDbUi pid=812 user=10000001 rc=0x0",
               other),
           "shell line rejects a process that is not the shell");
    Expect(!ParseShellSample(
               "EDEN_PRIMARY_USER_SHELL t_ms=1250 process=- pid=-1 user=-1 rc=0x0 extra=1", other),
           "shell line with an unknown key is rejected");
}

void CheckDebounceOnMixedLog() {
    std::string log;
    log += FormatSample(ValidSample(250)) + "\n";
    log += FormatSample(ValidSample(500)) + "\n";
    log += FormatPayloadSample(PayloadSample{250, 0, {10000001}}) + "\n";
    log += FormatSample(ValidSample(750)) + "\n";
    log += FormatStop(800) + "\n";
    const ReplayResult result = Replay(log);
    Expect(result.samples == 3, "replay counts three #205 samples and ignores the new lines");
    Expect(result.debounce.size() == 5,
           "replay gives one accepted record for each of the five #205 signals");
    for (const DebounceRecord& record : result.debounce) {
        Expect(record.accepted, "debounce record is accepted");
        Expect(record.t_ms == 750, "debounce accepts at the third identical sample, t_ms 750");
        Expect(record.user == 10000001, "debounce accepts user 10000001");
    }
}

}  // namespace

int main() {
    CheckPayloadSampleFormat();
    CheckPayloadSampleParse();
    CheckParsersDoNotCross();
    CheckProbeSampleFromPayloadParses();
    CheckStopLine();
    CheckSwitches();
    CheckWalkableRecord();
    CheckShellProcessNames();
    CheckShellSampleFormat();
    CheckShellSampleParse();
    CheckDebounceOnMixedLog();
    if (failures != 0) {
        std::fprintf(stderr, "eden-primary-user-payload-check: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("eden-primary-user-payload-check: ok\n");
    return 0;
}
