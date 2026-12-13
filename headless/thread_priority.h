// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// (EglantinePS5, #116) Thread priorities on the console. Common::SetCurrentThreadPriority had no
// console branch: the generic one asks for SCHED_OTHER with a POSIX-ordered number, which the
// console may ignore or read upside down, and threads of one priority are not time-sliced there.
// The audio threads asked for High and the shader compilers for Low, and all of them may have
// shared one level, so a libdav1d worker or a shader compile held a CPU until it blocked.
//
// Every call reads the thread's policy and priority and prints, once per thread and change:
//   EDEN_THREAD_PRIO name= level= policy= was= now= delta= range=min..max error=
// Without a switch the caller's old code runs (`fallback`) and the line shows what it did. The
// switches:
// - EDEN_PS5_PRIO_LADDER=1: priority = the process's first priority + the level's step, where a
//   lower number runs first (Sony's libkernel: 256 highest, 767 lowest, 700 default; from
//   memory, not from a header here). EDEN_PS5_PRIO_LADDER=-1 mirrors the steps, for a console
//   that orders them the POSIX way. Phase 0 of the A/B (docs/OOT-MEMORY.md) shows which one holds.
// - EDEN_PS5_PRIO="name=delta/name=delta" (; or / between entries, as EDEN_PS5_PLACE): the step
//   of that thread name, ladder or not. Read on each call: env.txt arrives after the launcher's
//   threads start.
// The first priority is the one the first caller of the process read, before any change: a
// thread inherits its creator's priority, and a base read per thread would stack the steps (a
// shader compiler the GPU thread starts would end at Critical + Low = Normal). The policy stays
// the thread's own. The value is not clamped: a number the kernel refuses comes
// back as error= and the thread keeps its priority.
#include <pthread.h>
#include <sched.h>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace Eden::ThreadPriority {
// Common::ThreadPriority Low, Normal, High, VeryHigh, Critical.
inline constexpr int kLevelSteps[5] = {40, 0, -20, -30, -40};
inline constexpr const char* kLevelNames[5] = {"Low", "Normal", "High", "VeryHigh", "Critical"};
// The movie decoder nx2:vdec and the libdav1d workers it starts: below Normal, above Low (the
// shader compilers).
inline constexpr int kDecoderStep = 20;

// The step EDEN_PS5_PRIO gives `name`, if it lists it. An entry whose delta is not a signed
// decimal number is skipped.
inline std::optional<int> OverrideStep(const char* spec, std::string_view name) {
    if (spec == nullptr || name.empty()) return std::nullopt;
    std::string_view rest{spec};
    while (!rest.empty()) {
        const size_t end = rest.find_first_of(";/");
        const std::string_view entry = rest.substr(0, end);
        rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
        const size_t eq = entry.find('=');
        if (eq == std::string_view::npos || entry.substr(0, eq) != name) continue;
        std::string_view value = entry.substr(eq + 1);
        bool negative = false;
        if (!value.empty() && (value[0] == '-' || value[0] == '+')) {
            negative = value[0] == '-';
            value.remove_prefix(1);
        }
        if (value.empty() || value.size() > 4) continue;
        int step = 0;
        bool digits = true;
        for (const char ch : value) {
            if (ch < '0' || ch > '9') {
                digits = false;
                break;
            }
            step = step * 10 + (ch - '0');
        }
        if (!digits) continue;
        return negative ? -step : step;
    }
    return std::nullopt;
}

// +1 (lower number runs first), -1 (mirrored), or 0 (off: the default).
inline int LadderDirection(const char* value) {
    if (value == nullptr) return 0;
    const std::string_view text{value};
    if (text == "1") return 1;
    if (text == "-1") return -1;
    return 0;
}

// The step to apply: EDEN_PS5_PRIO for the name first, then the ladder, else none.
inline std::optional<int> ChooseStep(const char* override_spec, const char* ladder,
                                     std::string_view name, int ladder_step) {
    if (const auto step = OverrideStep(override_spec, name)) return step;
    const int direction = LadderDirection(ladder);
    if (direction == 0) return std::nullopt;
    return direction * ladder_step;
}

// The priority the process's first caller read; INT_MIN until then.
inline std::atomic<int> process_base{INT_MIN};

// Without a switch for it, `fallback` (if any) is the change, and its result the error.
using Fallback = int (*)(unsigned level);

// The calling thread at the process's first priority + `ladder_step` (see above), and the report
// line.
// `label` names the level in the report. Returns the error of the change, 0 if none was made.
inline int Apply(const char* name, const char* label, int ladder_step, Fallback fallback = nullptr,
                 unsigned level = 1) {
    thread_local int logged_now = INT_MIN;
    thread_local int logged_step = INT_MIN;
    thread_local int logged_error = INT_MIN;
    const char* const thread_name = name != nullptr ? name : "";
    sched_param param{};
    int policy = -1;
    int error = pthread_getschedparam(pthread_self(), &policy, &param);
    const int was = error ? -1 : param.sched_priority;
    if (!error) {
        int unset = INT_MIN;
        process_base.compare_exchange_strong(unset, was, std::memory_order_relaxed);
    }
    const int base = process_base.load(std::memory_order_relaxed);
    const auto step = ChooseStep(std::getenv("EDEN_PS5_PRIO"), std::getenv("EDEN_PS5_PRIO_LADDER"),
                                 thread_name, ladder_step);
    int now = was;
    bool changed = false;
    if (!step && fallback != nullptr) {
        error = fallback(level);
        changed = true;
    } else if (!error && step && base + *step != was) {
        param.sched_priority = base + *step;
        error = pthread_setschedparam(pthread_self(), policy, &param);
        changed = true;
    }
    if (changed) {
        sched_param after{};
        if (pthread_getschedparam(pthread_self(), &policy, &after) == 0) now = after.sched_priority;
    }
    const int shown_step = step ? *step : INT_MIN;
    if (now != logged_now || shown_step != logged_step || error != logged_error) {
        logged_now = now;
        logged_step = shown_step;
        logged_error = error;
        char delta[16] = "off";
        if (step) std::snprintf(delta, sizeof(delta), "%+d", *step);
        std::fprintf(stderr,
                     "EDEN_THREAD_PRIO name=%s level=%s policy=%d was=%d now=%d delta=%s "
                     "range=%d..%d error=%d\n",
                     thread_name, label, policy, was, now, delta,
                     policy >= 0 ? sched_get_priority_min(policy) : -1,
                     policy >= 0 ? sched_get_priority_max(policy) : -1, error);
    }
    return step || changed ? error : 0;
}

// Common::SetCurrentThreadPriority's console branch: `level` is the ThreadPriority value.
inline int ApplyLevel(const char* name, unsigned level, Fallback fallback = nullptr) {
    const unsigned index = level < 5 ? level : 1;
    return Apply(name, kLevelNames[index], kLevelSteps[index], fallback, level);
}
} // namespace Eden::ThreadPriority
