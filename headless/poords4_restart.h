// SPDX-License-Identifier: GPL-3.0-or-later
// The console side of EDEN_POORDS4_AUTO_RESTART (poords4_bridge.h): read once at app start, after
// env.txt applies and after elevation gave storage access.
#pragma once

namespace Eden::PoorDS4
{

// Reads EDEN_POORDS4_AUTO_RESTART once at app start. When it is on, reads PoorDS4's supervisor
// record and logs the decision line. When the record names an app-close stop, sends PoorDS4.elf
// to the payload loader on loopback port 9021, the way the elevation helper reaches the loader,
// retries a refused connection a bounded number of times, and logs the result line.
void RestartStoppedAtStart();

} // namespace Eden::PoorDS4
