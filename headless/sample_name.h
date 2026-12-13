// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_PS5_SAMPLE_OUT picks the sampling profiler's output file (headless/hang_stacks.h). The
// name rule has no platform and no dependency, so a host test compiles it: tools/check-samples.py
// holds it to the documented names.
#pragma once
#include <cstddef>
#include <string>

namespace Eden::HangStacks {
// A configured name without an extension gets .bin. A dot ends an extension only in the middle of
// the last path component: "samples." (a trailing dot) and "/data/logs/.run" (a hidden file) have
// none, and neither does "v1.2/run" (the dot belongs to the directory). Arm mode inserts the
// sequence before the extension: "samples" -> "samples-3.bin", "run.tar.gz" -> "run.tar-2.gz".
inline std::string SampleFileName(const char* configured, const char* sequence) {
    const std::string name{configured != nullptr && *configured != '\0' ? configured : "samples.bin"};
    const std::size_t slash = name.find_last_of('/');
    const std::size_t first = slash == std::string::npos ? 0 : slash + 1;
    const std::size_t dot = name.rfind('.');
    const bool has_extension = dot != std::string::npos && dot > first && dot + 1 < name.size();
    std::string base = has_extension ? name.substr(0, dot) : name;
    if (!has_extension && !base.empty() && base.back() == '.') base.pop_back();
    const std::string extension = has_extension ? name.substr(dot) : ".bin";
    if (sequence == nullptr) return base + extension;
    return base + "-" + sequence + extension;
}
}
