// SPDX-License-Identifier: GPL-3.0-or-later
// Autoload start gate of the tile filter (spec #195, issue #216). The console autoloader starts the
// payload at every boot. The gate stops a failing start: it counts the starts that did not end in
// success in a persisted counter, refuses the start once the counter reaches the bound, and resets the
// counter on a success. The counter is written before the run, so a start that crashes counts as
// failed. The disable sentinel prevents the start and leaves the counter alone.
#pragma once

#include <cstddef>
#include <functional>
#include <string>

namespace Eden::VisibilityAutoload {

// Read once at start. Unset, empty or 0 is off, which is the default.
inline constexpr const char* kSwitch = "EDEN_VISIBILITY_AUTOLOAD";
// The number of consecutive failed starts after which the gate stops starting. Read once at start.
inline constexpr const char* kRetriesSwitch = "EDEN_VISIBILITY_AUTOLOAD_RETRIES";
inline constexpr int kDefaultRetries = 3;
inline constexpr int kMaxRetries = 10;
// Issue #252: on, the start runs watch mode instead of one apply-once. Read once at start. Unset, empty or
// 0 is off, which is the default.
inline constexpr const char* kWatchSwitch = "EDEN_VISIBILITY_AUTOLOAD_WATCH";
inline constexpr const char* kCounterHeader = "eglantineps5-tile-filter-autoload 1";
inline constexpr const char* kCounterKey = "failed_starts=";

enum class Gate { start, off, sentinel, retries_exhausted, counter_unreadable, counter_write_failed };

inline const char* GateName(Gate gate) {
    switch (gate) {
    case Gate::start: return "start";
    case Gate::off: return "off";
    case Gate::sentinel: return "sentinel";
    case Gate::retries_exhausted: return "retries_exhausted";
    case Gate::counter_unreadable: return "counter_unreadable";
    case Gate::counter_write_failed: return "counter_write_failed";
    }
    return "unknown";
}

// Unset or empty gives the default. A whole number from 1 to kMaxRetries is accepted; anything else
// is refused.
inline bool ParseRetries(const char* value, int& retries) {
    if (value == nullptr || value[0] == '\0') {
        retries = kDefaultRetries;
        return true;
    }
    int parsed = 0;
    std::size_t digits = 0;
    for (const char* c = value; *c != '\0'; ++c, ++digits) {
        if (*c < '0' || *c > '9' || digits >= 2) return false;
        parsed = parsed * 10 + (*c - '0');
    }
    if (parsed < 1 || parsed > kMaxRetries) return false;
    retries = parsed;
    return true;
}

inline std::string SerializeCounter(int failed_starts) {
    return std::string(kCounterHeader) + "\n" + kCounterKey + std::to_string(failed_starts) + "\n";
}

// Exactly the text SerializeCounter writes. A missing header, a negative or non-numeric value and a
// missing final line ending are refused.
inline bool ParseCounter(const std::string& text, int& failed_starts) {
    const std::string prefix = std::string(kCounterHeader) + "\n" + kCounterKey;
    if (text.size() <= prefix.size() + 1 || text.compare(0, prefix.size(), prefix) != 0 ||
        text.back() != '\n')
        return false;
    const std::string digits = text.substr(prefix.size(), text.size() - prefix.size() - 1);
    if (digits.empty() || digits.size() > 6) return false;
    int value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    failed_starts = value;
    return true;
}

class Store {
public:
    virtual ~Store() = default;
    virtual bool SentinelPresent() = 0;
    // Returns false when the counter cannot be read. present is false when there is no counter yet.
    virtual bool ReadCounter(std::string& text, bool& present) = 0;
    virtual bool WriteCounter(const std::string& text) = 0;
};

struct Decision {
    Gate gate = Gate::off;
    int failed_starts = 0; // the counter before this start
    int retries = 0;
};

// Decides one start. On Gate::start the counter already holds failed_starts + 1.
inline Decision Begin(Store& store, bool enabled, int retries) {
    Decision decision;
    decision.retries = retries;
    if (!enabled) return decision;
    if (store.SentinelPresent()) {
        decision.gate = Gate::sentinel;
        return decision;
    }
    std::string text;
    bool present = false;
    if (!store.ReadCounter(text, present) ||
        (present && !ParseCounter(text, decision.failed_starts))) {
        decision.gate = Gate::counter_unreadable;
        return decision;
    }
    if (decision.failed_starts >= retries) {
        decision.gate = Gate::retries_exhausted;
        return decision;
    }
    if (!store.WriteCounter(SerializeCounter(decision.failed_starts + 1))) {
        decision.gate = Gate::counter_write_failed;
        return decision;
    }
    decision.gate = Gate::start;
    return decision;
}

// A success resets the counter. A failure keeps the count that Begin wrote.
inline bool Finish(Store& store, bool succeeded) {
    return !succeeded || store.WriteCounter(SerializeCounter(0));
}

struct Outcome : Decision {
    bool ran = false;
    int exit_code = 0;
    bool reset = false;
};

// Begin, the run when the gate allows it, then Finish. run returns the exit code; 0 is a success.
template <typename Run>
Outcome Guard(Store& store, bool enabled, int retries, Run&& run) {
    Outcome outcome;
    static_cast<Decision&>(outcome) = Begin(store, enabled, retries);
    if (outcome.gate != Gate::start) return outcome;
    outcome.ran = true;
    outcome.exit_code = run();
    outcome.reset = outcome.exit_code == 0 && Finish(store, true);
    return outcome;
}

// The watch start (issue #252). The watch does not end on success, so the counter resets on the first
// good apply: run receives a callback that resets the counter once. A watch that ends with no good apply
// keeps the count that Begin wrote, so the retry bound still stops a failing start.
template <typename Run>
Outcome GuardWatch(Store& store, bool enabled, int retries, Run&& run) {
    Outcome outcome;
    static_cast<Decision&>(outcome) = Begin(store, enabled, retries);
    if (outcome.gate != Gate::start) return outcome;
    outcome.ran = true;
    bool attempted = false;
    const std::function<void()> on_good_apply = [&store, &outcome, &attempted]() {
        if (attempted) return;
        attempted = true;
        outcome.reset = Finish(store, true);
    };
    outcome.exit_code = run(on_good_apply);
    return outcome;
}

} // namespace Eden::VisibilityAutoload
