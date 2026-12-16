// SPDX-License-Identifier: GPL-3.0-or-later
// EglantinePS5 - The SMB client of the catalog Lua host calls; see smb_read.h.
// Copyright (C) 2026 BlackBearReloaded

#include "remote/smb_read.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <smb2/libsmb2.h>

namespace Eden::Remote {
namespace {

// The longest wait between two asks of the tick.
constexpr int kWaitMs = 1000;
constexpr std::uint32_t kChunk = 65536;
const std::string kScheme = "smb://";

using SmbContext = std::unique_ptr<smb2_context, void (*)(smb2_context*)>;

struct SmbUrl {
    std::string server;
    std::string share;
    std::string path;
    int port = 445;
};

bool ParsePort(const std::string& text, int* port) {
    if (text.empty() || text.size() > 5 || text.find_first_not_of("0123456789") != std::string::npos) return false;
    *port = std::stoi(text);
    return *port > 0 && *port <= 65535;
}

bool ParseUrl(const std::string& url, SmbUrl* target, std::string* error) {
    if (url.compare(0, kScheme.size(), kScheme) != 0) {
        *error = "the SMB URL must start with smb://";
        return false;
    }
    const std::size_t host_end = url.find('/', kScheme.size());
    target->server = url.substr(kScheme.size(),
                                host_end == std::string::npos ? std::string::npos : host_end - kScheme.size());
    const std::size_t colon = target->server.rfind(':');
    if (colon != std::string::npos) {
        if (!ParsePort(target->server.substr(colon + 1), &target->port)) {
            *error = "the SMB URL has no valid port";
            return false;
        }
        target->server.resize(colon);
    }
    if (target->server.empty()) {
        *error = "the SMB URL names no host";
        return false;
    }
    if (host_end == std::string::npos) {
        *error = "the SMB URL names no share";
        return false;
    }
    const std::size_t share_end = url.find('/', host_end + 1);
    target->share = url.substr(host_end + 1,
                               share_end == std::string::npos ? std::string::npos : share_end - host_end - 1);
    if (target->share.empty()) {
        *error = "the SMB URL names no share";
        return false;
    }
    target->path = share_end == std::string::npos ? std::string() : url.substr(share_end + 1);
    return true;
}

std::string ErrorText(smb2_context* smb2, const char* fallback) {
    const char* text = smb2 == nullptr ? nullptr : smb2_get_error(smb2);
    return text != nullptr && *text != '\0' ? text : fallback;
}

// The answer of one asynchronous libsmb2 call. The session holds no pointer past its own destruction.
struct Reply {
    bool done = false;
    int status = 0;
    void* data = nullptr;
};

void OnReply(smb2_context*, int status, void* data, void* cb_data) {
    auto* reply = static_cast<Reply*>(cb_data);
    reply->done = true;
    reply->status = status;
    reply->data = data;
}

// Runs libsmb2's event loop until the call answers. The tick is asked before each wait.
bool Pump(smb2_context* smb2, const Reply& reply, const FtpTick& tick, std::string* error) {
    while (!reply.done) {
        if (!tick(error)) return false;
        pollfd watch{};
        watch.fd = smb2_get_fd(smb2);
        watch.events = static_cast<short>(smb2_which_events(smb2));
        const int ready = poll(&watch, 1, kWaitMs);
        if (ready < 0 && errno != EINTR) {
            *error = "the SMB connection failed";
            return false;
        }
        if (ready > 0 && smb2_service(smb2, watch.revents) < 0) {
            *error = ErrorText(smb2, "the SMB connection failed");
            return false;
        }
    }
    return true;
}

// Waits for a call. A call that started and then failed leaves its reply in place for libsmb2's callbacks.
bool Wait(smb2_context* smb2, Reply* reply, const FtpTick& tick, std::string* error, const char* fallback) {
    if (!Pump(smb2, *reply, tick, error)) return false;
    if (reply->status < 0) {
        *error = ErrorText(smb2, fallback);
        return false;
    }
    return true;
}

// Connects and signs in to the share. The login is the one the call gives; an empty user is a guest.
bool Connect(smb2_context* smb2, const SmbUrl& target, const FtpLogin& login, const FtpTick& tick, Reply* reply,
             std::string* error) {
    smb2_set_user(smb2, login.user.c_str());
    smb2_set_password(smb2, login.password.c_str());
    smb2_set_port(smb2, target.port);
    *reply = Reply{};
    if (smb2_connect_share_async(smb2, target.server.c_str(), target.share.c_str(), login.user.c_str(), OnReply,
                                 reply) < 0) {
        *error = ErrorText(smb2, "the SMB share could not be reached");
        return false;
    }
    return Wait(smb2, reply, tick, error, "the SMB share refused the login");
}

} // namespace

bool SmbListFolder(const std::string& url, const FtpLogin& login, const FtpTick& tick,
                   std::vector<FtpEntry>* entries, std::string* error) {
    SmbUrl target;
    if (!ParseUrl(url, &target, error)) return false;
    Reply reply;
    SmbContext session(smb2_init_context(), smb2_destroy_context);
    if (!session) {
        *error = "the SMB client could not start";
        return false;
    }
    smb2_context* smb2 = session.get();
    if (!Connect(smb2, target, login, tick, &reply, error)) return false;
    reply = Reply{};
    if (smb2_opendir_async(smb2, target.path.c_str(), OnReply, &reply) < 0) {
        *error = ErrorText(smb2, "the SMB folder could not be opened");
        return false;
    }
    if (!Wait(smb2, &reply, tick, error, "the SMB folder could not be opened")) return false;
    auto* dir = static_cast<smb2dir*>(reply.data);
    while (const smb2dirent* item = smb2_readdir(smb2, dir)) {
        const std::string name = item->name;
        if (name == "." || name == "..") continue;
        FtpEntry entry;
        entry.name = name;
        entry.size = item->st.smb2_size;
        entry.dir = item->st.smb2_type == SMB2_TYPE_DIRECTORY;
        entries->push_back(entry);
    }
    smb2_closedir(smb2, dir);
    return true;
}

bool SmbReadFile(const std::string& url, const FtpLogin& login, std::uint64_t offset, const FtpTick& tick,
                 const FtpSink& sink, std::string* error) {
    SmbUrl target;
    if (!ParseUrl(url, &target, error)) return false;
    Reply reply;
    SmbContext session(smb2_init_context(), smb2_destroy_context);
    if (!session) {
        *error = "the SMB client could not start";
        return false;
    }
    smb2_context* smb2 = session.get();
    if (!Connect(smb2, target, login, tick, &reply, error)) return false;
    reply = Reply{};
    if (smb2_open_async(smb2, target.path.c_str(), O_RDONLY, OnReply, &reply) < 0) {
        *error = ErrorText(smb2, "the SMB file could not be opened");
        return false;
    }
    if (!Wait(smb2, &reply, tick, error, "the SMB file could not be opened")) return false;
    // The session frees this handle when it closes the connection. A synchronous close could wait on
    // a server that does not answer, past the call's time limit.
    smb2fh* file = static_cast<smb2fh*>(reply.data);
    const std::uint32_t max_read = smb2_get_max_read_size(smb2);
    const std::uint32_t chunk = max_read == 0 ? kChunk : std::min(max_read, kChunk);
    std::vector<std::uint8_t> buffer(chunk);
    std::uint64_t at = offset;
    for (;;) {
        reply = Reply{};
        if (smb2_pread_async(smb2, file, buffer.data(), chunk, at, OnReply, &reply) < 0) {
            *error = ErrorText(smb2, "the SMB file could not be read");
            return false;
        }
        if (!Wait(smb2, &reply, tick, error, "the SMB file could not be read")) return false;
        const int got = reply.status;
        if (got == 0) break;
        if (!sink(buffer.data(), static_cast<std::size_t>(got), error)) return false;
        at += static_cast<std::uint64_t>(got);
    }
    return true;
}

} // namespace Eden::Remote
