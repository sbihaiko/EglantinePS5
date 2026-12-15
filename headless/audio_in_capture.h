// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 microphone capture (EDEN_PS5_MIC): the console exposes libSceAudioIn.sprx, which the
// payload SDK does not stub. The stream loads it at run time and resolves sceAudioInOpen,
// sceAudioInInput and sceAudioInClose. The capture sits behind EDEN_PS5_MIC (on unless "0"),
// read once at start. A load, symbol, open or stream-start failure logs one line and falls back
// to the null stream. This header holds the pure decisions, channel conversion and resampling so
// host tests can reach them.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::AudioIn {

inline constexpr const char* kSwitch = "EDEN_PS5_MIC";
inline constexpr const char* kWorkerStep = "worker";
inline constexpr const char* kModulePath = "/system/common/lib/libSceAudioIn.sprx";
inline constexpr std::int32_t kSystemUserId = 0xff;
inline constexpr std::uint32_t kTypeGeneral = 1;
inline constexpr std::uint32_t kParamS16Mono = 0;
inline constexpr std::uint32_t kParamS16Stereo = 2;
inline constexpr std::uint32_t kRate16k = 16000;
inline constexpr std::uint32_t kRate48k = 48000;
inline constexpr std::uint32_t kGrainFrames = 256;

// EDEN_PS5_MIC defaults on, as issue #148 asks. Only the value "0" restores the null stream;
// unset or any other value keeps capture on.
inline bool CaptureEnabled(const char* value) noexcept {
    return value == nullptr || std::string_view{value} != "0";
}

// Signatures: sceKernelLoadStartModule and sceKernelDlsym from OpenOrbis-PS4-Toolchain
// include/orbis/libkernel.h at commit 4b9810b4a6c91da00882540c088b3ff0c0bfce43; sceAudioInOpen,
// sceAudioInInput and sceAudioInClose from shadPS4 src/core/libraries/audio/audioin.h at commit
// 798e787baa7b2887d57aa2061306613051e67929 (parameter rules in audioin.cpp at the same commit).
using LoadModuleFn = std::int32_t (*)(const char*, std::size_t, const void*, std::uint32_t, void*,
                                      void*);
using DlsymFn = std::int32_t (*)(std::int32_t, const char*, void**);
struct Loader {
    LoadModuleFn load = nullptr;
    DlsymFn symbol = nullptr;
};

using OpenFn = std::int32_t (*)(std::int32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                                std::uint32_t, std::uint32_t);
using InputFn = std::int32_t (*)(std::int32_t, void*);
using CloseFn = std::int32_t (*)(std::int32_t);
struct Api {
    OpenFn open = nullptr;
    InputFn input = nullptr;
    CloseFn close = nullptr;
};

// One failure step: "load", "symbol", "open" or "worker", with the missing symbol when
// applicable and the return code from the API call that failed.
struct Failure {
    std::string_view step{};
    std::string_view symbol{};
    std::int32_t rc = 0;
    bool Empty() const noexcept {
        return step.empty();
    }
};

// The one line logged when a stream falls back to the null stream.
inline std::string FailureLine(const Failure& failure) {
    std::string line = "EDEN_PS5_MIC fallback step=";
    line.append(failure.step);
    if (!failure.symbol.empty()) {
        line += " symbol=";
        line.append(failure.symbol);
    }
    line += " rc=";
    line += std::to_string(failure.rc);
    return line;
}

inline bool UseNullStream(bool enabled, const Failure& failure) noexcept {
    return !enabled || !failure.Empty();
}

struct Resolved {
    Api api{};
    Failure failure{};
    bool Ok() const noexcept {
        return failure.Empty();
    }
};

template <typename Fn>
inline bool LookupSymbol(const Loader& loader, std::int32_t module, const char* name, Fn& function,
                         Failure& failure) {
    void* address = nullptr;
    const std::int32_t rc = loader.symbol(module, name, &address);
    if (rc < 0 || address == nullptr) {
        failure = Failure{"symbol", name, rc};
        return false;
    }
    function = reinterpret_cast<Fn>(address);
    return true;
}

// Loads libSceAudioIn and resolves its three entry points. The first failing step is reported.
inline Resolved Resolve(const Loader& loader, const char* path = kModulePath) {
    Resolved result{};
    if (loader.load == nullptr || loader.symbol == nullptr) {
        result.failure = Failure{"load", {}, -1};
        return result;
    }
    const std::int32_t module = loader.load(path, 0, nullptr, 0, nullptr, nullptr);
    if (module < 0) {
        result.failure = Failure{"load", {}, module};
        return result;
    }
    if (!LookupSymbol(loader, module, "sceAudioInOpen", result.api.open, result.failure) ||
        !LookupSymbol(loader, module, "sceAudioInInput", result.api.input, result.failure) ||
        !LookupSymbol(loader, module, "sceAudioInClose", result.api.close, result.failure)) {
        return result;
    }
    return result;
}

struct Plan {
    std::uint32_t rate = kRate48k;          // hardware capture rate (48 kHz or 16 kHz)
    std::uint32_t channels = 2;             // hardware channels (1 mono or 2 stereo)
    std::uint32_t param = kParamS16Stereo;  // sceAudioInOpen sample format
    std::uint32_t grain_frames = kGrainFrames;
};

// The device opens at 48 kHz or 16 kHz S16 mono or stereo. A request for one channel opens
// mono; two or more channels open stereo. A rate the device does not accept uses the nearest
// supported rate and the converter resamples it to Eden's rate.
inline Plan PlanOpen(std::uint32_t requested_rate, std::uint32_t requested_channels) noexcept {
    const std::uint32_t rate =
        requested_rate != 0 && requested_rate < kRate16k + (kRate48k - kRate16k) / 2 ? kRate16k
                                                                                     : kRate48k;
    const bool mono = requested_channels == 1;
    return Plan{rate, mono ? 1u : 2u, mono ? kParamS16Mono : kParamS16Stereo, kGrainFrames};
}

struct Opened {
    std::int32_t handle = -1;
    Failure failure{};
    bool Ok() const noexcept {
        return handle >= 0;
    }
};

inline Opened OpenCapture(const Api& api, const Plan& plan) {
    if (api.open == nullptr) {
        return Opened{-1, Failure{"open", {}, -1}};
    }
    const std::int32_t handle = api.open(kSystemUserId, kTypeGeneral, 0, plan.grain_frames,
                                         plan.rate, plan.param);
    if (handle < 0) {
        return Opened{handle, Failure{"open", {}, handle}};
    }
    return Opened{handle, Failure{}};
}

// Convert S16 frames to the guest channel layout (AudioCore::Channels order: FrontLeft,
// FrontRight, Center, LFE, BackLeft, BackRight). Mono duplicates to front left and right;
// stereo downmixes to mono; an output with more channels keeps the input channels and pads the
// rest with silence.
inline std::vector<std::int16_t> ConvertChannels(std::span<const std::int16_t> input,
                                                 std::uint32_t input_channels,
                                                 std::uint32_t output_channels) {
    if (input_channels == 0 || output_channels == 0) {
        return {};
    }
    const std::size_t frames = input.size() / input_channels;
    std::vector<std::int16_t> output(frames * output_channels, 0);
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const std::int16_t* source = input.data() + frame * input_channels;
        std::int16_t* target = output.data() + frame * output_channels;
        if (output_channels == 1) {
            std::int32_t sum = 0;
            for (std::uint32_t channel = 0; channel < input_channels; ++channel) {
                sum += source[channel];
            }
            target[0] = static_cast<std::int16_t>(sum / static_cast<std::int32_t>(input_channels));
        } else if (input_channels == 1) {
            target[0] = source[0];
            target[1] = source[0];
        } else {
            const std::uint32_t copy = std::min(input_channels, output_channels);
            for (std::uint32_t channel = 0; channel < copy; ++channel) {
                target[channel] = source[channel];
            }
        }
    }
    return output;
}

// Streaming channel conversion and linear resampling from the hardware format to Eden's rate
// and channel count. Phase is kept as an exact rational across grains.
class Converter {
public:
    Converter(std::uint32_t input_rate, std::uint32_t input_channels, std::uint32_t output_rate,
              std::uint32_t output_channels)
        : in_rate{input_rate}, in_channels{input_channels}, out_rate{output_rate},
          out_channels{output_channels},
          valid{input_rate != 0 && input_channels != 0 && output_rate != 0 &&
                output_channels != 0} {}

    std::vector<std::int16_t> Process(std::span<const std::int16_t> input) {
        if (!valid) {
            return {};
        }
        const std::size_t frames = input.size() / in_channels;
        if (frames == 0) {
            return {};
        }
        const auto converted =
            ConvertChannels(input.first(frames * in_channels), in_channels, out_channels);
        pending_.insert(pending_.end(), converted.begin(), converted.end());
        pending_frames_ += frames;
        received_frames_ += frames;

        std::vector<std::int16_t> output;
        for (;;) {
            const std::uint64_t frame_index = pos_num_ / out_rate;
            const std::uint64_t fraction = pos_num_ % out_rate;
            const std::uint64_t needed = frame_index + (fraction == 0 ? 1 : 2);
            if (needed > received_frames_) {
                // Keep the un-emitted tail in pending_. pos_num_ advanced only for the frames
                // emitted above, so the next grain resumes at this same position.
                break;
            }
            const std::size_t offset =
                static_cast<std::size_t>(frame_index - base_index_) * out_channels;
            for (std::uint32_t channel = 0; channel < out_channels; ++channel) {
                const std::int64_t first = pending_[offset + channel];
                if (fraction == 0) {
                    output.push_back(static_cast<std::int16_t>(first));
                    continue;
                }
                const std::int64_t second = pending_[offset + out_channels + channel];
                const std::int64_t num =
                    (static_cast<std::int64_t>(out_rate) - static_cast<std::int64_t>(fraction)) *
                        first +
                    static_cast<std::int64_t>(fraction) * second;
                const std::int64_t den = out_rate;
                const std::int64_t rounded =
                    num >= 0 ? (num + den / 2) / den : (num - den / 2) / den;
                output.push_back(static_cast<std::int16_t>(rounded));
            }
            pos_num_ += in_rate;
        }

        const std::uint64_t next_index = pos_num_ / out_rate;
        const std::uint64_t drop =
            std::min<std::uint64_t>(next_index > base_index_ ? next_index - base_index_ : 0,
                                    pending_frames_);
        if (drop > 0) {
            pending_.erase(pending_.begin(),
                           pending_.begin() + static_cast<std::ptrdiff_t>(drop * out_channels));
            base_index_ += drop;
            pending_frames_ -= drop;
        }
        if (pending_frames_ == 0) {
            base_index_ = received_frames_;
        }
        return output;
    }

private:
    std::uint32_t in_rate;
    std::uint32_t in_channels;
    std::uint32_t out_rate;
    std::uint32_t out_channels;
    bool valid;
    std::vector<std::int16_t> pending_;
    std::uint64_t pending_frames_ = 0;
    std::uint64_t base_index_ = 0;
    std::uint64_t received_frames_ = 0;
    std::uint64_t pos_num_ = 0;
};

} // namespace Eden::AudioIn
