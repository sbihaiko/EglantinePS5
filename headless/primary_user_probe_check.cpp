// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_PRIMARY_USER_PROBE (primary_user_probe.h, issue #205): the switch, the candidate sample
// line, the log parsers and the three-sample debounce rule, written with assert(). Runs on the
// host. With a log file path it prints the events and debounce result that the log holds.
#include "primary_user_probe.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace Eden::PrimaryUserProbe;

const char* g_lookup_value = nullptr;
int g_lookup_count = 0;

const char* CountingLookup(const char* name) {
    assert(std::string_view{name} == kSwitch);
    ++g_lookup_count;
    return g_lookup_value;
}

void AppendLe32(std::string& bytes, std::int32_t value) {
    const auto bits = static_cast<std::uint32_t>(value);
    for (int shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<char>((bits >> shift) & 0xff));
}

void PutLe32(std::string& bytes, std::size_t offset, std::int32_t value) {
    const auto bits = static_cast<std::uint32_t>(value);
    for (int shift = 0; shift < 32; shift += 8)
        bytes[offset + static_cast<std::size_t>(shift / 8)] =
            static_cast<char>((bits >> shift) & 0xff);
}

Sample MakeSample(std::int64_t t_ms, bool event_trigger, std::int32_t home_user,
                  std::int32_t foreground_user) {
    Sample s;
    s.t_ms = t_ms;
    s.event_trigger = event_trigger;
    s.home_group = 0;
    s.home_group_rc = 0;
    s.home_file_group = 0;
    s.home_users = {home_user};
    s.home_registered = {home_user, 0x10000001};
    s.home_registered_rc = 0;
    s.foreground = foreground_user;
    s.foreground_rc = 0;
    s.launcher = foreground_user;
    s.launcher_rc = 0;
    // The controller and octet bindings stay on the first user; only Home/UI switches users.
    s.controllers = {0x10000000};
    s.octet = {0x10000000, -1, -1, -1};
    s.event_rc = kSdkNoEvent;
    return s;
}

void TestSwitch() {
    assert(std::string_view{kSwitch} == "EDEN_PRIMARY_USER_PROBE");
    assert(kPollMs == 250);
    assert(kAgreeSamples == 3);
    assert(std::string_view{kHomeListPath} == "/system_data/priv/home/user_list.dat");
    assert(std::string_view{kOctetOwnerPath} == "/data/octet/owner");
    // The switch is off when unset, empty or "0", and on for any other value.
    assert(!Enabled(nullptr));
    assert(!Enabled(""));
    assert(!Enabled("0"));
    assert(Enabled("1"));
    assert(Enabled("on"));
    // Read once: the lookup runs one time and the answer comes from it.
    g_lookup_value = nullptr;
    g_lookup_count = 0;
    assert(!Read(CountingLookup));
    assert(g_lookup_count == 1);
    g_lookup_value = "1";
    g_lookup_count = 0;
    assert(Read(CountingLookup));
    assert(g_lookup_count == 1);
    g_lookup_value = "0";
    g_lookup_count = 0;
    assert(!Read(CountingLookup));
    assert(g_lookup_count == 1);
}

void TestLogLines() {
    assert(FormatStart() == "EDEN_PRIMARY_USER_PROBE state=on poll_ms=250 agree=3");

    Sample s;
    s.t_ms = 500;
    s.event_trigger = false;
    s.home_group = 0;
    s.home_group_rc = 0;
    s.home_file_group = 0;
    s.home_users = {0x10000000};
    s.home_registered = {0x10000000, 0x10000001};
    s.home_registered_rc = 0;
    s.foreground = 0x10000000;
    s.foreground_rc = 0;
    s.launcher = 0x10000001;
    s.launcher_rc = 0;
    s.controllers = {0x10000000, 0x10000001};
    s.octet = {0x10000000, -1, -1, -1};
    s.event_rc = 0x80960007u;
    const std::string line = FormatSample(s);
    assert(line ==
           "EDEN_PRIMARY_USER_SAMPLE t_ms=500 trigger=poll home_group=0 home_group_rc=0x0 "
           "home_file_group=0 home_users=268435456 home_registered=268435456,268435457 "
           "home_registered_rc=0x0 foreground=268435456 foreground_rc=0x0 launcher=268435457 "
           "launcher_rc=0x0 controllers=268435456,268435457 octet=268435456,-1,-1,-1 "
           "event_rc=0x80960007");
    Sample parsed;
    assert(ParseSample(line, parsed));
    assert(parsed.t_ms == 500);
    assert(!parsed.event_trigger);
    assert(parsed.home_group == 0);
    assert(parsed.home_group_rc == 0);
    assert(parsed.home_file_group == 0);
    assert(parsed.home_users == std::vector<std::int32_t>({0x10000000}));
    assert(parsed.home_registered == std::vector<std::int32_t>({0x10000000, 0x10000001}));
    assert(parsed.home_registered_rc == 0);
    assert(parsed.foreground == 0x10000000);
    assert(parsed.foreground_rc == 0);
    assert(parsed.launcher == 0x10000001);
    assert(parsed.launcher_rc == 0);
    assert(parsed.controllers == std::vector<std::int32_t>({0x10000000, 0x10000001}));
    assert(parsed.octet == (std::array<std::int32_t, 4>{0x10000000, -1, -1, -1}));
    assert(parsed.event_rc == 0x80960007u);

    // The probe line keeps its fields when a log prefix comes before it.
    const std::string prefixed =
        "[   1.250000] Input <Info> headless/primary_user_probe_runtime.cpp:1:Log: " + line;
    Sample prefixed_parsed;
    assert(ParseSample(prefixed, prefixed_parsed));
    assert(prefixed_parsed.t_ms == 500);
    assert(prefixed_parsed.home_users == std::vector<std::int32_t>({0x10000000}));
    assert(prefixed_parsed.octet == (std::array<std::int32_t, 4>{0x10000000, -1, -1, -1}));

    // An event-triggered sample with empty lists reads back as empty.
    Sample empty;
    empty.t_ms = 0;
    empty.event_trigger = true;
    empty.home_group_rc = 0x80960002u;
    empty.event_rc = 0x80960002u;
    const std::string empty_line = FormatSample(empty);
    assert(empty_line ==
           "EDEN_PRIMARY_USER_SAMPLE t_ms=0 trigger=event home_group=-1 home_group_rc=0x80960002 "
           "home_file_group=-1 home_users=- home_registered=- home_registered_rc=0x0 foreground=-1 "
           "foreground_rc=0x0 launcher=-1 launcher_rc=0x0 controllers=- octet=-1,-1,-1,-1 "
           "event_rc=0x80960002");
    Sample empty_parsed;
    assert(ParseSample(empty_line, empty_parsed));
    assert(empty_parsed.t_ms == 0);
    assert(empty_parsed.event_trigger);
    assert(empty_parsed.home_group == -1);
    assert(empty_parsed.home_group_rc == 0x80960002u);
    assert(empty_parsed.home_file_group == -1);
    assert(empty_parsed.home_users.empty());
    assert(empty_parsed.home_registered.empty());
    assert(empty_parsed.foreground == -1);
    assert(empty_parsed.launcher == -1);
    assert(empty_parsed.controllers.empty());
    assert(empty_parsed.octet == (std::array<std::int32_t, 4>{-1, -1, -1, -1}));
    assert(empty_parsed.event_rc == 0x80960002u);

    // Malformed sample lines are refused, not half-read.
    Sample bad;
    assert(!ParseSample("", bad));
    assert(!ParseSample("EDEN_PRIMARY_USER_DEBOUNCE t_ms=1 signal=home state=accepted user=1 "
                        "agree=3",
                        bad));
    assert(!ParseSample(line.substr(0, line.size() - 20), bad));
    assert(!ParseSample(line + " extra=1", bad));
    assert(!ParseSample(line.substr(0, line.find("home_group=")) + "home_group=abc" +
                            line.substr(line.find("home_group=") + 11),
                        bad));
}

void TestEvents() {
    Event login{100, kEventLogin, 0x10000000};
    const std::string login_line = FormatEvent(login);
    assert(login_line == "EDEN_PRIMARY_USER_EVENT t_ms=100 type=0 event=login user=268435456");
    Event parsed;
    assert(ParseEvent(login_line, parsed));
    assert(parsed.t_ms == 100);
    assert(parsed.type == kEventLogin);
    assert(parsed.user == 0x10000000);

    Event logout{250, kEventLogout, 0x10000001};
    assert(FormatEvent(logout) ==
           "EDEN_PRIMARY_USER_EVENT t_ms=250 type=1 event=logout user=268435457");
    assert(ParseEvent(FormatEvent(logout), parsed));
    assert(parsed.t_ms == 250);
    assert(parsed.type == kEventLogout);
    assert(parsed.user == 0x10000001);

    Event other{300, 7, 0x10000000};
    const std::string other_line = FormatEvent(other);
    assert(other_line == "EDEN_PRIMARY_USER_EVENT t_ms=300 type=7 event=other user=268435456");
    assert(ParseEvent(other_line, parsed));
    assert(parsed.type == 7);

    assert(!ParseEvent("", parsed));
    assert(!ParseEvent("EDEN_PRIMARY_USER_SAMPLE t_ms=0 trigger=poll", parsed));
    assert(!ParseEvent("EDEN_PRIMARY_USER_EVENT t_ms=1 type=0 event=logout user=1", parsed));
}

void TestDebounceLine() {
    DebounceRecord accepted{500, Signal::Home, true, 0x10000000, 3};
    const std::string line = FormatDebounce(accepted);
    assert(line ==
           "EDEN_PRIMARY_USER_DEBOUNCE t_ms=500 signal=home state=accepted user=268435456 "
           "agree=3");
    DebounceRecord parsed;
    assert(ParseDebounce(line, parsed));
    assert(parsed.t_ms == 500);
    assert(parsed.signal == Signal::Home);
    assert(parsed.accepted);
    assert(parsed.user == 0x10000000);
    assert(parsed.agree == 3);

    DebounceRecord invalid{750, Signal::Controller, false, -1, 0};
    const std::string invalid_line = FormatDebounce(invalid);
    assert(invalid_line ==
           "EDEN_PRIMARY_USER_DEBOUNCE t_ms=750 signal=controller state=invalid user=-1 agree=0");
    assert(ParseDebounce(invalid_line, parsed));
    assert(parsed.t_ms == 750);
    assert(parsed.signal == Signal::Controller);
    assert(!parsed.accepted);
    assert(parsed.user == -1);
    assert(parsed.agree == 0);

    assert(!ParseDebounce("", parsed));
    assert(!ParseDebounce("EDEN_PRIMARY_USER_DEBOUNCE t_ms=1 signal=home state=maybe user=1 "
                          "agree=3",
                          parsed));
    assert(!ParseDebounce("EDEN_PRIMARY_USER_DEBOUNCE t_ms=1 signal=nonexistent state=accepted "
                          "user=1 agree=3",
                          parsed));
}

void TestHomeFiles() {
    // user_list.dat holds the current group index as an int32 at offset 0x44.
    std::string user_list(0x48, '\0');
    PutLe32(user_list, 0x44, 3);
    std::int32_t group = -1;
    assert(ParseCurrentGroupIndex(user_list, group));
    assert(group == 3);
    assert(!ParseCurrentGroupIndex(std::string(0x47, '\0'), group));
    PutLe32(user_list, 0x44, -1);
    assert(!ParseCurrentGroupIndex(user_list, group));

    // The group file holds up to 16 int32 user ids, and -1 ends the list.
    std::string group_bytes;
    AppendLe32(group_bytes, 0x10000000);
    AppendLe32(group_bytes, -1);
    AppendLe32(group_bytes, 0x10000001);
    assert(ParseGroupUsers(group_bytes) == std::vector<std::int32_t>({0x10000000}));
    assert(ParseGroupUsers(std::string{}).empty());
    std::string none;
    AppendLe32(none, -1);
    none.push_back('\0');
    assert(ParseGroupUsers(none).empty());
    std::string full;
    for (int i = 0; i < 20; ++i)
        AppendLe32(full, 0x10000100 + i);
    const std::vector<std::int32_t> sixteen = ParseGroupUsers(full);
    assert(sixteen.size() == 16);
    assert(sixteen.front() == 0x10000100);
    assert(sixteen.back() == 0x1000010f);
    // A trailing partial int32 is not read as a user id.
    std::string partial;
    AppendLe32(partial, 0x10000000);
    partial.append("\x01\x02", 2);
    assert(ParseGroupUsers(partial) == std::vector<std::int32_t>({0x10000000}));
}

void TestOctetOwner() {
    assert(ParseOctetOwner("10000000\n") == 0x10000000);
    assert(ParseOctetOwner("10000001") == 0x10000001);
    assert(ParseOctetOwner(" 10000002 \r\n") == 0x10000002);
    assert(ParseOctetOwner("0x10000003") == 0x10000003);
    assert(ParseOctetOwner("0\n") == -1);
    assert(ParseOctetOwner("ffffffff\n") == -1);
    assert(ParseOctetOwner("0xffffffff") == -1);
    assert(ParseOctetOwner("") == -1);
    assert(ParseOctetOwner("nothex") == -1);
    assert(ParseOctetOwner("-1") == -1);
    assert(ParseOctetOwner("100000000") == -1);
}

void TestReadings() {
    Sample s;
    s.home_users = {0x10000000};
    s.foreground = 0x10000000;
    s.foreground_rc = 0;
    s.launcher = 0x10000000;
    s.launcher_rc = 0;
    s.controllers = {0x10000000};
    s.octet = {0x10000000, -1, -1, -1};
    Readings r = Read(s);
    for (std::size_t i = 0; i < kSignalCount; ++i) {
        assert(r.valid[i]);
        assert(r.value[i] == 0x10000000);
    }

    // Home: one user is a reading, none or two different users is not.
    s.home_users = {0x10000000, 0x10000000};
    assert(Read(s).valid[Index(Signal::Home)]);
    s.home_users = {0x10000000, 0x10000001};
    assert(!Read(s).valid[Index(Signal::Home)]);
    s.home_users.clear();
    assert(!Read(s).valid[Index(Signal::Home)]);

    // Foreground: the rc must be zero and the user valid.
    s.foreground = -1;
    s.foreground_rc = 0x80960002u;
    assert(!Read(s).valid[Index(Signal::Foreground)]);
    s.foreground = 0x10000001;
    s.foreground_rc = 0x80960002u;
    assert(!Read(s).valid[Index(Signal::Foreground)]);
    s.foreground_rc = 0;
    assert(Read(s).valid[Index(Signal::Foreground)]);
    assert(Read(s).value[Index(Signal::Foreground)] == 0x10000001);

    // Launcher: same rule.
    s.launcher = -1;
    s.launcher_rc = 0;
    assert(!Read(s).valid[Index(Signal::Launcher)]);
    s.launcher = 0x10000001;
    s.launcher_rc = 0x80960002u;
    assert(!Read(s).valid[Index(Signal::Launcher)]);

    // Controllers: one distinct bound user, duplicates collapse, two users are ambiguous.
    s.controllers = {};
    assert(!Read(s).valid[Index(Signal::Controller)]);
    s.controllers = {0x10000000, 0x10000000};
    assert(Read(s).valid[Index(Signal::Controller)]);
    s.controllers = {0x10000000, 0x10000001};
    assert(!Read(s).valid[Index(Signal::Controller)]);

    // Octet: one distinct bound user in the four slots, none or two is invalid.
    s.octet = {-1, -1, -1, -1};
    assert(!Read(s).valid[Index(Signal::Octet)]);
    s.octet = {0x10000000, 0x10000000, -1, -1};
    assert(Read(s).valid[Index(Signal::Octet)]);
    s.octet = {0x10000000, -1, 0x10000001, -1};
    assert(!Read(s).valid[Index(Signal::Octet)]);
}

void TestDebouncer() {
    // Three identical samples accept the user on the third sample, at the 250 ms poll.
    Debouncer d;
    Debouncer::Change c = d.Feed(true, 0x10000000);
    assert(!c.accepted);
    assert(!c.invalid);
    assert(d.Streak() == 1);
    c = d.Feed(true, 0x10000000);
    assert(!c.accepted);
    assert(d.Streak() == 2);
    assert(!d.HasAccepted());
    c = d.Feed(true, 0x10000000);
    assert(c.accepted);
    assert(!c.invalid);
    assert(c.user == 0x10000000);
    assert(c.agree == 3);
    assert(d.HasAccepted());
    assert(d.Accepted() == 0x10000000);
    // A fourth identical sample does not accept again.
    c = d.Feed(true, 0x10000000);
    assert(!c.accepted);
    assert(!c.invalid);

    // A different user restarts the streak and is accepted after three of its own samples.
    d = Debouncer{};
    d.Feed(true, 0x10000000);
    d.Feed(true, 0x10000000);
    c = d.Feed(true, 0x10000001);
    assert(!c.accepted);
    assert(d.Streak() == 1);
    assert(!d.Feed(true, 0x10000001).accepted);
    assert(d.Streak() == 2);
    c = d.Feed(true, 0x10000001);
    assert(c.accepted);
    assert(c.user == 0x10000001);
    assert(d.Accepted() == 0x10000001);

    // An invalid sample is reported once, resets the streak and suspends accepting until three
    // valid samples agree again, even when the same user returns.
    d = Debouncer{};
    d.Feed(true, 0x10000000);
    d.Feed(true, 0x10000000);
    c = d.Feed(false, -1);
    assert(c.invalid);
    assert(!c.accepted);
    assert(c.user == -1);
    assert(c.agree == 0);
    assert(d.Streak() == 0);
    c = d.Feed(false, -1);
    assert(!c.invalid);
    assert(!c.accepted);
    c = d.Feed(true, 0x10000000);
    assert(!c.accepted);
    assert(d.Streak() == 1);
    assert(!d.Feed(true, 0x10000000).accepted);
    c = d.Feed(true, 0x10000000);
    assert(c.accepted);
    assert(c.user == 0x10000000);
    assert(c.agree == 3);

    // After an accepted user, an invalid sample suspends, and the same user is accepted again
    // only after three new valid samples.
    d = Debouncer{};
    d.Feed(true, 0x10000000);
    d.Feed(true, 0x10000000);
    assert(d.Feed(true, 0x10000000).accepted);
    c = d.Feed(false, -1);
    assert(c.invalid);
    d.Feed(true, 0x10000000);
    d.Feed(true, 0x10000000);
    c = d.Feed(true, 0x10000000);
    assert(c.accepted);
    assert(c.user == 0x10000000);
    assert(c.agree == 3);

    // After an accepted user and an invalid sample, a different user is accepted at its third
    // valid sample.
    d = Debouncer{};
    d.Feed(true, 0x10000000);
    d.Feed(true, 0x10000000);
    assert(d.Feed(true, 0x10000000).accepted);
    assert(d.Feed(false, -1).invalid);
    d.Feed(true, 0x10000001);
    d.Feed(true, 0x10000001);
    c = d.Feed(true, 0x10000001);
    assert(c.accepted);
    assert(c.user == 0x10000001);
    assert(d.Accepted() == 0x10000001);
}

void TestReplay() {
    const std::int32_t a = 0x10000000;
    const std::int32_t b = 0x10000001;
    std::string log =
        "[   0.000000] Input <Info> x:Log: EDEN_PRIMARY_USER_PROBE state=on poll_ms=250 agree=3\n";
    log += FormatSample(MakeSample(0, false, a, a)) + "\n";
    log += FormatSample(MakeSample(250, false, a, a)) + "\n";
    log += FormatSample(MakeSample(500, false, a, a)) + "\n";
    log += FormatDebounce(DebounceRecord{500, Signal::Home, true, a, 3}) + "\n";
    log += FormatEvent(Event{600, kEventLogin, b}) + "\n";
    log += FormatSample(MakeSample(600, true, b, a)) + "\n";
    log += FormatSample(MakeSample(850, false, b, a)) + "\n";
    log += FormatSample(MakeSample(1100, false, b, a)) + "\n";
    log += "some other line\n";

    const ReplayResult result = Replay(log);
    assert(result.samples == 6);
    assert(result.events.size() == 1);
    assert(result.events[0].t_ms == 600);
    assert(result.events[0].type == kEventLogin);
    assert(result.events[0].user == b);
    // Five signals accept a at t=500, and only home accepts b at t=1100. The replay does not
    // count the logged debounce line a second time.
    assert(result.debounce.size() == 6);
    for (std::size_t i = 0; i < kSignalCount; ++i) {
        assert(result.debounce[i].t_ms == 500);
        assert(result.debounce[i].signal == static_cast<Signal>(i));
        assert(result.debounce[i].accepted);
        assert(result.debounce[i].user == a);
        assert(result.debounce[i].agree == 3);
    }
    assert(result.debounce[5].t_ms == 1100);
    assert(result.debounce[5].signal == Signal::Home);
    assert(result.debounce[5].accepted);
    assert(result.debounce[5].user == b);
    assert(result.debounce[5].agree == 3);

    // An invalid Home sample logs one invalid record at its timestamp; the other signals stay
    // accepted and log nothing.
    std::string invalid_log;
    for (std::int64_t t = 0; t <= 500; t += 250)
        invalid_log += FormatSample(MakeSample(t, false, a, a)) + "\n";
    Sample bad_home = MakeSample(750, false, a, a);
    bad_home.home_users.clear();
    invalid_log += FormatSample(bad_home) + "\n";
    const ReplayResult invalid_result = Replay(invalid_log);
    assert(invalid_result.samples == 4);
    assert(invalid_result.events.empty());
    assert(invalid_result.debounce.size() == 6);
    assert(invalid_result.debounce[5].t_ms == 750);
    assert(invalid_result.debounce[5].signal == Signal::Home);
    assert(!invalid_result.debounce[5].accepted);
    assert(invalid_result.debounce[5].user == -1);
    assert(invalid_result.debounce[5].agree == 0);

    // A log with nothing from the probe replays empty.
    const ReplayResult empty = Replay("hello\nworld\n");
    assert(empty.samples == 0);
    assert(empty.events.empty());
    assert(empty.debounce.empty());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) {
        std::ifstream file(argv[1], std::ios::binary);
        if (!file) {
            std::fprintf(stderr, "cannot open %s\n", argv[1]);
            return 2;
        }
        std::ostringstream buffer;
        buffer << file.rdbuf();
        const ReplayResult result = Replay(buffer.str());
        for (const Event& event : result.events)
            std::printf("%s\n", FormatEvent(event).c_str());
        for (const DebounceRecord& record : result.debounce)
            std::printf("%s\n", FormatDebounce(record).c_str());
        std::printf("samples=%zu events=%zu debounce=%zu\n", result.samples, result.events.size(),
                    result.debounce.size());
        return 0;
    }
    TestSwitch();
    TestLogLines();
    TestEvents();
    TestDebounceLine();
    TestHomeFiles();
    TestOctetOwner();
    TestReadings();
    TestDebouncer();
    TestReplay();
    std::printf("eden-primary-user-probe-check: ok\n");
    return 0;
}
