// SPDX-License-Identifier: GPL-3.0-or-later
// The console side of EDEN_PRIMARY_USER_PROBE (issue #205): one background thread samples every
// candidate signal at the 250 ms poll and immediately after each SDK user event. The switch is
// read once by main() before Start() is called; only PS5_NATIVE builds sample the console.
#pragma once

#include <memory>

namespace Eden::PrimaryUserProbe {

class Probe {
public:
    Probe();
    ~Probe();
    Probe(const Probe&) = delete;
    Probe& operator=(const Probe&) = delete;
    void Start();
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Start the probe when built for the console; returns nullptr on a host build.
std::unique_ptr<Probe> Start();

}  // namespace Eden::PrimaryUserProbe
