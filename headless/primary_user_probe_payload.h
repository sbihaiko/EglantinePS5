// SPDX-License-Identifier: GPL-3.0-or-later
// Log lines of the resident primary-user probe payload (spec #195, issue #228). The #205 sample,
// event and debounce lines come from primary_user_probe.h; this header adds only the lines that
// the payload writes beside them.
#pragma once

#include "primary_user_probe.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::PrimaryUserProbe {

inline constexpr const char* kPayloadLogPath = "/data/eglantineps5/primary-user-probe.log";
inline constexpr const char* kShellSwitch = "EDEN_PRIMARY_USER_SHELL";

inline bool ReadSwitch(const char* name, Lookup lookup = Getenv) {
    return Enabled(lookup(name));
}

// A kernel process record is walkable when its declared size covers the fields the walk reads
// and ends inside the sysctl buffer. A declared size of zero or less would stop the walk.
inline bool IsWalkableRecord(std::int64_t declared, std::size_t offset, std::size_t total,
                             std::size_t min_size) {
    if (declared < 0 || offset > total)
        return false;
    const auto size = static_cast<std::size_t>(declared);
    return size >= min_size && size <= total - offset;
}

// The raw login user ids from sceUserServiceGetLoginUserIdList, read with no pad filter.
struct PayloadSample {
    std::int64_t t_ms = 0;
    std::uint32_t login_rc = 0;
    std::vector<std::int32_t> login;
};

inline std::string FormatPayloadSample(const PayloadSample& sample) {
    return "EDEN_PRIMARY_USER_PAYLOAD t_ms=" + std::to_string(sample.t_ms) +
           " login_rc=" + detail::Hex(sample.login_rc) +
           " login=" + detail::FormatList(sample.login);
}

inline bool ParsePayloadSample(std::string_view line, PayloadSample& sample) {
    std::vector<std::string_view> values;
    if (!detail::ParseFields(line, "EDEN_PRIMARY_USER_PAYLOAD", {"t_ms", "login_rc", "login"},
                             values))
        return false;
    PayloadSample parsed;
    if (!detail::ParseInt(values[0], parsed.t_ms) ||
        !detail::ParseHex32(values[1], parsed.login_rc) ||
        !detail::ParseList(values[2], parsed.login))
        return false;
    sample = std::move(parsed);
    return true;
}

inline std::string FormatStop(std::int64_t t_ms) {
    return "EDEN_PRIMARY_USER_STOP t_ms=" + std::to_string(t_ms);
}

// The shell process user: the uid of the first process named SceShellUI or SceShellCore.
struct ShellSample {
    std::int64_t t_ms = 0;
    std::string process = "-";
    std::int32_t pid = -1;
    std::int32_t user = -1;
    std::uint32_t rc = 0;
};

inline bool IsShellProcess(std::string_view name) {
    return name == "SceShellUI" || name == "SceShellCore";
}

inline std::string FormatShellSample(const ShellSample& sample) {
    return "EDEN_PRIMARY_USER_SHELL t_ms=" + std::to_string(sample.t_ms) +
           " process=" + sample.process + " pid=" + std::to_string(sample.pid) +
           " user=" + std::to_string(sample.user) + " rc=" + detail::Hex(sample.rc);
}

inline bool ParseShellSample(std::string_view line, ShellSample& sample) {
    std::vector<std::string_view> values;
    if (!detail::ParseFields(line, "EDEN_PRIMARY_USER_SHELL",
                             {"t_ms", "process", "pid", "user", "rc"}, values))
        return false;
    if (values[1] != "-" && !IsShellProcess(values[1]))
        return false;
    ShellSample parsed;
    if (!detail::ParseInt(values[0], parsed.t_ms) || !detail::ParseInt(values[2], parsed.pid) ||
        !detail::ParseInt(values[3], parsed.user) || !detail::ParseHex32(values[4], parsed.rc))
        return false;
    parsed.process = std::string{values[1]};
    sample = std::move(parsed);
    return true;
}

}  // namespace Eden::PrimaryUserProbe
