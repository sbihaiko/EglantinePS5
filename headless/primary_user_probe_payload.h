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

}  // namespace Eden::PrimaryUserProbe
