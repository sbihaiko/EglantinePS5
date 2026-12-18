// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_POORDS4_AUTO_RESTART (#194): after PoorDS4 stopped for an app close (state=stopped,
// lifecycle_reason=4, lifecycle_shutdown=1), the next app launch sends PoorDS4.elf to the loader
// again when the switch is on. A running supervisor, a stop-file stop, an unset switch and a
// missing payload send nothing.
#include "poords4_bridge.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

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

// The sender the app supplies: records the payload path it was asked to send.
std::string g_sent;
int g_sends = 0;
bool g_send_ok = true;

bool RecordingSend(const std::string& elf)
{
    ++g_sends;
    g_sent = elf;
    return g_send_ok;
}

// The reporter the app is: it records the one line a session logs.
int g_reports = 0;
std::string g_stage;
std::string g_line;

void CountingReport(const char* stage, const char* line)
{
    ++g_reports;
    g_stage = stage;
    g_line = line;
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

} // namespace

int main()
{
    // #194: PoorDS4 stopped for an app close. With EDEN_POORDS4_AUTO_RESTART on, the next app
    // launch sends PoorDS4.elf to the loader again and logs the one line that names the record.
    {
        Reset("1", kAppCloseStop);
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(restarted);
        assert(g_sends == 1);
        assert(g_sent == "/mnt/usb0/ps5_autoloader/PoorDS4.elf");
        assert(g_lookups == 1);
        assert(g_record_reads == 1);
        assert(g_reports == 1);
        assert(g_stage == "poords4");
        assert(g_line == kRestartLine);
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
        assert(g_line == "EDEN_POORDS4_RESTART action=restart state=stopped "
                         "lifecycle_reason=4 lifecycle_shutdown=1 "
                         "elf=/mnt/usb1/ps5_autoloader/PoorDS4.elf");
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
    }
    // A failed send returns false to the caller; it is attempted once.
    {
        Reset("1", kAppCloseStop);
        g_send_ok = false;
        const bool restarted =
            Start(CountingReport, RecordingSend, CountingLookup, FixedReader, FakeReadable);
        assert(!restarted);
        assert(g_sends == 1);
        assert(g_reports == 1);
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
    std::puts("EDEN_POORDS4_AUTO_RESTART: stopped-record restart, keeps and missing payload PASS");
    return 0;
}
