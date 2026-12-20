// SPDX-License-Identifier: GPL-3.0-or-later
// Resident primary-user probe payload (spec #195, issue #228), started by Ariel exec. It samples the
// #205 candidate signals every 250 ms and logs each sample with its timestamp to
// /data/eglantineps5/primary-user-probe.log. It writes no other file and exits 0 on SIGTERM.
#include "../primary_user_probe.h"
#include "../primary_user_probe_payload.h"

#include <sys/sysctl.h>
#include <sys/user.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

extern "C" {
struct LoginUserIdList {
    std::int32_t user_id[4];
};
struct UserServiceEvent {
    std::int32_t event_type;
    std::int32_t user_id;
};

std::int32_t sceUserServiceGetForegroundUser(std::int32_t* user_id);
std::int32_t sceUserServiceGetInitialUser(std::int32_t* user_id);
std::int32_t sceUserServiceGetLoginUserIdList(LoginUserIdList* list);
std::int32_t sceUserServiceGetCurrentUserGroupIndex(std::int32_t* index);
std::int32_t sceUserServiceGetEvent(UserServiceEvent* event);
std::int32_t sceUserServiceGetRegisteredHomeUserIdList(std::int32_t* user_ids,
                                                       std::int32_t* count);
std::int32_t scePadGetHandle(std::int32_t user_id, std::int32_t port_type, std::int32_t index);
}

namespace {

using namespace Eden::PrimaryUserProbe;

using Clock = std::chrono::steady_clock;

constexpr auto kTick = std::chrono::milliseconds(5);
constexpr auto kEventInterval = std::chrono::milliseconds(20);
constexpr auto kPollInterval = std::chrono::milliseconds(kPollMs);
constexpr unsigned kEventsPerDrain = 16;
constexpr std::size_t kOctetOwnerBytes = 256;
// SCE_PAD_PORT_TYPE_STANDARD.
constexpr std::int32_t kPadPortTypeStandard = 0;
constexpr std::size_t kMinProcRecordBytes =
    std::max({offsetof(kinfo_proc, ki_structsize) + sizeof(kinfo_proc::ki_structsize),
              offsetof(kinfo_proc, ki_comm) + sizeof(kinfo_proc::ki_comm),
              offsetof(kinfo_proc, ki_pid) + sizeof(kinfo_proc::ki_pid),
              offsetof(kinfo_proc, ki_uid) + sizeof(kinfo_proc::ki_uid)});

volatile std::sig_atomic_t g_stop = 0;

void OnTerm(int) {
    g_stop = 1;
}

struct State {
    Clock::time_point start = Clock::now();
    std::ofstream log;
    std::array<Debouncer, kSignalCount> debouncers{};
    std::uint32_t last_event_rc = kSdkNotInitialized;
    bool shell_on = false;
};

std::int64_t ElapsedMs(const State& state) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - state.start)
        .count();
}

void Write(State& state, const std::string& line) {
    state.log << line << '\n';
    state.log.flush();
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

std::vector<std::int32_t> ReadLoginUsers(std::uint32_t& rc) {
    LoginUserIdList logged_in{};
    for (std::int32_t& id : logged_in.user_id)
        id = -1;
    const std::int32_t result = sceUserServiceGetLoginUserIdList(&logged_in);
    rc = static_cast<std::uint32_t>(result);
    std::vector<std::int32_t> users;
    if (result != 0)
        return users;
    for (const std::int32_t user : logged_in.user_id)
        if (user >= 0)
            users.push_back(user);
    return users;
}

ShellSample ReadShellProcess(std::int64_t t_ms) {
    ShellSample shell;
    shell.t_ms = t_ms;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    std::size_t bytes = 0;
    if (sysctl(mib, 4, nullptr, &bytes, nullptr, 0) != 0) {
        shell.rc = static_cast<std::uint32_t>(errno);
        return shell;
    }
    std::vector<char> buffer(bytes);
    if (sysctl(mib, 4, buffer.data(), &bytes, nullptr, 0) != 0) {
        shell.rc = static_cast<std::uint32_t>(errno);
        return shell;
    }
    std::size_t offset = 0;
    while (offset + kMinProcRecordBytes <= bytes) {
        const auto* process = reinterpret_cast<const kinfo_proc*>(buffer.data() + offset);
        if (!IsWalkableRecord(process->ki_structsize, offset, bytes, kMinProcRecordBytes))
            break;
        const std::string_view name{process->ki_comm,
                                    strnlen(process->ki_comm, sizeof(process->ki_comm))};
        if (IsShellProcess(name)) {
            shell.process = std::string{name};
            shell.pid = process->ki_pid;
            shell.user = static_cast<std::int32_t>(process->ki_uid);
            break;
        }
        offset += static_cast<std::size_t>(process->ki_structsize);
    }
    return shell;
}

void FillHomeSample(Sample& sample) {
    sample.home_group = ReadUserCall(sceUserServiceGetCurrentUserGroupIndex, sample.home_group_rc);

    std::int32_t file_group = -1;
    if (ParseCurrentGroupIndex(ReadFileBytes(kHomeListPath, kHomeGroupIndexOffset + 4),
                               file_group))
        sample.home_file_group = file_group;

    const std::int32_t group = sample.home_group >= 0 ? sample.home_group : file_group;
    if (group >= 0) {
        const std::string group_path = std::string{kHomeGroupPrefix} + std::to_string(group);
        sample.home_users = ParseGroupUsers(ReadFileBytes(group_path, kHomeGroupBytes));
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
}

void FillSample(Sample& sample, const std::vector<std::int32_t>& login_users) {
    FillHomeSample(sample);
    sample.foreground = ReadUserCall(sceUserServiceGetForegroundUser, sample.foreground_rc);
    sample.launcher = ReadUserCall(sceUserServiceGetInitialUser, sample.launcher_rc);

    for (const std::int32_t user : login_users)
        if (scePadGetHandle(user, kPadPortTypeStandard, 0) >= 0)
            sample.controllers.push_back(user);

    for (std::size_t slot = 0; slot < kOctetSlots; ++slot) {
        const std::string path = slot == 0 ? std::string{kOctetOwnerPath}
                                           : std::string{kOctetOwnerPath} + "." +
                                                 std::to_string(slot);
        sample.octet[slot] = ParseOctetOwner(ReadFileBytes(path, kOctetOwnerBytes));
    }
}

void TakeSample(State& state, bool event_trigger) {
    Sample sample;
    sample.t_ms = ElapsedMs(state);
    sample.event_trigger = event_trigger;
    sample.event_rc = state.last_event_rc;

    PayloadSample payload;
    payload.t_ms = sample.t_ms;
    const std::vector<std::int32_t> login_users = ReadLoginUsers(payload.login_rc);
    payload.login = login_users;

    FillSample(sample, login_users);
    Write(state, FormatSample(sample));
    Write(state, FormatPayloadSample(payload));
    if (state.shell_on)
        Write(state, FormatShellSample(ReadShellProcess(sample.t_ms)));

    const Readings readings = Read(sample);
    for (std::size_t i = 0; i < kSignalCount; ++i) {
        const Debouncer::Change change = state.debouncers[i].Feed(readings.valid[i],
                                                                  readings.value[i]);
        if (change.accepted || change.invalid) {
            DebounceRecord record;
            record.t_ms = sample.t_ms;
            record.signal = static_cast<Signal>(i);
            record.accepted = change.accepted;
            record.user = change.user;
            record.agree = change.agree;
            Write(state, FormatDebounce(record));
        }
    }
}

void DrainEvents(State& state) {
    for (unsigned i = 0; i < kEventsPerDrain && !g_stop; ++i) {
        UserServiceEvent raw{};
        const std::int32_t rc = sceUserServiceGetEvent(&raw);
        state.last_event_rc = static_cast<std::uint32_t>(rc);
        if (rc != 0)
            break;
        Event event;
        event.t_ms = ElapsedMs(state);
        event.type = raw.event_type;
        event.user = raw.user_id;
        Write(state, FormatEvent(event));
        TakeSample(state, true);
    }
}

}  // namespace

int main() {
    std::signal(SIGTERM, OnTerm);
    State state;
    state.shell_on = ReadSwitch(kShellSwitch);
    state.log.open(kPayloadLogPath, std::ios::app);
    if (!state.log)
        return 1;
    Write(state, FormatStart());

    Clock::time_point next_poll = state.start;
    Clock::time_point next_event = state.start;
    while (!g_stop) {
        if (Clock::now() >= next_event) {
            DrainEvents(state);
            next_event = Clock::now() + kEventInterval;
        }
        if (!g_stop && Clock::now() >= next_poll) {
            TakeSample(state, false);
            next_poll += kPollInterval;
            const Clock::time_point after = Clock::now();
            if (next_poll < after)
                next_poll = after;
        }
        std::this_thread::sleep_for(kTick);
    }
    Write(state, FormatStop(ElapsedMs(state)));
    return 0;
}
