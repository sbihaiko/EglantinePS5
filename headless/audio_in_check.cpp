// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 microphone capture (audio_in_capture.h): the EDEN_PS5_MIC switch, the sceAudioIn format
// chosen for Eden's request, S16 channel conversion, resampling and the fallback to the null
// stream with its one reason line.
#include "audio_in_capture.h"
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace {
using namespace Eden::AudioIn;

struct LoaderState {
    std::int32_t module = 7;
    const char* missing = nullptr;
    std::int32_t missing_rc = -2;
    int loads = 0;
    std::vector<std::string_view> symbols;
    std::string_view path;
};
LoaderState loader_state;

std::int32_t FakeLoad(const char* path, std::size_t argc, const void* argv, std::uint32_t flags,
                      void* option, void* result) {
    ++loader_state.loads;
    loader_state.path = path != nullptr ? path : "";
    (void)argc;
    (void)argv;
    (void)flags;
    (void)option;
    (void)result;
    return loader_state.module;
}

struct OpenState {
    std::int32_t result = 0x30000001;
    int calls = 0;
    std::int32_t user = 0;
    std::uint32_t type = 0;
    std::uint32_t index = 0;
    std::uint32_t len = 0;
    std::uint32_t freq = 0;
    std::uint32_t param = 0;
};
OpenState open_state;

std::int32_t FakeOpen(std::int32_t user, std::uint32_t type, std::uint32_t index,
                      std::uint32_t len, std::uint32_t freq, std::uint32_t param) {
    ++open_state.calls;
    open_state.user = user;
    open_state.type = type;
    open_state.index = index;
    open_state.len = len;
    open_state.freq = freq;
    open_state.param = param;
    return open_state.result;
}

std::int32_t FakeInput(std::int32_t, void*) {
    return 0;
}

std::int32_t FakeClose(std::int32_t) {
    return 0;
}

std::int32_t FakeSymbol(std::int32_t handle, const char* symbol, void** address) {
    (void)handle;
    const std::string_view name = symbol != nullptr ? symbol : "";
    loader_state.symbols.push_back(name);
    if (loader_state.missing != nullptr && name == loader_state.missing) {
        return loader_state.missing_rc;
    }
    if (name == "sceAudioInOpen") {
        *address = reinterpret_cast<void*>(&FakeOpen);
    } else if (name == "sceAudioInInput") {
        *address = reinterpret_cast<void*>(&FakeInput);
    } else if (name == "sceAudioInClose") {
        *address = reinterpret_cast<void*>(&FakeClose);
    } else {
        *address = nullptr;
    }
    return 0;
}
} // namespace

int main() {
    // EDEN_PS5_MIC defaults on; only "0" restores the null stream.
    assert(CaptureEnabled(nullptr));
    assert(CaptureEnabled(""));
    assert(CaptureEnabled("1"));
    assert(CaptureEnabled("true"));
    assert(!CaptureEnabled("0"));

    // The PS5 input API accepts 48 kHz and 16 kHz S16 mono or stereo. Eden asks for 48 kHz at
    // one, two or six channels; a channel count above two opens stereo, and a rate the device
    // cannot open uses the nearest supported rate for the converter to resample.
    {
        const auto mono = PlanOpen(48000, 1);
        assert(mono.rate == 48000 && mono.channels == 1 && mono.param == kParamS16Mono);
        assert(mono.grain_frames == 256);
        const auto stereo = PlanOpen(48000, 2);
        assert(stereo.rate == 48000 && stereo.channels == 2 && stereo.param == kParamS16Stereo);
        const auto surround = PlanOpen(48000, 6);
        assert(surround.rate == 48000 && surround.channels == 2 &&
               surround.param == kParamS16Stereo);
        const auto low_rate = PlanOpen(16000, 2);
        assert(low_rate.rate == 16000 && low_rate.channels == 2);
        assert(PlanOpen(44100, 2).rate == 48000);
        assert(PlanOpen(8000, 1).rate == 16000);
    }

    // Channel conversion to the guest layout: mono duplicates to front left and right, stereo
    // downmixes to mono, and a 5.1 request keeps front left and right with the rest silent.
    {
        const std::array<std::int16_t, 4> mono_in{100, -200, 32767, -32768};
        assert(ConvertChannels(mono_in, 1, 2) ==
               (std::vector<std::int16_t>{100, 100, -200, -200, 32767, 32767, -32768, -32768}));
        const std::array<std::int16_t, 2> mono_short{1234, -1234};
        assert(ConvertChannels(mono_short, 1, 6) ==
               (std::vector<std::int16_t>{1234, 1234, 0, 0, 0, 0, -1234, -1234, 0, 0, 0, 0}));
        const std::array<std::int16_t, 6> stereo_in{100, 300, -100, -300, 32767, 32767};
        assert(ConvertChannels(stereo_in, 2, 1) == (std::vector<std::int16_t>{200, -200, 32767}));
        const std::array<std::int16_t, 4> stereo_short{100, 200, 300, 400};
        assert(ConvertChannels(stereo_short, 2, 6) ==
               (std::vector<std::int16_t>{100, 200, 0, 0, 0, 0, 300, 400, 0, 0, 0, 0}));
    }

    // At Eden's 48 kHz the converter only converts channels.
    {
        Converter stereo(48000, 2, 48000, 2);
        const std::array<std::int16_t, 4> input{10, 20, -30, -40};
        assert(stereo.Process(input) == (std::vector<std::int16_t>{10, 20, -30, -40}));

        Converter surround(48000, 2, 48000, 6);
        const std::array<std::int16_t, 4> stereo_in{100, 200, -100, -200};
        assert(surround.Process(stereo_in) ==
               (std::vector<std::int16_t>{100, 200, 0, 0, 0, 0, -100, -200, 0, 0, 0, 0}));

        Converter duplicate(48000, 1, 48000, 2);
        const std::array<std::int16_t, 2> mono_in{7, -8};
        assert(duplicate.Process(mono_in) == (std::vector<std::int16_t>{7, 7, -8, -8}));
    }

    // A different capture rate is resampled to Eden's rate, including across grains: a 16 kHz
    // stream produces three 48 kHz frames per source frame by linear interpolation.
    {
        Converter up(16000, 1, 48000, 1);
        const std::array<std::int16_t, 2> first{0, 300};
        assert(up.Process(first) == (std::vector<std::int16_t>{0, 100, 200, 300}));
        const std::array<std::int16_t, 1> second{600};
        assert(up.Process(second) == (std::vector<std::int16_t>{400, 500, 600}));

        Converter down(48000, 1, 16000, 1);
        const std::array<std::int16_t, 7> ramp{0, 100, 200, 300, 400, 500, 600};
        assert(down.Process(ramp) == (std::vector<std::int16_t>{0, 300, 600}));
    }

    // One-frame grains across interpolation boundaries keep the un-emitted tail in pending_
    // and advance only for frames emitted: a ramp has no repeated or skipped samples.
    {
        Converter up(16000, 1, 48000, 1);
        std::vector<std::int16_t> got;
        for (int i = 0; i < 6; ++i) {
            const std::array<std::int16_t, 1> grain{static_cast<std::int16_t>(300 * i)};
            const auto out = up.Process(grain);
            got.insert(got.end(), out.begin(), out.end());
        }
        std::vector<std::int16_t> expected;
        for (int i = 0; i < 16; ++i)
            expected.push_back(static_cast<std::int16_t>(100 * i));
        assert(got == expected);

        Converter down(48000, 1, 16000, 1);
        std::vector<std::int16_t> down_got;
        for (int i = 0; i < 9; ++i) {
            const std::array<std::int16_t, 1> grain{static_cast<std::int16_t>(100 * i)};
            const auto out = down.Process(grain);
            down_got.insert(down_got.end(), out.begin(), out.end());
        }
        assert(down_got == (std::vector<std::int16_t>{0, 300, 600}));

        // Mono capture upsampled to stereo, one mono frame per grain.
        Converter to_stereo(16000, 1, 48000, 2);
        const std::array<std::int16_t, 1> first{0};
        assert(to_stereo.Process(first) == (std::vector<std::int16_t>{0, 0}));
        const std::array<std::int16_t, 1> second{300};
        assert(to_stereo.Process(second) ==
               (std::vector<std::int16_t>{100, 100, 200, 200, 300, 300}));
    }

    // Resolving libSceAudioIn loads it once and resolves the three entry points by name.
    Loader loader{&FakeLoad, &FakeSymbol};
    {
        loader_state = {};
        open_state = {};
        const auto resolved = Resolve(loader);
        assert(resolved.Ok());
        assert(loader_state.loads == 1);
        assert(loader_state.path == kModulePath);
        assert(loader_state.symbols.size() == 3);
        assert(loader_state.symbols[0] == "sceAudioInOpen");
        assert(loader_state.symbols[1] == "sceAudioInInput");
        assert(loader_state.symbols[2] == "sceAudioInClose");
        assert(resolved.api.open != nullptr && resolved.api.input != nullptr &&
               resolved.api.close != nullptr);

        const auto plan = PlanOpen(48000, 2);
        const auto opened = OpenCapture(resolved.api, plan);
        assert(opened.Ok() && opened.handle == 0x30000001);
        assert(open_state.calls == 1);
        assert(open_state.user == kSystemUserId && open_state.type == kTypeGeneral);
        assert(open_state.index == 0 && open_state.len == plan.grain_frames);
        assert(open_state.freq == 48000 && open_state.param == kParamS16Stereo);
        assert(!UseNullStream(true, opened.failure));
        assert(opened.failure.Empty());

        // The capture is behind the switch: off always means the null stream.
        assert(UseNullStream(false, opened.failure));
    }

    // A failed open (no input device) falls back to the null stream with one line naming the
    // step and the return code.
    {
        loader_state = {};
        const auto resolved = Resolve(loader);
        assert(resolved.Ok());
        open_state = {};
        open_state.result = -5;
        const auto opened = OpenCapture(resolved.api, PlanOpen(48000, 2));
        assert(!opened.Ok() && opened.handle == -5);
        assert(opened.failure.step == "open" && opened.failure.symbol.empty());
        assert(opened.failure.rc == -5);
        assert(UseNullStream(true, opened.failure));
        assert(FailureLine(opened.failure) == "EDEN_PS5_MIC fallback step=open rc=-5");
    }

    // A failed module load falls back with its return code.
    {
        loader_state = {};
        loader_state.module = -1;
        const auto resolved = Resolve(loader);
        assert(!resolved.Ok());
        assert(resolved.failure.step == "load" && resolved.failure.symbol.empty());
        assert(resolved.failure.rc == -1);
        assert(UseNullStream(true, resolved.failure));
        assert(FailureLine(resolved.failure) == "EDEN_PS5_MIC fallback step=load rc=-1");
    }

    // A failed symbol lookup names the missing symbol and its return code.
    {
        loader_state = {};
        loader_state.missing = "sceAudioInInput";
        loader_state.missing_rc = -2;
        const auto resolved = Resolve(loader);
        assert(!resolved.Ok());
        assert(resolved.failure.step == "symbol");
        assert(resolved.failure.symbol == "sceAudioInInput");
        assert(resolved.failure.rc == -2);
        assert(UseNullStream(true, resolved.failure));
        assert(FailureLine(resolved.failure) ==
               "EDEN_PS5_MIC fallback step=symbol symbol=sceAudioInInput rc=-2");
    }

    // A capture thread that cannot start falls back with its own step and return code.
    {
        const Failure failure{kWorkerStep, {}, -1};
        assert(UseNullStream(true, failure));
        assert(FailureLine(failure) == "EDEN_PS5_MIC fallback step=worker rc=-1");
    }
    return 0;
}
