// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_POORDS4_AUTO_RESTART (#194): after PoorDS4 stopped for an app close (state=stopped,
// lifecycle_reason=4, lifecycle_shutdown=1), the next app launch sends PoorDS4.elf to the loader
// again when the switch is on. A running supervisor, a stop-file stop, an unset switch and a
// missing payload send nothing. The session logs the decision line and, after a send, the result
// line with result=ok or result=error. A refused connection is retried a bounded number of times.
#include "poords4_bridge.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

using namespace Eden::PoorDS4;

// The environment the checks drive by hand: CountingLookup counts the reads of the switch.
const char* g_value = nullptr;
int g_lookups = 0;

const char* CountingLookup(const char* name)
{
    assert(std::string(name) == kSwitch);
    ++g_lookups;
    return g_value;
}

// The supervisor record the checks supply, and how many times it was read.
std::string g_record;
bool g_record_present = true;
int g_record_reads = 0;

bool FixedReader(const std::string& path, std::string* out)
{
    assert(path == kSupervisorFile);
    ++g_record_reads;
    if (!g_record_present)
        return false;
    *out = g_record;
    return true;
}

// The payload path that exists; Empty means no candidate exists.
std::string g_elf = "/mnt/usb0/ps5_autoloader/PoorDS4.elf";
int g_elf_checks = 0;

bool FakeReadable(const std::string& path)
{
    ++g_elf_checks;
    return path == g_elf;
}

// The sender the app supplies: records the payload path it was asked to send and answers with
// the byte count or the error name its result line carries.
std::string g_sent;
int g_sends = 0;
bool g_send_ok = true;

Outcome RecordingSend(const std::string& elf)
{
    ++g_sends;
    g_sent = elf;
    if (g_send_ok)
        return {true, "4096"};
    return {false, "connect"};
}

// The reporter the app is: it records every line a session logs.
int g_reports = 0;
std::string g_stage;
std::string g_line;
std::vector<std::string> g_lines;

void CountingReport(const char* stage, const char* line)
{
    ++g_reports;
    g_stage = stage;
    g_line = line;
    g_lines.push_back(line);
}

void Reset(const char* value, const std::string& record, bool record_present = true)
{
    g_value = value;
    g_lookups = 0;
    g_record = record;
    g_record_present = record_present;
    g_record_reads = 0;
    g_elf = "/mnt/usb0/ps5_autoloader/PoorDS4.elf";
    g_elf_checks = 0;
    g_sent.clear();
    g_sends = 0;
    g_send_ok = true;
    g_reports = 0;
    g_stage.clear();
    g_line.clear();
    g_lines.clear();
}

// The stopped record the issue reports: the app closed, the system reported ShellUI shutdown in
// progress, and the supervisor left for good.
const std::string kAppCloseStop =
    "state=stopped\ngame_pid=-1\npid=238\nsessions=3\nsource_is_ds4=0x00000000\n"
    "lifecycle_reason=4\nlifecycle_suspend=0\nlifecycle_skip_remote_cleanup=0\n"
    "lifecycle_status_shutdown=1\n";

// The same stopped record with the field name the issue quotes.
const std::string kAppCloseStopShort =
    "state=stopped\ngame_pid=-1\npid=238\nsessions=3\nsource_is_ds4=0x00000000\n"
    "lifecycle_reason=4\nlifecycle_shutdown=1\n";

// Both shutdown field names present and agreeing.
const std::string kAppCloseStopBoth =
    "state=stopped\ngame_pid=-1\npid=238\nsessions=3\nsource_is_ds4=0x00000000\n"
    "lifecycle_reason=4\nlifecycle_shutdown=1\nlifecycle_status_shutdown=1\n";

const std::string kActive =
    "state=active\ngame_pid=409\npid=410\nsessions=1\nsource_is_ds4=0x00000001\n"
    "lifecycle_reason=0\nlifecycle_suspend=0\nlifecycle_skip_remote_cleanup=0\n"
    "lifecycle_status_shutdown=0\n";

const std::string kStopFileStop =
    "state=stopped\ngame_pid=-1\npid=410\nsessions=1\nsource_is_ds4=0x00000000\n"
    "lifecycle_reason=2\nlifecycle_suspend=0\nlifecycle_skip_remote_cleanup=0\n"
    "lifecycle_status_shutdown=0\n";

const std::string kRestartLine =
    "EDEN_POORDS4_RESTART action=restart state=stopped lifecycle_reason=4 "
    "lifecycle_shutdown=1 elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf";

const std::string kRestartOkLine =
    "EDEN_POORDS4_RESTART result=ok elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf bytes=4096";

const std::string kRestartErrorLine =
    "EDEN_POORDS4_RESTART result=error elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf error=connect";

} // namespace

int main()
{
    // #194: PoorDS4 stopped for an app close. With EDEN_POORDS4_AUTO_RESTART on, the next app
    // launch sends PoorDS4.elf to the loader again and logs the decision line and the result line.
    {
        Reset("1", kAppCloseStop);
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(restarted);
        assert(g_sends == 1);
        assert(g_sent == "/mnt/usb0/ps5_autoloader/PoorDS4.elf");
        assert(g_lookups == 1);
        assert(g_record_reads == 1);
        assert(g_reports == 2);
        assert(g_stage == "poords4");
        assert(g_lines[0] == kRestartLine);
        assert(g_line == kRestartOkLine);
    }
    // The issue's field name lifecycle_shutdown=1 selects the same stopped record.
    {
        Reset("1", kAppCloseStopShort);
        const Decision decision = Read(CountingLookup, FixedReader, FakeReadable);
        assert(decision.enabled);
        assert(decision.action == Action::Restart);
        assert(decision.state == "stopped");
        assert(decision.lifecycle_reason == 4);
        assert(decision.lifecycle_shutdown == 1);
        assert(Line(decision) == kRestartLine);
    }
    // Both shutdown keys present and agreeing select the same app-close stop.
    {
        Reset("1", kAppCloseStopBoth);
        const Decision decision = Read(CountingLookup, FixedReader, FakeReadable);
        assert(decision.action == Action::Restart);
        assert(decision.lifecycle_shutdown == 1);
    }
    // The switch is off by default: unset or "0" reads the record no further and sends nothing,
    // and the session logs no new line.
    {
        for (const char* value : std::initializer_list<const char*>{nullptr, "", "0"})
        {
            Reset(value, kAppCloseStop);
            const bool restarted =
                Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
            assert(!restarted);
            assert(g_lookups == 1);
            assert(g_record_reads == 0);
            assert(g_elf_checks == 0);
            assert(g_sends == 0);
            assert(g_reports == 0);
        }
    }
    // Active supervisor: keep it, send nothing, and the one line names its state and lifecycle.
    {
        Reset("1", kActive);
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(!restarted);
        assert(g_sends == 0);
        assert(g_lookups == 1);
        assert(g_reports == 1);
        assert(g_line == "EDEN_POORDS4_RESTART action=keep state=active lifecycle_reason=0 "
                         "lifecycle_shutdown=0 elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf");
    }
    // A stop from PoorDS4-stop.elf (reason 2): the owner asked for it, so the app keeps it.
    {
        Reset("1", kStopFileStop);
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(!restarted);
        assert(g_sends == 0);
        assert(g_reports == 1);
        assert(g_line == "EDEN_POORDS4_RESTART action=keep state=stopped lifecycle_reason=2 "
                         "lifecycle_shutdown=0 elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf");
    }
    // Reason 4 without the shutdown flag is not the app-close stop.
    {
        Reset("1", "state=stopped\nlifecycle_reason=4\nlifecycle_status_shutdown=0\n");
        const Decision decision = Read(CountingLookup, FixedReader, FakeReadable);
        assert(decision.action == Action::Keep);
    }
    // Both shutdown keys present and disagreeing: not the app-close stop, in either order, and
    // the known flag reads -1 so the conflict shows in the line.
    {
        Reset("1", "state=stopped\nlifecycle_reason=4\nlifecycle_shutdown=1\n"
                   "lifecycle_status_shutdown=0\n");
        const Decision decision = Read(CountingLookup, FixedReader, FakeReadable);
        assert(decision.action == Action::Keep);
        assert(decision.lifecycle_shutdown == -1);
    }
    {
        Reset("1", "state=stopped\nlifecycle_reason=4\nlifecycle_shutdown=0\n"
                   "lifecycle_status_shutdown=1\n");
        const Decision decision = Read(CountingLookup, FixedReader, FakeReadable);
        assert(decision.action == Action::Keep);
        assert(decision.lifecycle_shutdown == -1);
    }
    // No payload at any candidate: keep, nothing is sent, and the line names elf=none.
    {
        Reset("1", kAppCloseStop);
        g_elf.clear();
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(!restarted);
        assert(g_sends == 0);
        assert(g_elf_checks == 3);
        assert(g_reports == 1);
        assert(g_line == "EDEN_POORDS4_RESTART action=keep state=stopped lifecycle_reason=4 "
                         "lifecycle_shutdown=1 elf=none");
    }
    // The payload on usb1 is used when usb0 has none.
    {
        Reset("1", kAppCloseStop);
        g_elf = "/mnt/usb1/ps5_autoloader/PoorDS4.elf";
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(restarted);
        assert(g_sent == "/mnt/usb1/ps5_autoloader/PoorDS4.elf");
        assert(g_reports == 2);
        assert(g_lines[0] == "EDEN_POORDS4_RESTART action=restart state=stopped "
                             "lifecycle_reason=4 lifecycle_shutdown=1 "
                             "elf=/mnt/usb1/ps5_autoloader/PoorDS4.elf");
        assert(g_line == "EDEN_POORDS4_RESTART result=ok "
                         "elf=/mnt/usb1/ps5_autoloader/PoorDS4.elf bytes=4096");
    }
    // No supervisor record: keep, send nothing, and the line names state=missing.
    {
        Reset("1", "");
        g_record_present = false;
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(!restarted);
        assert(g_sends == 0);
        assert(g_record_reads == 1);
        assert(g_reports == 1);
        assert(g_line == "EDEN_POORDS4_RESTART action=keep state=missing lifecycle_reason=-1 "
                         "lifecycle_shutdown=-1 elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf");
    }
    // CRLF line endings and fields after the life cycle block parse the same.
    {
        Reset("1", "state=stopped\r\nlifecycle_reason=4\r\nlifecycle_shutdown=1\r\nother=1\r\n");
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(restarted);
        assert(g_sends == 1);
        assert(g_reports == 2);
        assert(g_line == kRestartOkLine);
    }
    // A failed send returns false to the caller and logs the result=error line with its error.
    {
        Reset("1", kAppCloseStop);
        g_send_ok = false;
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(!restarted);
        assert(g_sends == 1);
        assert(g_reports == 2);
        assert(g_lines[0] == kRestartLine);
        assert(g_line == kRestartErrorLine);
    }
    // ResultLine names both outcomes with fixed field order.
    {
        assert(ResultLine(true, "/mnt/usb0/ps5_autoloader/PoorDS4.elf", "1234") ==
               "EDEN_POORDS4_RESTART result=ok elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf bytes=1234");
        assert(ResultLine(false, "/mnt/usb0/ps5_autoloader/PoorDS4.elf", "connect") ==
               "EDEN_POORDS4_RESTART result=error elf=/mnt/usb0/ps5_autoloader/PoorDS4.elf "
               "error=connect");
    }
    // A refused connection is retried a bounded number of times, with a delay between sends.
    {
        int sends = 0;
        std::vector<int> delays;
        const Outcome outcome = SendWithRetry(
            [&sends](const std::string&)
            {
                ++sends;
                return Outcome{false, "connect"};
            },
            "/mnt/usb0/ps5_autoloader/PoorDS4.elf",
            [&delays](int ms) { delays.push_back(ms); }, 3, 200);
        assert(!outcome.ok);
        assert(outcome.detail == "connect");
        assert(sends == 3);
        assert(delays.size() == 2);
        assert(delays[0] == 200 && delays[1] == 200);
    }
    // The retry stops at the first success.
    {
        int sends = 0;
        int delays = 0;
        const Outcome outcome = SendWithRetry(
            [&sends](const std::string&)
            {
                ++sends;
                return sends < 3 ? Outcome{false, "connect"} : Outcome{true, "512"};
            },
            "/mnt/usb0/ps5_autoloader/PoorDS4.elf",
            [&delays](int) { ++delays; });
        assert(outcome.ok);
        assert(outcome.detail == "512");
        assert(sends == 3);
        assert(delays == 2);
    }
    // A failure other than connect is final and does not wait.
    {
        int sends = 0;
        int delays = 0;
        const Outcome outcome = SendWithRetry(
            [&sends](const std::string&)
            {
                ++sends;
                return Outcome{false, "empty"};
            },
            "/mnt/usb0/ps5_autoloader/PoorDS4.elf",
            [&delays](int) { ++delays; });
        assert(!outcome.ok);
        assert(outcome.detail == "empty");
        assert(sends == 1);
        assert(delays == 0);
    }
    // ParseRecord keeps the default -1 for a field that is not in the record or not a number.
    {
        const Record record = ParseRecord("state=stopped\nlifecycle_reason=four\n");
        assert(record.found);
        assert(record.state == "stopped");
        assert(record.lifecycle_reason == -1);
        assert(record.lifecycle_shutdown == -1);
        assert(!IsAppCloseStop(record));
    }
    // Decide, with the switch off, never asks for a restart even on the app-close record.
    {
        const Record record = ParseRecord(kAppCloseStop);
        const Decision decision = Decide(nullptr, record, "/mnt/usb0/ps5_autoloader/PoorDS4.elf");
        assert(!decision.enabled);
        assert(decision.action == Action::Keep);
        assert(Line(decision).empty());
    }
    std::puts("EDEN_POORDS4_AUTO_RESTART: stopped-record restart, result lines, retry, keeps and "
              "missing payload PASS");
    return 0;
}
