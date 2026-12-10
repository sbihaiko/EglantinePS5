// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation and the user's Lossless.dll (frame_gen_gate.h): with
// EDEN_FRAMEGEN_REQUIRE_LOSSLESS set, a session that asks for Lossless Scaling frame generation
// without a DLL that can run it runs no frame generation, rather than half a rate it cannot fill.
#include "frame_gen_gate.h"
#include <cassert>
#include <string_view>

int main() {
    using namespace Eden::FrameGenGate;
    // Off by default: a missing Lossless.dll leaves the session's choice as it is.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::NotInstalled, false});
        assert(decision.enabled && !decision.refused && decision.reason == Dll::Ok);
    }
    // On: frame generation is refused, and the message is the one already in the app.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::NotInstalled, true});
        assert(!decision.enabled && decision.refused && decision.reason == Dll::NotInstalled);
        assert(std::string_view{kNotInstalledMessage} == "Lossless.dll not installed");
    }
    // On, with the DLL installed: frame generation runs.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::Ok, true});
        assert(decision.enabled && !decision.refused);
    }
    // On, another generator (the built-in optical flow): the DLL does not matter.
    {
        const auto decision = Decide(Request{Source::Settings, true, false, Dll::NotInstalled, true});
        assert(decision.enabled && !decision.refused);
    }
    // Nothing asked: nothing to refuse.
    {
        const auto decision = Decide(Request{Source::None, true, true, Dll::NotInstalled, true});
        assert(!decision.enabled && !decision.refused);
    }
    // The app folder's framegen.txt asked although the settings did not: the same refusal, and
    // the report names the override rather than a setting the session never chose.
    {
        const auto decision = Decide(Request{Source::Override, true, true, Dll::NotInstalled, true});
        assert(!decision.enabled && decision.refused);
    }
    // A renderer that cannot run frame generation (not Vulkan): nothing to refuse.
    {
        const auto decision = Decide(Request{Source::Settings, false, true, Dll::NotInstalled, true});
        assert(!decision.enabled && !decision.refused);
    }
    // A DLL that is there but unreadable also stops LSFG, so it is refused too, with its own
    // reason: the line names an unreadable DLL rather than one that is not installed.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::Unreadable, true});
        assert(!decision.enabled && decision.refused && decision.reason == Dll::Unreadable);
    }
    // With the switch off, an unreadable DLL keeps the session's choice: the core's own line
    // names it and the half rate stays a choice, not a refusal.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::Unreadable, false});
        assert(decision.enabled && !decision.refused);
    }
    // No LSFG shaders in the DLL (status 4) also stops LSFG: refused like the others.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, DllFromStatus(4), true});
        assert(!decision.enabled && decision.refused && decision.reason == Dll::Other);
    }
    // VideoCore::FrameGen::LosslessStatus: 0 Ok, 1 NotInstalled, 2 unreadable, the rest failures.
    assert(DllFromStatus(0) == Dll::Ok);
    assert(DllFromStatus(1) == Dll::NotInstalled);
    assert(DllFromStatus(2) == Dll::Unreadable);
    assert(DllFromStatus(4) == Dll::Other);
    assert(DllFromStatus(6) == Dll::Other);
    return 0;
}
