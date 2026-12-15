// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_CRAM_SCAN_OFF=1 turns off only the scanner thread's pass (ScanPass). The guest memory
// service stays on: ServiceStart still runs its self-test, publishes the guest range and installs
// the write-fault handler, so a guest page fault is answered as before. Read once at start,
// default off: with the switch unset the service and its scanner pass behave as before.
#pragma once

namespace Eden::GuestMemory {

// The effective state of the scanner switch: `service` is the guest memory service answering
// faults, and `scan_pass` is ScanPass running in ScannerLoop.
struct ScannerGate {
    bool service;
    bool scan_pass;
};

inline constexpr ScannerGate ResolveScannerGate(bool service_requested, bool scan_requested,
                                                bool scan_off) noexcept {
    return {service_requested, service_requested && scan_requested && !scan_off};
}

} // namespace Eden::GuestMemory
