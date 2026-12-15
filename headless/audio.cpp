// SPDX-License-Identifier: GPL-3.0-or-later
#include "devices.h"
#include "preferences.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include "audio_core/sink/null_sink.h"
#include "common/logging.h"
#include "native_audio.hpp"
#include "audio_in_capture.h"
#include "audio_out_init.h"

extern "C" {
int sceKernelLoadStartModule(const char* name, std::size_t argc, const void* argv, unsigned flags,
                             void* option, void* result);
int sceKernelDlsym(int handle, const char* symbol, void** address);
}

namespace Eden {
using namespace AudioCore::Sink;
using namespace ps5::native_audio;

namespace {
namespace audio_in = ps5::audio_in;

bool MicCaptureEnabled() {
    static const bool enabled = [] {
        const bool on = audio_in::CaptureEnabled(std::getenv("EDEN_PS5_MIC"));
        if (!on) LOG_INFO(Audio_Sink, "EDEN_PS5_MIC=0 keeps the null input stream");
        return on;
    }();
    return enabled;
}

int LoadAudioInModule(const char* path) {
    int result = 0;
    return sceKernelLoadStartModule(path, 0, nullptr, 0, nullptr, &result);
}

const audio_in::Api* ResolveAudioIn() {
    static const std::optional<audio_in::Api> api = [] -> std::optional<audio_in::Api> {
        audio_in::Api resolved{};
        audio_in::Failure failure{};
        const audio_in::Loader loader{LoadAudioInModule, sceKernelDlsym};
        if (audio_in::Resolve(loader, resolved, failure)) return resolved;
        LOG_WARNING(Audio_Sink, "EDEN_PS5_MIC fallback step={} rc={}", failure.step, failure.code);
        return std::nullopt;
    }();
    return api ? &*api : nullptr;
}

class AudioInStream final : public SinkStream {
public:
    static std::unique_ptr<AudioInStream> Open(Core::System& system, const audio_in::Api& api,
                                               u32 channels) {
        int handle = -1;
        audio_in::Failure failure{};
        if (!audio_in::OpenCapture(api, handle, failure)) {
            LOG_WARNING(Audio_Sink, "EDEN_PS5_MIC fallback step={} rc={}", failure.step, failure.code);
            return nullptr;
        }
        try {
            LOG_INFO(Audio_Sink, "EDEN_PS5_MIC open rate={} grain={} handle={}", audio_in::kRate,
                     audio_in::kGrainFrames, handle);
            return std::unique_ptr<AudioInStream>{new AudioInStream(system, api, channels, handle)};
        } catch (...) {
            api.close(handle);
            LOG_WARNING(Audio_Sink, "EDEN_PS5_MIC fallback step=thread rc=0");
            return nullptr;
        }
    }
    ~AudioInStream() override { Finalize(); }
    bool IsReady() const override { return handle >= 0 && !failed; }
    void Start(bool = false) override {
        std::scoped_lock lock(mutex);
        if (IsReady()) { paused = false; wake.notify_one(); }
    }
    void Stop() override { SignalPause(); }
    void Finalize() override {
        worker.request_stop();
        wake.notify_all();
        if (worker.joinable()) worker.join();
        if (handle >= 0) {
            const int rc = api.close(handle);
            LOG_INFO(Audio_Sink, "EDEN_PS5_MIC closed rc={}", rc);
            handle = -1;
        }
    }

private:
    AudioInStream(Core::System& system, const audio_in::Api& api_, u32 channels, int handle_)
        : SinkStream{system, StreamType::In}, api{api_}, handle{handle_} {
        system_channels = channels;
        device_channels = 2;
        worker = std::jthread([this](std::stop_token stop) { Run(stop); });
    }
    void Run(std::stop_token stop) {
        std::array<s16, audio_in::kGrainFrames> mono{};
        std::array<s16, audio_in::kGrainFrames * 2> stereo{};
        while (!stop.stop_requested()) {
            {
                std::unique_lock lock(mutex);
                if (!wake.wait(lock, stop, [this] { return !IsPaused(); })) return;
            }
            const int result = api.input(handle, mono.data());
            if (result < 0) {
                failed = true;
                LOG_ERROR(Audio_Sink, "EDEN_PS5_MIC input failed rc={}", result);
                return;
            }
            audio_in::MonoToStereo(mono, stereo);
            ProcessAudioIn(stereo, audio_in::kGrainFrames);
        }
    }

    audio_in::Api api;
    int handle;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::jthread worker;
};

SinkStreamPtr MakeInputStream(Core::System& system, u32 channels) {
    if (MicCaptureEnabled()) {
        if (const auto* api = ResolveAudioIn()) {
            if (auto stream = AudioInStream::Open(system, *api, channels)) return stream;
        }
    }
    return std::make_unique<NullSinkStreamImpl>(system, StreamType::In);
}
} // namespace

AudioStream::AudioStream(Core::System& system, u32 channels, const std::string& name_, StreamType type)
    : SinkStream{system, type} {
    if (type == StreamType::In || (channels != 1 && channels != 2 && channels != 6))
        throw std::invalid_argument("Unsupported AudioOut stream format");
    name = name_;
    system_channels = channels;
    device_channels = 2;
    SetRingSize(4);
    if (!AudioOutReady()) throw std::runtime_error("sceAudioOutInit failed");
    handle = sceAudioOutOpen(0xff, 0, 0, kAudioOutGrain, kAudioOutRate, kAudioOutStereoS16);
    if (handle < 0) throw std::runtime_error("sceAudioOutOpen failed");
    std::array<int, 8> volumes;
    volumes.fill(AudioVolume(PreferencesFor(session_title.load())));
    if (sceAudioOutSetVolume(handle, 3, volumes.data()) < 0) {
        sceAudioOutClose(handle);
        handle = -1;
        throw std::runtime_error("sceAudioOutSetVolume failed");
    }
    try {
        worker = std::jthread([this](std::stop_token stop) {
            std::array<s16, kAudioOutGrain * 2> block{};
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) {
                if (!wake.wait(lock, stop, [this] { return !IsPaused(); })) break;
                ProcessAudioOutAndRender(block, kAudioOutGrain);
                // AudioOut paces complete 256-frame, 48 kHz stereo blocks.
                in_flight = true;
                lock.unlock();
                const int result = sceAudioOutOutput(handle, block.data());
                lock.lock();
                in_flight = false;
                wake.notify_all();
                if (result < 0) {
                    failed = true;
                    SignalPause();
                    LOG_ERROR(Audio_Sink, "PS5 AudioOut output failed");
                    break;
                }
                output_frames += kAudioOutGrain;
                for (std::size_t frame = 0; frame < kAudioOutGrain; ++frame)
                    nonzero_frames += block[frame * 2] != 0 || block[frame * 2 + 1] != 0;
            }
        });
    } catch (...) {
        sceAudioOutClose(handle);
        handle = -1;
        throw;
    }
}
AudioStream::~AudioStream() { Finalize(); }
void AudioStream::Start(bool) {
    std::scoped_lock lock(mutex);
    if (handle >= 0 && !failed) { paused = false; wake.notify_one(); }
}
void AudioStream::Stop() {
    SignalPause();
    std::unique_lock lock(mutex);
    wake.wait(lock, [this] { return !in_flight; });
}
void AudioStream::Finalize() {
    worker.request_stop();
    wake.notify_all();
    if (worker.joinable()) worker.join();
    std::scoped_lock lock(mutex);
    SignalPause();
    if (handle >= 0) {
        const int drain = sceAudioOutOutput(handle, nullptr);
        const int close = sceAudioOutClose(handle);
        LOG_INFO(Audio_Sink, "EDEN_AUDIO_PORT_CLOSED frames={} nonzero={} failed={} drain={} close={}",
                 output_frames, nonzero_frames, failed.load(), drain, close);
        handle = -1;
    }
}
void AudioStream::AppendBuffer(SinkBuffer& buffer, std::span<s16> samples) {
    std::scoped_lock lock(mutex); // Publish PCM and its descriptor before the consumer runs.
    if (buffer.frames == 0 || buffer.frames > 0x8000 || buffer.frames_played != 0 ||
        samples.size() != buffer.frames * system_channels)
        throw std::invalid_argument("Invalid PCM buffer dimensions");
    if (failed || handle < 0) throw std::runtime_error("AudioOut stream is unavailable");
    SinkStream::AppendBuffer(buffer, samples);
}
SinkStream* AudioSink::AcquireSinkStream(Core::System& system, u32 channels,
                                        const std::string& name, StreamType type) {
    system_channels = channels;
    SinkStreamPtr stream = type == StreamType::In ?
        MakeInputStream(system, channels) :
        SinkStreamPtr{std::make_unique<AudioStream>(system, channels, name, type)};
    stream->SetDeviceVolume(device_volume);
    stream->SetSystemVolume(system_volume);
    auto* result = stream.get();
    streams.push_back(std::move(stream));
    return result;
}
void AudioSink::CloseStream(SinkStream* stream) {
    std::erase_if(streams, [stream](const auto& item) { return item.get() == stream; });
}
void AudioSink::SetDeviceVolume(f32 value) {
    device_volume = std::clamp(value, 0.0f, 1.0f);
    for (auto& stream : streams) stream->SetDeviceVolume(device_volume);
}
void AudioSink::SetSystemVolume(f32 value) {
    system_volume = std::clamp(value, 0.0f, 1.0f);
    for (auto& stream : streams) stream->SetSystemVolume(system_volume);
}
}
