// SPDX-License-Identifier: GPL-3.0-or-later
// The primary Home/UI user signal probe (EDEN_PRIMARY_USER_PROBE, issue #205, spike 3 of spec
// #195). The switch, the candidate sample line, its parsers, the Home/UI files and the
// three-sample debounce rule are here, on the host too; primary_user_probe_runtime.cpp does the
// console calls and the 250 ms poll.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eden::PrimaryUserProbe {

// The switch, read once at start after env.txt applies. Unset, empty or "0" is off.
inline constexpr const char* kSwitch = "EDEN_PRIMARY_USER_PROBE";
// Poll period and the number of consecutive identical valid samples that accept a user.
inline constexpr std::int64_t kPollMs = 250;
inline constexpr unsigned kAgreeSamples = 3;
// The Home/UI files of firmware 11.20: the current group index at offset 0x44 of user_list.dat
// and the user ids of the group file user_list.dat.<group>.
inline constexpr const char* kHomeListPath = "/system_data/priv/home/user_list.dat";
inline constexpr const char* kHomeGroupPrefix = "/system_data/priv/home/user_list.dat.";
inline constexpr std::size_t kHomeGroupIndexOffset = 0x44;
inline constexpr std::size_t kHomeGroupBytes = 0x40;
inline constexpr std::size_t kHomeGroupUserCount = 16;
// The octet owner files: /data/octet/owner and owner.1 to owner.3.
inline constexpr const char* kOctetOwnerPath = "/data/octet/owner";
inline constexpr std::size_t kOctetSlots = 4;
// sceUserServiceGetEvent: type 0 is login, type 1 is logout; no event is 0x80960007.
inline constexpr std::uint32_t kSdkOk = 0;
inline constexpr std::uint32_t kSdkNoEvent = 0x80960007u;
inline constexpr std::uint32_t kSdkNotInitialized = 0x80960002u;
inline constexpr std::int32_t kEventLogin = 0;
inline constexpr std::int32_t kEventLogout = 1;

// Yes when the value turns the probe on, as EDEN_* switches do: set, non-empty and not "0".
inline bool Enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

using Lookup = const char* (*)(const char*);

inline const char* Getenv(const char* name) {
    return std::getenv(name);
}

// Read the switch once, so env.txt and a game's launch cannot turn it on halfway through.
inline bool Read(Lookup lookup = Getenv) {
    return Enabled(lookup(kSwitch));
}

// The candidate signals. Controller and octet bindings are diagnostic only (spec #195).
enum class Signal : std::size_t {
    Home = 0,
    Foreground,
    Launcher,
    Controller,
    Octet,
    Count,
};
inline constexpr std::size_t kSignalCount = static_cast<std::size_t>(Signal::Count);

inline constexpr std::size_t Index(Signal signal) {
    return static_cast<std::size_t>(signal);
}

inline const char* SignalName(Signal signal) {
    switch (signal) {
    case Signal::Home:
        return "home";
    case Signal::Foreground:
        return "foreground";
    case Signal::Launcher:
        return "launcher";
    case Signal::Controller:
        return "controller";
    case Signal::Octet:
        return "octet";
    default:
        return "unknown";
    }
}

inline bool ParseSignal(std::string_view name, Signal& signal) {
    for (std::size_t i = 0; i < kSignalCount; ++i) {
        const auto candidate = static_cast<Signal>(i);
        if (name == SignalName(candidate)) {
            signal = candidate;
            return true;
        }
    }
    return false;
}

// One timestamped reading of every candidate signal. Invalid ids are -1.
struct Sample {
    std::int64_t t_ms = 0;
    bool event_trigger = false;
    std::int32_t home_group = -1;
    std::uint32_t home_group_rc = 0;
    std::int32_t home_file_group = -1;
    std::vector<std::int32_t> home_users;
    std::vector<std::int32_t> home_registered;
    std::uint32_t home_registered_rc = 0;
    std::int32_t foreground = -1;
    std::uint32_t foreground_rc = 0;
    std::int32_t launcher = -1;
    std::uint32_t launcher_rc = 0;
    std::vector<std::int32_t> controllers;
    std::array<std::int32_t, kOctetSlots> octet{-1, -1, -1, -1};
    std::uint32_t event_rc = 0;
};

struct Event {
    std::int64_t t_ms = 0;
    std::int32_t type = -1;
    std::int32_t user = -1;
};

// One debounce result: an accepted user or an invalid/ambiguous reading that suspends changes.
struct DebounceRecord {
    std::int64_t t_ms = 0;
    Signal signal = Signal::Home;
    bool accepted = false;
    std::int32_t user = -1;
    unsigned agree = 0;
};

namespace detail {

inline std::string Hex(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%x", value);
    return buffer;
}

inline std::string FormatList(const std::int32_t* values, std::size_t count) {
    if (count == 0)
        return "-";
    std::string text;
    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0)
            text.push_back(',');
        text += std::to_string(values[i]);
    }
    return text;
}

inline std::string FormatList(const std::vector<std::int32_t>& values) {
    return FormatList(values.data(), values.size());
}

inline const char* EventTypeName(std::int32_t type) {
    if (type == kEventLogin)
        return "login";
    if (type == kEventLogout)
        return "logout";
    return "other";
}

inline bool ParseInt(std::string_view text, std::int64_t& value) {
    if (text.empty())
        return false;
    std::size_t cursor = 0;
    bool negative = false;
    if (text[cursor] == '-') {
        negative = true;
        ++cursor;
    }
    if (cursor >= text.size())
        return false;
    std::int64_t result = 0;
    for (; cursor < text.size(); ++cursor) {
        const char c = text[cursor];
        if (c < '0' || c > '9')
            return false;
        if (result > (9223372036854775807LL - (c - '0')) / 10)
            return false;
        result = result * 10 + (c - '0');
    }
    value = negative ? -result : result;
    return true;
}

inline bool ParseInt(std::string_view text, std::int32_t& value) {
    std::int64_t parsed = 0;
    if (!ParseInt(text, parsed) || parsed < -2147483648LL || parsed > 2147483647LL)
        return false;
    value = static_cast<std::int32_t>(parsed);
    return true;
}

inline bool ParseHex32(std::string_view text, std::uint32_t& value) {
    if (text.size() < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X'))
        return false;
    std::uint64_t result = 0;
    std::size_t digits = 0;
    for (std::size_t i = 2; i < text.size(); ++i) {
        const char c = text[i];
        std::uint64_t digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<std::uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<std::uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<std::uint64_t>(c - 'A' + 10);
        else
            return false;
        if (++digits > 8)
            return false;
        result = (result << 4) | digit;
    }
    value = static_cast<std::uint32_t>(result);
    return true;
}

inline bool ParseList(std::string_view text, std::vector<std::int32_t>& values) {
    values.clear();
    if (text == "-")
        return true;
    if (text.empty())
        return false;
    std::size_t cursor = 0;
    while (true) {
        const std::size_t comma = text.find(',', cursor);
        const std::size_t end = comma == std::string_view::npos ? text.size() : comma;
        std::int32_t value = 0;
        if (!ParseInt(text.substr(cursor, end - cursor), value))
            return false;
        values.push_back(value);
        if (comma == std::string_view::npos)
            break;
        cursor = comma + 1;
    }
    return true;
}

inline bool ParseOctets(std::string_view text, std::array<std::int32_t, kOctetSlots>& values) {
    values = {-1, -1, -1, -1};
    std::size_t cursor = 0;
    for (std::size_t slot = 0; slot < kOctetSlots; ++slot) {
        const std::size_t comma = text.find(',', cursor);
        const std::size_t end = comma == std::string_view::npos ? text.size() : comma;
        if (!ParseInt(text.substr(cursor, end - cursor), values[slot]))
            return false;
        if (slot + 1 == kOctetSlots)
            return comma == std::string_view::npos;
        if (comma == std::string_view::npos)
            return false;
        cursor = comma + 1;
    }
    return false;
}

// Find the marker in a log line (an Eden log prefix may come before it) and split the
// key=value pairs after it. Every named key must appear exactly once; no other key may appear.
inline bool ParseFields(std::string_view line, std::string_view marker,
                        std::initializer_list<std::string_view> keys,
                        std::vector<std::string_view>& values) {
    const std::size_t pos = line.find(marker);
    if (pos == std::string_view::npos)
        return false;
    if (pos > 0) {
        const char previous = line[pos - 1];
        if (previous != ' ' && previous != ':' && previous != '\t')
            return false;
    }
    const std::string_view rest = line.substr(pos + marker.size());
    if (rest.empty() || rest.front() != ' ')
        return false;
    values.assign(keys.size(), {});
    std::vector<bool> seen(keys.size(), false);
    std::size_t cursor = 0;
    while (cursor < rest.size()) {
        while (cursor < rest.size() && rest[cursor] == ' ')
            ++cursor;
        if (cursor >= rest.size())
            break;
        const std::size_t space = rest.find(' ', cursor);
        const std::size_t end = space == std::string_view::npos ? rest.size() : space;
        const std::string_view token = rest.substr(cursor, end - cursor);
        cursor = end;
        const std::size_t eq = token.find('=');
        if (eq == std::string_view::npos || eq == 0 || eq + 1 >= token.size())
            return false;
        const std::string_view key = token.substr(0, eq);
        const std::string_view value = token.substr(eq + 1);
        bool matched = false;
        std::size_t index = 0;
        for (const std::string_view expected : keys) {
            if (expected == key) {
                if (seen[index])
                    return false;
                seen[index] = true;
                values[index] = value;
                matched = true;
                break;
            }
            ++index;
        }
        if (!matched)
            return false;
    }
    for (const bool found : seen)
        if (!found)
            return false;
    return true;
}

inline std::string_view Trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    const auto blank = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (begin < end && blank(text[begin]))
        ++begin;
    while (end > begin && blank(text[end - 1]))
        --end;
    return text.substr(begin, end - begin);
}

}  // namespace detail

inline std::string FormatStart() {
    return std::string{"EDEN_PRIMARY_USER_PROBE state=on poll_ms="} + std::to_string(kPollMs) +
           " agree=" + std::to_string(kAgreeSamples);
}

inline std::string FormatSample(const Sample& sample) {
    std::string line = "EDEN_PRIMARY_USER_SAMPLE t_ms=" + std::to_string(sample.t_ms) +
                       " trigger=" + (sample.event_trigger ? "event" : "poll") +
                       " home_group=" + std::to_string(sample.home_group) +
                       " home_group_rc=" + detail::Hex(sample.home_group_rc) +
                       " home_file_group=" + std::to_string(sample.home_file_group) +
                       " home_users=" + detail::FormatList(sample.home_users) +
                       " home_registered=" + detail::FormatList(sample.home_registered) +
                       " home_registered_rc=" + detail::Hex(sample.home_registered_rc) +
                       " foreground=" + std::to_string(sample.foreground) +
                       " foreground_rc=" + detail::Hex(sample.foreground_rc) +
                       " launcher=" + std::to_string(sample.launcher) +
                       " launcher_rc=" + detail::Hex(sample.launcher_rc) +
                       " controllers=" + detail::FormatList(sample.controllers) + " octet=";
    for (std::size_t i = 0; i < sample.octet.size(); ++i) {
        if (i != 0)
            line.push_back(',');
        line += std::to_string(sample.octet[i]);
    }
    line += " event_rc=" + detail::Hex(sample.event_rc);
    return line;
}

inline std::string FormatEvent(const Event& event) {
    return "EDEN_PRIMARY_USER_EVENT t_ms=" + std::to_string(event.t_ms) +
           " type=" + std::to_string(event.type) + " event=" + detail::EventTypeName(event.type) +
           " user=" + std::to_string(event.user);
}

inline std::string FormatDebounce(const DebounceRecord& record) {
    return "EDEN_PRIMARY_USER_DEBOUNCE t_ms=" + std::to_string(record.t_ms) +
           " signal=" + SignalName(record.signal) +
           " state=" + (record.accepted ? "accepted" : "invalid") +
           " user=" + std::to_string(record.user) +
           " agree=" + std::to_string(record.agree);
}

inline bool ParseSample(std::string_view line, Sample& sample) {
    std::vector<std::string_view> values;
    if (!detail::ParseFields(line, "EDEN_PRIMARY_USER_SAMPLE",
                             {"t_ms", "trigger", "home_group", "home_group_rc", "home_file_group",
                              "home_users", "home_registered", "home_registered_rc", "foreground",
                              "foreground_rc", "launcher", "launcher_rc", "controllers", "octet",
                              "event_rc"},
                             values))
        return false;
    Sample parsed;
    if (!detail::ParseInt(values[0], parsed.t_ms))
        return false;
    if (values[1] == "poll")
        parsed.event_trigger = false;
    else if (values[1] == "event")
        parsed.event_trigger = true;
    else
        return false;
    if (!detail::ParseInt(values[2], parsed.home_group) ||
        !detail::ParseHex32(values[3], parsed.home_group_rc) ||
        !detail::ParseInt(values[4], parsed.home_file_group) ||
        !detail::ParseList(values[5], parsed.home_users) ||
        !detail::ParseList(values[6], parsed.home_registered) ||
        !detail::ParseHex32(values[7], parsed.home_registered_rc) ||
        !detail::ParseInt(values[8], parsed.foreground) ||
        !detail::ParseHex32(values[9], parsed.foreground_rc) ||
        !detail::ParseInt(values[10], parsed.launcher) ||
        !detail::ParseHex32(values[11], parsed.launcher_rc) ||
        !detail::ParseList(values[12], parsed.controllers) ||
        !detail::ParseOctets(values[13], parsed.octet) ||
        !detail::ParseHex32(values[14], parsed.event_rc))
        return false;
    sample = std::move(parsed);
    return true;
}

inline bool ParseEvent(std::string_view line, Event& event) {
    std::vector<std::string_view> values;
    if (!detail::ParseFields(line, "EDEN_PRIMARY_USER_EVENT", {"t_ms", "type", "event", "user"},
                             values))
        return false;
    Event parsed;
    if (!detail::ParseInt(values[0], parsed.t_ms) || !detail::ParseInt(values[1], parsed.type) ||
        !detail::ParseInt(values[3], parsed.user))
        return false;
    if (values[2] != detail::EventTypeName(parsed.type))
        return false;
    event = parsed;
    return true;
}

inline bool ParseDebounce(std::string_view line, DebounceRecord& record) {
    std::vector<std::string_view> values;
    if (!detail::ParseFields(line, "EDEN_PRIMARY_USER_DEBOUNCE",
                             {"t_ms", "signal", "state", "user", "agree"}, values))
        return false;
    DebounceRecord parsed;
    if (!detail::ParseInt(values[0], parsed.t_ms) || !ParseSignal(values[1], parsed.signal))
        return false;
    if (values[2] == "accepted")
        parsed.accepted = true;
    else if (values[2] == "invalid")
        parsed.accepted = false;
    else
        return false;
    std::int32_t agree = 0;
    if (!detail::ParseInt(values[3], parsed.user) || !detail::ParseInt(values[4], agree) ||
        agree < 0)
        return false;
    parsed.agree = static_cast<unsigned>(agree);
    record = parsed;
    return true;
}

// The current Home/UI user group index: the int32 at offset 0x44 of user_list.dat.
inline bool ParseCurrentGroupIndex(std::string_view bytes, std::int32_t& index) {
    if (bytes.size() < kHomeGroupIndexOffset + 4)
        return false;
    const auto byte = [&](std::size_t offset) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset]));
    };
    const std::size_t at = kHomeGroupIndexOffset;
    const std::uint32_t raw = byte(at) | (byte(at + 1) << 8) | (byte(at + 2) << 16) |
                              (byte(at + 3) << 24);
    const std::int32_t value = static_cast<std::int32_t>(raw);
    if (value < 0)
        return false;
    index = value;
    return true;
}

// The user ids of a group file user_list.dat.<group>: up to 16 little-endian int32 ids, with
// -1 ending the list.
inline std::vector<std::int32_t> ParseGroupUsers(std::string_view bytes) {
    std::vector<std::int32_t> users;
    const std::uint32_t slots = static_cast<std::uint32_t>(kHomeGroupUserCount);
    for (std::uint32_t slot = 0; slot < slots; ++slot) {
        const std::size_t at = static_cast<std::size_t>(slot) * 4;
        if (at + 4 > bytes.size())
            break;
        const auto byte = [&](std::size_t offset) {
            return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset]));
        };
        const std::uint32_t raw = byte(at) | (byte(at + 1) << 8) | (byte(at + 2) << 16) |
                                  (byte(at + 3) << 24);
        const std::int32_t value = static_cast<std::int32_t>(raw);
        if (value < 0)
            break;
        users.push_back(value);
    }
    return users;
}

// The user id in an octet owner file: hex text like "10000000\n". 0 and 0xffffffff mean none.
inline std::int32_t ParseOctetOwner(std::string_view text) {
    std::string_view trimmed = detail::Trim(text);
    if (trimmed.empty())
        return -1;
    if (trimmed.size() >= 2 && trimmed[0] == '0' && (trimmed[1] == 'x' || trimmed[1] == 'X'))
        trimmed.remove_prefix(2);
    if (trimmed.empty())
        return -1;
    std::uint64_t result = 0;
    for (const char c : trimmed) {
        std::uint64_t digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<std::uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<std::uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<std::uint64_t>(c - 'A' + 10);
        else
            return -1;
        result = (result << 4) | digit;
        if (result > 0xffffffffULL)
            return -1;
    }
    if (result == 0 || result == 0xffffffffULL || result > 0x7fffffffULL)
        return -1;
    return static_cast<std::int32_t>(result);
}

// The candidate values of one sample. A signal is valid only when it names exactly one user.
struct Readings {
    std::array<bool, kSignalCount> valid{};
    std::array<std::int32_t, kSignalCount> value{};
};

inline Readings Read(const Sample& sample) {
    Readings readings;
    readings.value.fill(-1);
    const auto single = [](const auto& ids, std::int32_t& user) {
        user = -1;
        bool found = false;
        for (const std::int32_t id : ids) {
            if (id < 0)
                continue;
            if (!found) {
                user = id;
                found = true;
            } else if (id != user) {
                return false;
            }
        }
        return found;
    };
    std::int32_t user = -1;
    if (single(sample.home_users, user)) {
        readings.valid[Index(Signal::Home)] = true;
        readings.value[Index(Signal::Home)] = user;
    }
    if (sample.foreground_rc == kSdkOk && sample.foreground >= 0) {
        readings.valid[Index(Signal::Foreground)] = true;
        readings.value[Index(Signal::Foreground)] = sample.foreground;
    }
    if (sample.launcher_rc == kSdkOk && sample.launcher >= 0) {
        readings.valid[Index(Signal::Launcher)] = true;
        readings.value[Index(Signal::Launcher)] = sample.launcher;
    }
    if (single(sample.controllers, user)) {
        readings.valid[Index(Signal::Controller)] = true;
        readings.value[Index(Signal::Controller)] = user;
    }
    if (single(sample.octet, user)) {
        readings.valid[Index(Signal::Octet)] = true;
        readings.value[Index(Signal::Octet)] = user;
    }
    return readings;
}

// Three consecutive identical valid samples accept a user. An invalid or ambiguous sample resets
// the streak and suspends accepting until three valid samples agree again; it is reported once
// per invalid run.
class Debouncer {
public:
    struct Change {
        bool accepted = false;
        bool invalid = false;
        std::int32_t user = -1;
        unsigned agree = 0;
    };

    Change Feed(bool valid, std::int32_t user) {
        Change change;
        if (!valid || user < 0) {
            has_last_ = false;
            last_ = -1;
            streak_ = 0;
            if (!invalid_state_) {
                invalid_state_ = true;
                suspended_ = true;
                change.invalid = true;
                change.user = -1;
                change.agree = 0;
            }
            return change;
        }
        invalid_state_ = false;
        if (has_last_ && last_ == user) {
            ++streak_;
        } else {
            has_last_ = true;
            last_ = user;
            streak_ = 1;
        }
        if (streak_ >= kAgreeSamples && (suspended_ || !has_accepted_ || accepted_ != user)) {
            suspended_ = false;
            has_accepted_ = true;
            accepted_ = user;
            change.accepted = true;
            change.user = user;
            change.agree = kAgreeSamples;
        }
        return change;
    }

    bool HasAccepted() const {
        return has_accepted_;
    }

    std::int32_t Accepted() const {
        return has_accepted_ ? accepted_ : -1;
    }

    unsigned Streak() const {
        return streak_;
    }

private:
    bool has_last_ = false;
    std::int32_t last_ = -1;
    unsigned streak_ = 0;
    bool invalid_state_ = false;
    bool suspended_ = false;
    bool has_accepted_ = false;
    std::int32_t accepted_ = -1;
};

// The replay of a log: the samples seen, every exposed user event, and the debounce result that
// the debounce rule gives those samples, per candidate signal.
struct ReplayResult {
    std::vector<Event> events;
    std::vector<DebounceRecord> debounce;
    std::size_t samples = 0;
};

inline ReplayResult Replay(std::string_view log) {
    ReplayResult result;
    std::array<Debouncer, kSignalCount> debouncers{};
    std::size_t cursor = 0;
    while (cursor < log.size()) {
        const std::size_t newline = log.find('\n', cursor);
        const std::size_t end = newline == std::string_view::npos ? log.size() : newline;
        std::string_view line = log.substr(cursor, end - cursor);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        cursor = newline == std::string_view::npos ? log.size() : newline + 1;
        Sample sample;
        if (ParseSample(line, sample)) {
            ++result.samples;
            const Readings readings = Read(sample);
            for (std::size_t i = 0; i < kSignalCount; ++i) {
                const Debouncer::Change change =
                    debouncers[i].Feed(readings.valid[i], readings.value[i]);
                if (change.accepted || change.invalid) {
                    DebounceRecord record;
                    record.t_ms = sample.t_ms;
                    record.signal = static_cast<Signal>(i);
                    record.accepted = change.accepted;
                    record.user = change.user;
                    record.agree = change.agree;
                    result.debounce.push_back(record);
                }
            }
            continue;
        }
        Event event;
        if (ParseEvent(line, event))
            result.events.push_back(event);
    }
    return result;
}

}  // namespace Eden::PrimaryUserProbe
