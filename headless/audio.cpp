// SPDX-License-Identifier: GPL-3.0-or-later
#include "devices.h"
#include "preferences.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <stdexcept>
#include "audio_core/sink/null_sink.h"
#include "common/logging.h"
#include "native_audio.hpp"
#include "audio_in_capture.h"
#include "audio_out_init.h"
#include "audio_stream_ready.h"
#include "audio_window.h"

extern "C" {
std::int32_t sceKernelLoadStartModule(const char*, std::size_t, const void*, std::uint32_t, void*,
                                      void*);
std::int32_t sceKernelDlsym(std::int32_t, const char*, void**);
}

namespace Eden {
using namespace AudioCore::Sink;
using namespace ps5::native_audio;

namespace {

// EDEN_PS5_SYSMIX_READY is read once per process, before the first output stream reports ready.
bool SysMixReadySwitch() {
    static const bool enabled =
        Eden::AudioOut::SwitchEnabled(std::getenv(Eden::AudioOut::kSwitch));
    return enabled;
}

// EDEN_PS5_MIC is read once per process, before the first input stream opens.
bool CaptureSwitch() {
    static const bool enabled = AudioIn::CaptureEnabled(std::getenv(AudioIn::kSwitch));
    return enabled;
}

// EDEN_AUDIO_WINDOW is read once per process, before the first AudioOut worker starts.
bool AudioWindowSwitch() {
    static const bool enabled = AudioWindow::SwitchEnabled(std::getenv(AudioWindow::kSwitch));
    return enabled;
}

// libSceAudioIn is loaded once per process. A load or symbol failure logs one line and every
// later input stream falls back to the null stream.
const AudioIn::Resolved& CaptureApi() {
    static const AudioIn::Resolved resolved = [] {
        auto value =
            AudioIn::Resolve({&sceKernelLoadStartModule, &sceKernelDlsym});
        if (!value.Ok())
            LOG_WARNING(Audio_Sink, "{}", AudioIn::FailureLine(value.failure));
        return value;
    }();
    return resolved;
}

// PS5 microphone capture through libSceAudioIn: one blocking grain read per worker pass, then
// channel conversion and resampling to Eden's 48 kHz guest format (audio_in_capture.h). An
// opened port logs EDEN_MIC_PORT_OPENED once and closes with EDEN_MIC_PORT_CLOSED once. On an
// input error the worker closes the port and marks the stream failed: Start() then keeps it
// silent until Finalize, like the null stream.
class AudioInStream final : public SinkStream {
public:
    AudioInStream(Core::System& system, u32 channels, const std::string& name_, StreamType type,
                  const AudioIn::Api& api_, std::int32_t handle_, const AudioIn::Plan& plan_)
        : SinkStream{system, type}, api{api_}, handle{handle_}, plan{plan_},
          converter{plan_.rate, plan_.channels, AudioCore::TargetSampleRate, channels} {
        name = name_;
        system_channels = channels;
        device_channels = channels;
        SetRingSize(4);
        worker = std::jthread([this](std::stop_token stop) {
            std::array<s16, AudioIn::kGrainFrames * 2> raw{};
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) {
                if (!wake.wait(lock, stop, [this] { return !IsPaused(); }))
                    break;
                in_flight = true;
                lock.unlock();
                const int result = api.input(handle.load(), raw.data());
                lock.lock();
                in_flight = false;
                wake.notify_all();
                if (result < 0) {
                    failed = true;
                    SignalPause();
                    LOG_ERROR(Audio_Sink, "PS5 AudioIn input failed rc={}", result);
                    ClosePort();
                    break;
                }
                if (result == 0 || IsPaused())
                    continue;
                const std::size_t frames =
                    std::min<std::size_t>(static_cast<std::size_t>(result), plan.grain_frames);
                auto converted = converter.Process(std::span<const s16>{
                    raw.data(), frames * static_cast<std::size_t>(plan.channels)});
                const std::size_t guest_channels = GetSystemChannels();
                const std::size_t out_frames = converted.size() / guest_channels;
                if (out_frames > 0) {
                    ProcessAudioIn(converted, out_frames);
                    captured_frames += out_frames;
                }
            }
        });
        LOG_INFO(Audio_Sink, "EDEN_MIC_PORT_OPENED rate={} channels={} guest_rate={} guest_channels={}",
                 plan.rate, plan.channels, AudioCore::TargetSampleRate, channels);
    }
    ~AudioInStream() override {
        Finalize();
    }
    bool IsReady() const override {
        return handle.load() >= 0 && !failed;
    }
    void Start(bool) override {
        std::scoped_lock lock(mutex);
        if (IsReady()) {
            paused = false;
            wake.notify_one();
        }
    }
    void Stop() override {
        SignalPause();
        std::unique_lock lock(mutex);
        wake.wait(lock, [this] { return !in_flight; });
    }
    void Finalize() override {
        worker.request_stop();
        wake.notify_all();
        if (worker.joinable())
            worker.join();
        ClosePort();
    }

private:
    // Closes an open port once, logging the same fields wherever the close happens.
    void ClosePort() {
        const int closed = handle.exchange(-1);
        if (closed >= 0) {
            const int result = api.close(closed);
            LOG_INFO(Audio_Sink, "EDEN_MIC_PORT_CLOSED frames={} failed={} close={}",
                     captured_frames, failed.load(), result);
        }
    }

    AudioIn::Api api{};
    std::atomic<std::int32_t> handle{-1};
    AudioIn::Plan plan{};
    AudioIn::Converter converter;
    bool in_flight = false;
    u64 captured_frames = 0;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::jthread worker;
};

SinkStreamPtr NullInputStream(Core::System& system, u32 channels, StreamType type) {
    auto stream = std::make_unique<NullSinkStreamImpl>(system, type);
    stream->SetSystemChannels(channels);
    return stream;
}

SinkStreamPtr AcquireInputStream(Core::System& system, u32 channels, const std::string& name) {
    const bool enabled = CaptureSwitch();
    if (!enabled)
        return NullInputStream(system, channels, StreamType::In);
    const auto& resolved = CaptureApi();
    if (!resolved.Ok())
        return NullInputStream(system, channels, StreamType::In);
    const auto plan = AudioIn::PlanOpen(AudioCore::TargetSampleRate, channels);
    const auto opened = AudioIn::OpenCapture(resolved.api, plan);
    if (!opened.Ok()) {
        LOG_WARNING(Audio_Sink, "{}", AudioIn::FailureLine(opened.failure));
        return NullInputStream(system, channels, StreamType::In);
    }
    try {
        return std::make_unique<AudioInStream>(system, channels, name, StreamType::In,
                                               resolved.api, opened.handle, plan);
    } catch (...) {
        resolved.api.close(opened.handle);
        LOG_WARNING(Audio_Sink, "{}",
                    AudioIn::FailureLine(AudioIn::Failure{AudioIn::kWorkerStep, {}, -1}));
        return NullInputStream(system, channels, StreamType::In);
    }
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
            const bool window_enabled = AudioWindowSwitch();
            AudioWindow::Window window = AudioWindow::Open(AudioWindow::MonotonicNs());
            const std::uint64_t late_gap_ns = AudioWindow::LateGapNs(kAudioOutGrain, kAudioOutRate);
            std::unique_lock lock(mutex);
            while (!stop.stop_requested()) {
                if (!wake.wait(lock, stop, [this] { return !IsPaused(); })) break;
                const bool queue_empty = GetQueueSize() == 0;
                ProcessAudioOutAndRender(block, kAudioOutGrain);
                // AudioOut paces complete 256-frame, 48 kHz stereo blocks.
                in_flight = true;
                lock.unlock();
                const std::uint64_t call_ns = window_enabled ? AudioWindow::MonotonicNs() : 0;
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
                std::size_t nonzero = 0;
                for (std::size_t frame = 0; frame < kAudioOutGrain; ++frame)
                    nonzero += block[frame * 2] != 0 || block[frame * 2 + 1] != 0;
                nonzero_frames += nonzero;
                if (window_enabled) {
                    AudioWindow::Record(window, call_ns, queue_empty, kAudioOutGrain - nonzero,
                                        late_gap_ns);
                    if (AudioWindow::Due(window, call_ns)) {
                        char line[256];
                        AudioWindow::Format(line, sizeof(line), window, call_ns);
                        std::fputs(line, stderr);
                        window = AudioWindow::Next(window, call_ns);
                    }
                }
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
bool AudioStream::IsReady() const {
    return Eden::AudioOut::StreamReady(SysMixReadySwitch(), handle, failed.load());
}
SinkStream* AudioSink::AcquireSinkStream(Core::System& system, u32 channels,
                                        const std::string& name, StreamType type) {
    system_channels = channels;
    SinkStreamPtr stream = type == StreamType::In ?
        AcquireInputStream(system, channels, name) :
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
