// SPDX-License-Identifier: GPL-3.0-or-later
// Startup frame trace (startup_frame_trace.h) for the shortcut fade spike (#225): the
// EDEN_STARTUP_FRAME_TRACE switch, the process-start line, the first presented frame and the first
// game frame, each written once with the elapsed time from process start.
#include "startup_frame_trace.h"
#include <cassert>
#include <string>

int main() {
    using namespace Eden::StartupFrameTrace;
    // The switch is unset or off by default: unset, empty and "0" leave the trace off; "1" and the
    // other Truthy spellings turn it on.
    assert(!SwitchEnabled(nullptr));
    assert(!SwitchEnabled(""));
    assert(!SwitchEnabled("0"));
    assert(SwitchEnabled("1"));
    assert(SwitchEnabled("true"));
    // A recorder that is not enabled writes no line and consumes no event.
    {
        Recorder recorder;
        assert(!recorder.Enabled());
        assert(recorder.ProcessStartLine().empty());
        assert(recorder.Presented("Vulkan", "loading", 2000000).empty());
        assert(recorder.FirstGameFrame("Vulkan", 3000000).empty());
    }
    // The process-start line is written once and carries the time taken at process entry.
    {
        Recorder recorder;
        recorder.MarkProcessStart(1000000000);
        recorder.SetEnabled(true);
        assert(recorder.Enabled());
        assert(recorder.StartNanos() == 1000000000);
        assert(recorder.ProcessStartLine() ==
               "EDEN_STARTUP_FRAME event=process_start mono_ns=1000000000");
        assert(recorder.ProcessStartLine().empty());
    }
    // The first presented frame is written once, with its backend, whether it is the loading
    // screen or the game, and the elapsed time from process start in whole milliseconds.
    {
        Recorder recorder;
        recorder.MarkProcessStart(1000000000);
        recorder.SetEnabled(true);
        assert(recorder.Presented("Vulkan", "loading", 1125000000) ==
               "EDEN_STARTUP_FRAME event=first_present backend=Vulkan phase=loading elapsed_ms=125 mono_ns=1125000000");
        assert(recorder.Presented("Vulkan", "loading", 1200000000).empty());
        assert(recorder.Presented("Vulkan", "game", 2000000000).empty());
    }
    // The first game frame is written once, after the loading frames.
    {
        Recorder recorder;
        recorder.MarkProcessStart(1000000000);
        recorder.SetEnabled(true);
        assert(recorder.Presented("OpenGL", "loading", 1100000000) ==
               "EDEN_STARTUP_FRAME event=first_present backend=OpenGL phase=loading elapsed_ms=100 mono_ns=1100000000");
        assert(recorder.FirstGameFrame("OpenGL", 3500000000) ==
               "EDEN_STARTUP_FRAME event=first_game_frame backend=OpenGL elapsed_ms=2500 mono_ns=3500000000");
        assert(recorder.FirstGameFrame("OpenGL", 3600000000).empty());
    }
    // A game frame that is the first frame presented writes both lines: first_present names the
    // phase as game, then first_game_frame records it.
    {
        Recorder recorder;
        recorder.MarkProcessStart(1000000000);
        recorder.SetEnabled(true);
        assert(recorder.Presented("OpenGL", "game", 1500000000) ==
               "EDEN_STARTUP_FRAME event=first_present backend=OpenGL phase=game elapsed_ms=500 mono_ns=1500000000");
        assert(recorder.FirstGameFrame("OpenGL", 1500000000) ==
               "EDEN_STARTUP_FRAME event=first_game_frame backend=OpenGL elapsed_ms=500 mono_ns=1500000000");
    }
    // The elapsed time truncates to whole milliseconds.
    {
        Recorder recorder;
        recorder.MarkProcessStart(1000000000);
        recorder.SetEnabled(true);
        assert(recorder.Presented("Vulkan", "loading", 1001999999) ==
               "EDEN_STARTUP_FRAME event=first_present backend=Vulkan phase=loading elapsed_ms=1 mono_ns=1001999999");
    }
    // Marking the process start again keeps the time taken at process entry.
    {
        Recorder recorder;
        recorder.MarkProcessStart(1000000000);
        recorder.MarkProcessStart(2000000000);
        assert(recorder.StartNanos() == 1000000000);
    }
    return 0;
}
