// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_POORDS4_AUTO_RESTART: restart PoorDS4 on the next app launch after the supervisor stopped
// for an app close (#194). The supervisor writes /data/poords4/game-pad-bridge-supervisor.txt and
// leaves for good when the system reports ShellUI shutdown in progress: state=stopped,
// lifecycle_reason=4 (LIFECYCLE_REASON_STATE_STATUS) and lifecycle_shutdown=1 (also written as
// lifecycle_status_shutdown=1 in PoorDS4 0.2.0; when both keys appear they must agree). The app
// reads the record once at start, and with the switch on sends PoorDS4.elf to the payload loader
// on loopback port 9021 (poords4_restart.cpp). A refused connection is retried a bounded number
// of times with a short delay; any other failure sends once. The session logs
// EDEN_POORDS4_RESTART action=... for the decision and result=ok|error for the send. Unset,
// nothing changes.
#pragma once
#include "env_file.h"
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace Eden::PoorDS4
{

// The switch's name in the process environment.
inline constexpr const char* kSwitch = "EDEN_POORDS4_AUTO_RESTART";
// PoorDS4's supervisor record, with the stopped record's lifecycle fields.
inline constexpr const char* kSupervisorFile = "/data/poords4/game-pad-bridge-supervisor.txt";
// The payload file and the loader port the app's elevation helper already uses.
inline constexpr const char* kElfCandidates[] = {
    "/mnt/usb0/ps5_autoloader/PoorDS4.elf",
    "/mnt/usb1/ps5_autoloader/PoorDS4.elf",
    "/mnt/usb2/ps5_autoloader/PoorDS4.elf",
};
inline constexpr int kLoaderPort = 9021;
// PoorDS4's LIFECYCLE_REASON_STATE_STATUS and its stopped-record shutdown flag.
inline constexpr int kLifecycleReasonStateStatus = 4;
inline constexpr int kLifecycleShutdown = 1;

enum class Action
{
    Keep,    // leave the supervisor as it is
    Restart, // send PoorDS4.elf to the loader again
};

// The supervisor fields this feature reads. found is false when no record was read.
struct Record
{
    bool found = false;
    std::string state;
    int lifecycle_reason = -1;
    int lifecycle_shutdown = -1;
};

// One reading of the switch and the record.
struct Decision
{
    bool enabled = false;
    bool record_found = false;
    Action action = Action::Keep;
    std::string state;
    int lifecycle_reason = -1;
    int lifecycle_shutdown = -1;
    std::string elf;
};

using Lookup = const char* (*)(const char*);
using ReadFile = bool (*)(const std::string&, std::string*);
using Readable = bool (*)(const std::string&);

// std::getenv with Read's lookup type (std::getenv returns char*).
inline const char* Getenv(const char* name)
{
    return std::getenv(name);
}

// True when path is a regular file that opens, the test the app makes before it uses a file.
inline bool ElfReadable(const std::string& path)
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
        return false;
    std::ifstream file(path, std::ios::binary);
    return !file.fail();
}

// Reads the supervisor record, at most 64 KiB, so a damaged file cannot grow the app's memory.
inline bool ReadRecordFile(const std::string& path, std::string* text)
{
    text->clear();
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
        return false;
    std::ifstream file(path, std::ios::binary);
    if (file.fail())
        return false;
    constexpr std::size_t kLimit = 64 * 1024;
    std::string content(kLimit, '\0');
    file.read(content.data(), static_cast<std::streamsize>(content.size()));
    const std::streamsize count = file.gcount();
    if (file.bad() || count < 0)
        return false;
    content.resize(static_cast<std::size_t>(count));
    *text = std::move(content);
    return true;
}

// One decimal integer field, with no sign or digits beyond the value rejected.
inline bool ParseInt(std::string_view value, int* out)
{
    if (value.empty())
        return false;
    int parsed = 0;
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (error != std::errc{} || end != value.data() + value.size())
        return false;
    *out = parsed;
    return true;
}

// The supervisor fields from its key=value lines. PoorDS4 0.2.0 writes lifecycle_status_shutdown=
// and the shorter lifecycle_shutdown= names the same flag. When both appear and agree, that value
// is the flag; when both appear and disagree, lifecycle_shutdown is -1 and the record is not an
// app-close stop.
inline Record ParseRecord(std::string_view text)
{
    Record record;
    int reason = -1;
    int named_shutdown = -1;
    int status_shutdown = -1;
    bool has_named_shutdown = false;
    bool has_status_shutdown = false;
    std::size_t begin = 0;
    while (begin <= text.size())
    {
        std::size_t end = text.find('\n', begin);
        if (end == std::string_view::npos)
            end = text.size();
        std::string_view line = text.substr(begin, end - begin);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const std::size_t split = line.find('=');
        if (split != std::string_view::npos)
        {
            const std::string_view key = line.substr(0, split);
            const std::string_view value = line.substr(split + 1);
            if (key == "state")
            {
                record.state = std::string{value};
                record.found = true;
            }
            else if (key == "lifecycle_reason")
            {
                int parsed = 0;
                if (ParseInt(value, &parsed))
                    reason = parsed;
            }
            else if (key == "lifecycle_shutdown")
            {
                int parsed = 0;
                if (ParseInt(value, &parsed))
                {
                    named_shutdown = parsed;
                    has_named_shutdown = true;
                }
            }
            else if (key == "lifecycle_status_shutdown")
            {
                int parsed = 0;
                if (ParseInt(value, &parsed))
                {
                    status_shutdown = parsed;
                    has_status_shutdown = true;
                }
            }
        }
        if (end == text.size())
            break;
        begin = end + 1;
    }
    record.lifecycle_reason = reason;
    if (has_named_shutdown && has_status_shutdown)
        record.lifecycle_shutdown =
            named_shutdown == status_shutdown ? named_shutdown : -1;
    else if (has_named_shutdown)
        record.lifecycle_shutdown = named_shutdown;
    else if (has_status_shutdown)
        record.lifecycle_shutdown = status_shutdown;
    return record;
}

// True for the record PoorDS4 writes when the app closes: the supervisor stopped for good, so no
// live process holds the bridge.
inline bool IsAppCloseStop(const Record& record)
{
    return record.found && record.state == "stopped" &&
           record.lifecycle_reason == kLifecycleReasonStateStatus &&
           record.lifecycle_shutdown == kLifecycleShutdown;
}

// The first PoorDS4.elf the autoloader's folders hold, empty when none is readable.
inline std::string FindElf(Readable readable = ElfReadable)
{
    for (const char* path : kElfCandidates)
    {
        if (readable(path))
            return path;
    }
    return {};
}

// The decision for one environment value and one record.
inline Decision Decide(const char* value, const Record& record, const std::string& elf)
{
    Decision decision;
    decision.enabled = Eden::EnvFile::Truthy(value);
    decision.record_found = record.found;
    decision.state = record.state;
    decision.lifecycle_reason = record.lifecycle_reason;
    decision.lifecycle_shutdown = record.lifecycle_shutdown;
    decision.elf = elf;
    if (decision.enabled && IsAppCloseStop(record) && !elf.empty())
        decision.action = Action::Restart;
    return decision;
}

// Reads the switch once and, only when it is on, the supervisor record and the payload path.
inline Decision Read(Lookup lookup = Getenv, ReadFile read_file = ReadRecordFile,
                     Readable readable = ElfReadable)
{
    const char* value = lookup(kSwitch);
    if (!Eden::EnvFile::Truthy(value))
        return {};
    std::string text;
    Record record;
    if (read_file(kSupervisorFile, &text))
        record = ParseRecord(text);
    return Decide(value, record, FindElf(readable));
}

// The one line a session logs for the switch, with fixed fields in a fixed order. With the switch
// off the line is empty, so a default session logs nothing new.
inline std::string Line(const Decision& decision)
{
    if (!decision.enabled)
        return {};
    const std::string state = decision.record_found ? decision.state : std::string{"missing"};
    const std::string elf = decision.elf.empty() ? std::string{"none"} : decision.elf;
    return std::string{"EDEN_POORDS4_RESTART action="} +
           (decision.action == Action::Restart ? "restart" : "keep") + " state=" + state +
           " lifecycle_reason=" + std::to_string(decision.lifecycle_reason) +
           " lifecycle_shutdown=" + std::to_string(decision.lifecycle_shutdown) + " elf=" + elf;
}

// Reports the session's one line through report (Eden::Report in the app), and returns how many
// lines it reported: one with the switch on, none with it off.
template <typename ReportFn>
inline int ReportLine(const Decision& decision, ReportFn&& report)
{
    const std::string line = Line(decision);
    if (line.empty())
        return 0;
    report("poords4", line.c_str());
    return 1;
}

// The outcome of one send and the detail its result line names: the byte count on success, the
// error name on failure (for example "connect").
struct Outcome
{
    bool ok = false;
    std::string detail;
};

// The result line of one send, with fixed fields in a fixed order: bytes on success, error name
// on failure. The session logs it right after the decision line.
inline std::string ResultLine(bool ok, const std::string& elf, const std::string& detail)
{
    if (ok)
        return "EDEN_POORDS4_RESTART result=ok elf=" + elf + " bytes=" + detail;
    return "EDEN_POORDS4_RESTART result=error elf=" + elf + " error=" + detail;
}

// A refused connection means the payload loader may still be starting: the console side retries
// the send a bounded number of times, this far apart, and only while the failure is connect.
inline constexpr int kConnectAttempts = 5;
inline constexpr int kConnectRetryDelayMs = 500;

// Sends the payload, trying again after sleep(delay_ms) while the failure is "connect", up to
// attempts sends in all. Any other failure is final.
template <typename SendFn, typename SleepFn>
inline Outcome SendWithRetry(SendFn&& send, const std::string& elf, SleepFn&& sleep,
                             int attempts = kConnectAttempts,
                             int delay_ms = kConnectRetryDelayMs)
{
    Outcome outcome = send(elf);
    for (int attempt = 1; attempt < attempts && !outcome.ok && outcome.detail == "connect";
         ++attempt)
    {
        sleep(delay_ms);
        outcome = send(elf);
    }
    return outcome;
}

// The session's start: one reading of the switch, its decision line, and, when the record names
// the app-close stop, one send of the payload path through send followed by its result line.
// main.cpp calls this once at start, after env.txt applies and after elevation gave storage
// access. Returns the send's result (false when nothing was sent).
template <typename ReportFn, typename SendFn>
inline bool Start(ReportFn&& report, SendFn&& send, Lookup lookup = Getenv,
                  ReadFile read_file = ReadRecordFile, Readable readable = ElfReadable)
{
    const Decision decision = Read(lookup, read_file, readable);
    ReportLine(decision, report);
    if (decision.action != Action::Restart)
        return false;
    const Outcome outcome = send(decision.elf);
    report("poords4", ResultLine(outcome.ok, decision.elf, outcome.detail).c_str());
    return outcome.ok;
}

} // namespace Eden::PoorDS4
