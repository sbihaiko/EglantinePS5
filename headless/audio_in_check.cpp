// SPDX-License-Identifier: GPL-3.0-or-later
// Host check for the PS5 microphone capture: switch, format conversion, and fallback steps.
#include <array>
#include <cstdint>
#include <cstdio>
#include <string_view>

#include "audio_in_capture.h"

namespace {

using namespace ps5::audio_in;

int failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

constexpr int kModule = 7;
constexpr int kHandle = 3;

int g_load_result = kModule;
const char* g_missing_symbol = nullptr;
int g_open_result = kHandle;
std::uint32_t g_open_type = 0;
std::uint32_t g_open_len = 0;
std::uint32_t g_open_freq = 0;
std::uint32_t g_open_param = 0;

int FakeOpen(int, std::uint32_t type, std::uint32_t, std::uint32_t len, std::uint32_t freq,
             std::uint32_t param) {
    g_open_type = type;
    g_open_len = len;
    g_open_freq = freq;
    g_open_param = param;
    return g_open_result;
}
int FakeInput(int, void*) {
    return 0;
}
int FakeClose(int) {
    return 0;
}

int FakeLoad(const char*) {
    return g_load_result;
}

int FakeSymbol(int, const char* name, void** address) {
    if (g_missing_symbol != nullptr && std::string_view{name} == g_missing_symbol) {
        return -2;
    }
    if (std::string_view{name} == "sceAudioInOpen") {
        *address = reinterpret_cast<void*>(&FakeOpen);
    } else if (std::string_view{name} == "sceAudioInInput") {
        *address = reinterpret_cast<void*>(&FakeInput);
    } else if (std::string_view{name} == "sceAudioInClose") {
        *address = reinterpret_cast<void*>(&FakeClose);
    } else {
        return -3;
    }
    return 0;
}

void ResetFakes() {
    g_load_result = kModule;
    g_missing_symbol = nullptr;
    g_open_result = kHandle;
}

void CheckSwitch() {
    CHECK(CaptureEnabled(nullptr));
    CHECK(CaptureEnabled("1"));
    CHECK(!CaptureEnabled("0"));
}

void CheckMonoToStereo() {
    const std::array<std::int16_t, 4> mono{1, -2, 32767, -32768};
    std::array<std::int16_t, 8> stereo{};
    MonoToStereo(mono, stereo);
    const std::array<std::int16_t, 8> expected{1, 1, -2, -2, 32767, 32767, -32768, -32768};
    CHECK(stereo == expected);
}

void CheckResolveSucceeds() {
    ResetFakes();
    const Loader loader{FakeLoad, FakeSymbol};
    Api api{};
    Failure failure{};
    CHECK(Resolve(loader, api, failure));
    CHECK(api.open == &FakeOpen);
    CHECK(api.input == &FakeInput);
    CHECK(api.close == &FakeClose);
}

void CheckLoadFailure() {
    ResetFakes();
    g_load_result = -1;
    const Loader loader{FakeLoad, FakeSymbol};
    Api api{};
    Failure failure{};
    CHECK(!Resolve(loader, api, failure));
    CHECK(std::string_view{failure.step} == "load");
    CHECK(failure.code == -1);
}

void CheckSymbolFailure() {
    ResetFakes();
    g_missing_symbol = "sceAudioInInput";
    const Loader loader{FakeLoad, FakeSymbol};
    Api api{};
    Failure failure{};
    CHECK(!Resolve(loader, api, failure));
    CHECK(std::string_view{failure.step} == "sceAudioInInput");
    CHECK(failure.code == -2);
}

void CheckOpenRequestsGuestFormat() {
    ResetFakes();
    const Loader loader{FakeLoad, FakeSymbol};
    Api api{};
    Failure failure{};
    CHECK(Resolve(loader, api, failure));
    int handle = -1;
    CHECK(OpenCapture(api, handle, failure));
    CHECK(handle == kHandle);
    CHECK(g_open_type == kTypeGeneral);
    CHECK(g_open_freq == 48000);
    CHECK(g_open_len == 256);
    CHECK(g_open_param == kParamMonoS16);
}

void CheckOpenFailure() {
    ResetFakes();
    g_open_result = -5;
    const Loader loader{FakeLoad, FakeSymbol};
    Api api{};
    Failure failure{};
    CHECK(Resolve(loader, api, failure));
    int handle = -1;
    CHECK(!OpenCapture(api, handle, failure));
    CHECK(std::string_view{failure.step} == "open");
    CHECK(failure.code == -5);
}

} // namespace

int main() {
    CheckSwitch();
    CheckMonoToStereo();
    CheckResolveSucceeds();
    CheckLoadFailure();
    CheckSymbolFailure();
    CheckOpenRequestsGuestFormat();
    CheckOpenFailure();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("audio_in checks passed");
    return 0;
}
