// SPDX-License-Identifier: GPL-3.0-or-later
// Loading fades (loading_fade.h, EDEN_LOADING_FADE; issue #224): the fade from black into the
// loading screen, the one settle movement of the featured card and the fade out into the first
// game frame. Each is checked against its own definition, not against the code under test.
#include "loading_fade.h"

#include <cassert>

int main() {
    using namespace Eden::LoadingFade;

    // The switch is off unless set to a value other than empty or "0".
    assert(!SwitchEnabled(nullptr));
    assert(!SwitchEnabled(""));
    assert(!SwitchEnabled("0"));
    assert(SwitchEnabled("1"));

    // Off, the loading screen fades in over the 0.5 seconds the shader already uses.
    assert(FadeInSeconds(false) == 0.5);
    assert(FadeInSeconds(true) == 0.8);

    // The settle movement starts 12 pixels out and comes to rest when its time ends.
    assert(SettleOffset(true, false, 0.0) == 12.0);
    assert(SettleOffset(true, false, kSettleSeconds) == 0.0);
    assert(SettleOffset(true, false, 0.1) > 0.0);
    assert(SettleOffset(true, false, 0.1) < 12.0);
    assert(SettleOffset(true, false, kSettleSeconds + 1.0) == 0.0);

    // One movement only: the offset never grows.
    double previous = SettleOffset(true, false, 0.0);
    for (double t = 0.02; t <= kSettleSeconds; t += 0.02) {
        const double now = SettleOffset(true, false, t);
        assert(now <= previous);
        previous = now;
    }

    // Reduced motion and the switch both remove the settle movement.
    assert(SettleOffset(true, true, 0.0) == 0.0);
    assert(SettleOffset(true, true, 0.1) == 0.0);
    assert(SettleOffset(false, false, 0.0) == 0.0);

    // Before the first game frame the loading screen is opaque, whatever the switch says.
    assert(LoadingOpacity(false, -0.5) == 1.0);
    assert(LoadingOpacity(true, -0.5) == 1.0);

    // Off, the loading screen is cut at the first game frame, as before.
    assert(LoadingOpacity(false, 0.0) == 0.0);
    assert(LoadingOpacity(false, 0.2) == 0.0);

    // On, it fades out over kFadeOutSeconds and is clear after that.
    assert(LoadingOpacity(true, 0.0) == 1.0);
    assert(LoadingOpacity(true, 0.2) > 0.0);
    assert(LoadingOpacity(true, 0.2) < 1.0);
    assert(LoadingOpacity(true, kFadeOutSeconds) == 0.0);
    assert(LoadingOpacity(true, kFadeOutSeconds + 1.0) == 0.0);

    // The fade out never brightens again.
    previous = LoadingOpacity(true, 0.0);
    for (double t = 0.02; t <= kFadeOutSeconds; t += 0.02) {
        const double now = LoadingOpacity(true, t);
        assert(now <= previous);
        previous = now;
    }

    return 0;
}
