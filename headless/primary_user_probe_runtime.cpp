// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_PRIMARY_USER_PROBE console sampler (issue #205, spike 3 of spec #195).
//
// Every sample logs one EDEN_PRIMARY_USER_SAMPLE line with the timestamp in milliseconds from the
// probe start. The 250 ms poll runs behind the switch; sceUserServiceGetEvent is polled every
// 20 ms, each login or logout event logs EDEN_PRIMARY_USER_EVENT and takes an immediate sample.
// The debounce rule (primary_user_probe.h) logs EDEN_PRIMARY_USER_DEBOUNCE when a signal accepts
// a user or goes invalid/ambiguous. No existing log line or store format is touched.
#include "primary_user_probe_runtime.h"

#include "primary_user_probe.h"

#if defined(PS5_NATIVE)

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/logging.h"
#include "ps5_pad.hpp"

extern "C" {
struct LoginUserIdList {
    std::int32_t user_id[4];
};
struct UserServiceEvent {
    std::int32_t event_type;
    std::int32_t user_id;
};

std::int32_t sceUserServiceGetForegroundUser(std::int32_t* user_id);
std::int32_t sceUserServiceGetLoginUserIdList(LoginUserIdList* list);
std::int32_t sceUserServiceGetCurrentUserGroupIndex(std::int32_t* index);
std::int32_t sceUserServiceGetEvent(UserServiceEvent* event);
std::int32_t sceUserServiceGetRegisteredHomeUserIdList(std::int32_t* user_ids,
                                                       std::int32_t* count);
}
static_assert(sizeof(UserServiceEvent) == 8);

namespace Eden::PrimaryUserProbe {
namespace {

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

constexpr auto kEventPollInterval = std::chrono::milliseconds(20);
constexpr unsigned kEventsPerDrain = 16;

std::int64_t ElapsedMs(TimePoint start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

std::string ReadFileBytes(const std::string& path, std::size_t capacity) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return {};
    std::string bytes(capacity, '\0');
    file.read(bytes.data(), static_cast<std::streamsize>(capacity));
    const auto count = file.gcount();
    if (count <= 0)
        return {};
    bytes.resize(static_cast<std::size_t>(count));
    return bytes;
}

std::int32_t ReadUserCall(std::int32_t (*call)(std::int32_t*), std::uint32_t& rc) {
    std::int32_t value = -1;
    const std::int32_t result = call(&value);
    rc = static_cast<std::uint32_t>(result);
    return result == 0 ? value : -1;
}

}  // namespace

struct Probe::Impl {
    Impl() = default;
    ~Impl() {
        Stop();
    }

    void Start() {
        if (thread_.joinable())
            return;
        LOG_INFO(Input, "{}", FormatStart());
        thread_ = std::thread([this] { Run(); });
    }

    void Stop() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }

private:
    void FillSample(Sample& sample) {
        sample.home_group =
            ReadUserCall(sceUserServiceGetCurrentUserGroupIndex, sample.home_group_rc);

        std::int32_t file_group = -1;
        if (ParseCurrentGroupIndex(ReadFileBytes(kHomeListPath, kHomeGroupIndexOffset + 4),
                                   file_group))
            sample.home_file_group = file_group;

        const std::int32_t group = sample.home_group >= 0 ? sample.home_group : file_group;
        if (group >= 0) {
            const std::string group_path =
                std::string{kHomeGroupPrefix} + std::to_string(group);
            sample.home_users =
                ParseGroupUsers(ReadFileBytes(group_path, kHomeGroupBytes));
        }

        std::int32_t registered[kHomeGroupUserCount] = {};
        std::int32_t registered_count = static_cast<std::int32_t>(kHomeGroupUserCount);
        const std::int32_t registered_rc =
            sceUserServiceGetRegisteredHomeUserIdList(registered, &registered_count);
        sample.home_registered_rc = static_cast<std::uint32_t>(registered_rc);
        if (registered_rc == 0) {
            const std::int32_t count =
                registered_count < 0
                    ? 0
                    : (registered_count > static_cast<std::int32_t>(kHomeGroupUserCount)
                           ? static_cast<std::int32_t>(kHomeGroupUserCount)
                           : registered_count);
            for (std::int32_t i = 0; i < count; ++i)
                if (registered[i] >= 0)
                    sample.home_registered.push_back(registered[i]);
        }

        sample.foreground =
            ReadUserCall(sceUserServiceGetForegroundUser, sample.foreground_rc);
        sample.launcher = ReadUserCall(sceUserServiceGetInitialUser, sample.launcher_rc);

        LoginUserIdList logged_in{};
        for (std::int32_t& id : logged_in.user_id)
            id = -1;
        if (sceUserServiceGetLoginUserIdList(&logged_in) == 0) {
            for (const std::int32_t user : logged_in.user_id) {
                if (user < 0)
                    continue;
                if (scePadGetHandle(user, ps5::pad::kPortTypeStandard, 0) < 0)
                    continue;
                bool seen = false;
                for (const std::int32_t present : sample.controllers)
                    seen = seen || present == user;
                if (!seen)
                    sample.controllers.push_back(user);
            }
        }

        for (std::size_t slot = 0; slot < kOctetSlots; ++slot) {
            const std::string path =
                slot == 0 ? std::string{kOctetOwnerPath}
                          : std::string{kOctetOwnerPath} + "." + std::to_string(slot);
            sample.octet[slot] =
                ParseOctetOwner(ReadFileBytes(path, 32));
        }
        sample.event_rc = last_event_rc_;
    }

    void TakeSample(TimePoint start, bool event_trigger) {
        Sample sample;
        sample.t_ms = ElapsedMs(start);
        sample.event_trigger = event_trigger;
        FillSample(sample);
        LOG_INFO(Input, "{}", FormatSample(sample));
        const Readings readings = Read(sample);
        for (std::size_t i = 0; i < kSignalCount; ++i) {
            const Debouncer::Change change =
                debouncers_[i].Feed(readings.valid[i], readings.value[i]);
            if (change.accepted || change.invalid) {
                DebounceRecord record;
                record.t_ms = sample.t_ms;
                record.signal = static_cast<Signal>(i);
                record.accepted = change.accepted;
                record.user = change.user;
                record.agree = change.agree;
                LOG_INFO(Input, "{}", FormatDebounce(record));
            }
        }
    }

    void DrainEvents(TimePoint start) {
        for (unsigned i = 0; i < kEventsPerDrain && !stop_.load(); ++i) {
            UserServiceEvent raw{};
            const std::int32_t rc = sceUserServiceGetEvent(&raw);
            last_event_rc_ = static_cast<std::uint32_t>(rc);
            if (rc != 0)
                break;
            Event event;
            event.t_ms = ElapsedMs(start);
            event.type = raw.event_type;
            event.user = raw.user_id;
            LOG_INFO(Input, "{}", FormatEvent(event));
            // An event (login or logout) asks for an immediate resample.
            TakeSample(start, true);
        }
    }

    void Run() {
        const TimePoint start = Clock::now();
        TimePoint next_poll = start;
        TimePoint next_event_poll = start;
        for (;;) {
            if (stop_.load())
                break;
            const TimePoint now = Clock::now();
            if (now >= next_event_poll) {
                DrainEvents(start);
                next_event_poll = now + kEventPollInterval;
            }
            if (stop_.load())
                break;
            if (Clock::now() >= next_poll) {
                TakeSample(start, false);
                next_poll = Clock::now() + std::chrono::milliseconds(kPollMs);
            }
            const TimePoint target = next_poll < next_event_poll ? next_poll : next_event_poll;
            std::unique_lock lock(mutex_);
            wake_.wait_until(lock, target, [this] { return stop_.load(); });
        }
    }

    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::uint32_t last_event_rc_ = kSdkNotInitialized;
    std::array<Debouncer, kSignalCount> debouncers_{};
};

Probe::Probe() : impl_(std::make_unique<Impl>()) {}
Probe::~Probe() = default;

void Probe::Start() {
    if (impl_)
        impl_->Start();
}

void Probe::Stop() {
    if (impl_)
        impl_->Stop();
}

std::unique_ptr<Probe> Start() {
    auto probe = std::make_unique<Probe>();
    probe->Start();
    return probe;
}

}  // namespace Eden::PrimaryUserProbe

#else

namespace Eden::PrimaryUserProbe {

struct Probe::Impl {};

Probe::Probe() = default;
Probe::~Probe() = default;

void Probe::Start() {}

void Probe::Stop() {}

std::unique_ptr<Probe> Start() {
    return nullptr;
}

}  // namespace Eden::PrimaryUserProbe

#endif
