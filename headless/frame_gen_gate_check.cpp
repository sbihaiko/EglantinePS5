// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation and the user's Lossless.dll (frame_gen_gate.h): with
// EDEN_FRAMEGEN_REQUIRE_LOSSLESS=1, a session that asks for Lossless Scaling frame generation
// without the DLL runs no frame generation, rather than half a rate it cannot fill.
#include "frame_gen_gate.h"
#include <cassert>
#include <string_view>

int main() {
    using namespace Eden::FrameGenGate;
    // Off by default: a missing Lossless.dll leaves the session's choice as it is.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::NotInstalled, false});
        assert(decision.enabled && !decision.refused);
    }
    // On: frame generation is refused, and the message is the one already in the app.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::NotInstalled, true});
        assert(!decision.enabled && decision.refused);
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
    // A DLL that is there but unreadable is not "not installed": it keeps the settings and the
    // report the core already writes.
    {
        const auto decision = Decide(Request{Source::Settings, true, true, Dll::Other, true});
        assert(decision.enabled && !decision.refused);
    }
    // VideoCore::FrameGen::LosslessStatus: 0 Ok, 1 NotInstalled, the rest are other failures.
    assert(DllFromStatus(0) == Dll::Ok);
    assert(DllFromStatus(1) == Dll::NotInstalled);
    assert(DllFromStatus(2) == Dll::Other);
    assert(DllFromStatus(6) == Dll::Other);
    return 0;
}
