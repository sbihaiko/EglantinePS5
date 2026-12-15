// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace ps5::audio_in {

constexpr const char* kModulePath = "/system/common/lib/libSceAudioIn.sprx";
constexpr std::uint32_t kRate = 48000;
constexpr std::uint32_t kGrainFrames = 256;
constexpr std::uint32_t kSystemUserId = 0xff;
constexpr std::uint32_t kTypeGeneral = 1;
constexpr std::uint32_t kParamMonoS16 = 0;

// Signatures from shadPS4 src/core/libraries/audio/audioin.h and wie-project/PS4Recomp
// pkg/runtime/modules/libSceAudioIn/ps4_audioin.h.
struct Api {
    int (*open)(int user_id, std::uint32_t type, std::uint32_t index, std::uint32_t len,
                std::uint32_t freq, std::uint32_t param);
    int (*input)(int handle, void* dest);
    int (*close)(int handle);
};

struct Loader {
    int (*load)(const char* path);
    int (*symbol)(int module, const char* name, void** address);
};

struct Failure {
    const char* step = "";
    int code = 0;
};

inline bool CaptureEnabled(const char* value) {
    return value == nullptr || std::string_view{value} != "0";
}

inline void MonoToStereo(std::span<const std::int16_t> mono, std::span<std::int16_t> stereo) {
    for (std::size_t frame = 0; frame < mono.size(); ++frame) {
        stereo[frame * 2] = mono[frame];
        stereo[frame * 2 + 1] = mono[frame];
    }
}

template <typename Fn>
inline bool ResolveSymbol(const Loader& loader, int module, const char* name, Fn& fn,
                          Failure& failure) {
    void* address = nullptr;
    const int rc = loader.symbol(module, name, &address);
    if (rc < 0) {
        failure = {name, rc};
        return false;
    }
    fn = reinterpret_cast<Fn>(address);
    return true;
}

inline bool Resolve(const Loader& loader, Api& api, Failure& failure) {
    const int module = loader.load(kModulePath);
    if (module < 0) {
        failure = {"load", module};
        return false;
    }
    return ResolveSymbol(loader, module, "sceAudioInOpen", api.open, failure) &&
           ResolveSymbol(loader, module, "sceAudioInInput", api.input, failure) &&
           ResolveSymbol(loader, module, "sceAudioInClose", api.close, failure);
}

inline bool OpenCapture(const Api& api, int& handle, Failure& failure) {
    const int rc = api.open(static_cast<int>(kSystemUserId), kTypeGeneral, 0, kGrainFrames,
                            kRate, kParamMonoS16);
    if (rc < 0) {
        failure = {"open", rc};
        return false;
    }
    handle = rc;
    return true;
}

} // namespace ps5::audio_in
