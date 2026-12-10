// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation and the user's Lossless.dll. The console's presentation keeps one refresh
// between presents whenever frame generation is on (vk_present_manager.cpp, MinimumPresentInterval):
// a generated frame and the real frame after it would otherwise land on one vblank. A session
// whose generator cannot run therefore shows only its real frames, at half the output rate, and
// the reason is a line far from the settings that asked for it.
//
// EDEN_FRAMEGEN_REQUIRE_LOSSLESS (set, and not "0") refuses frame generation for such a session
// instead, before the renderer starts, and the session says why. The switch is off unless set,
// because every new behaviour in this port is opt-in; with it off the session still says the line,
// so the half rate is never silent. The refusal applies only to Lossless Scaling's own generator
// (LSFG), not to the built-in optical flow.
#pragma once

namespace Eden::FrameGenGate {

// Where the session asked for frame generation. The settings file always asks; the app folder's
// framegen.txt asks for a session whose settings did not (headless/main.cpp).
enum class Source { None, Settings, Override };

// The user's Lossless.dll, as far as this decision needs it. A dictionary that is present but
// cannot be read is distinct from one that is absent, so the line can name what it found.
enum class Dll { Ok, NotInstalled, Unreadable, Other };

// The message the app already carries for a missing Lossless.dll.
inline constexpr const char* kNotInstalledMessage = "Lossless.dll not installed";

// VideoCore::FrameGen::LosslessStatus (frame_gen/lossless_dll.h): 0 is Ok, 1 is NotInstalled,
// 2 is a DLL that is there but unreadable; 3 and up are other failures that also stop LSFG.
constexpr Dll DllFromStatus(unsigned status) {
    return status == 0   ? Dll::Ok
           : status == 1 ? Dll::NotInstalled
           : status == 2 ? Dll::Unreadable
                         : Dll::Other;
}

struct Request {
    Source source;         // who asked for frame generation
    bool supported;        // the renderer can run it (Vulkan)
    bool needs_lossless;   // the chosen generator is Lossless Scaling's LSFG
    Dll dll;               // the user's Lossless.dll, as the core found it
    bool require_lossless; // EDEN_FRAMEGEN_REQUIRE_LOSSLESS set and not "0"
};

struct Decision {
    bool enabled; // the value for Settings::values.frame_gen
    bool refused; // asked for, and refused because LSFG cannot run
    Dll reason;   // Dll::Ok when not refused; otherwise the state that refused it
};

constexpr Decision Decide(const Request& request) {
    const bool asked = request.source != Source::None && request.supported;
    // Every state but Ok means LSFG cannot run: a DLL that is absent, unreadable, not a PE, has no
    // LSFG shaders, or whose shaders did not translate. Refusing keeps the session at a rate it
    // can fill instead of half of one.
    if (request.require_lossless && asked && request.needs_lossless && request.dll != Dll::Ok) {
        return Decision{false, true, request.dll};
    }
    return Decision{asked, false, Dll::Ok};
}

} // namespace Eden::FrameGenGate
