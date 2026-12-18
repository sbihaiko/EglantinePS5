// SPDX-License-Identifier: GPL-3.0-or-later
// The Switch generation the library shows in place of a game file's extension (#184). The format
// string held by Game::format stays the raw extension ("NSP", "XCI", "NUP" or "DIR", sometimes
// with a source tag like "NFS NUP"): the mapping is presentation-only.
#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace Eden::GameFormat {

// NSP and XCI are Switch 1 titles; NUP and DIR are Switch 2 titles. 0 for any other value.
inline int Generation(std::string_view format) {
    if (format == "NSP" || format == "XCI") return 1;
    if (format == "NUP" || format == "DIR") return 2;
    return 0;
}

// The raw value split at its first space: "NFS NUP" -> tag "NFS ", body "NUP"; "NUP" -> "", "NUP".
struct Split {
    std::string tag;
    std::string body;
};

inline Split SplitFormat(std::string_view raw) {
    Split result;
    const std::size_t space = raw.find(' ');
    if (space != std::string_view::npos) {
        result.tag.assign(raw.substr(0, space + 1));
        result.body.assign(raw.substr(space + 1));
    } else {
        result.body.assign(raw);
    }
    return result;
}

// The text the screen shows: the tag kept, and the generation in place of the format body. An
// unknown body stays as it is.
inline std::string Label(std::string_view raw, std::string_view switch1, std::string_view switch2) {
    const Split split = SplitFormat(raw);
    const int generation = Generation(split.body);
    if (generation == 1) return split.tag + std::string(switch1);
    if (generation == 2) return split.tag + std::string(switch2);
    return split.tag + split.body;
}

} // namespace Eden::GameFormat
