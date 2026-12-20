// SPDX-License-Identifier: GPL-3.0-or-later
// The real IGDB transport and the app-wide background prefetch (EDEN_IGDB_FACTS, issue #220).
// The pure cache and worker code is in igdb_facts.h; this file links libcurl through
// remote/http.c, reads the Twitch client credential from config/igdb.txt and reports errors
// through Eden::Report. The credential and the OAuth token stay out of every log line.
#include "igdb_facts.h"

#include "diagnostics.h"
#include "remote/http.h"
#include "storage_paths.h"

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Eden::Igdb {
namespace {

constexpr std::size_t kMaxBody = 16u * 1024u * 1024u;

struct Transfer {
    std::string body;
    const Cancel* cancel = nullptr;
    bool overflow = false;
};

int OnData(void* user, const void* data, std::size_t size) {
    auto* transfer = static_cast<Transfer*>(user);
    if (transfer == nullptr) return 0;
    if (size > kMaxBody || transfer->body.size() > kMaxBody - size) {
        transfer->overflow = true;
        return 0;
    }
    transfer->body.append(static_cast<const char*>(data), size);
    return 1;
}

int OnStop(void* user) {
    const auto* transfer = static_cast<const Transfer*>(user);
    if (transfer == nullptr || transfer->cancel == nullptr || !*transfer->cancel) return 0;
    return (*transfer->cancel)->load(std::memory_order_relaxed) ? 1 : 0;
}

HttpResponse RealTransport(const HttpRequest& request) {
    if (request.cancel && request.cancel->load(std::memory_order_relaxed)) {
        HttpResponse response;
        response.stopped = true;
        response.error = "stopped";
        return response;
    }
    std::vector<std::string> header_lines;
    header_lines.reserve(request.headers.size());
    for (const auto& header : request.headers)
        header_lines.push_back(header.first + ": " + header.second);
    std::vector<const char*> header_pointers;
    header_pointers.reserve(header_lines.size());
    for (const std::string& line : header_lines) header_pointers.push_back(line.c_str());

    Transfer transfer;
    transfer.cancel = &request.cancel;
    remote_http_request native{};
    native.url = request.url.c_str();
    native.authorization = request.authorization.empty() ? nullptr : request.authorization.c_str();
    native.timeout_ms = request.timeout_ms;
    native.method = request.method.empty() ? nullptr : request.method.c_str();
    native.body = request.body.empty() ? nullptr : request.body.c_str();
    native.body_size = request.body.size();
    native.content_type = request.content_type.empty() ? nullptr : request.content_type.c_str();
    native.sink = OnData;
    native.stop = OnStop;
    native.user = &transfer;
    native.headers = header_pointers.empty() ? nullptr : header_pointers.data();
    native.header_count = header_pointers.size();
    native.https_only = 1;

    remote_http_result result{};
    const int run = remote_http_run(&native, &result);
    HttpResponse response;
    response.status = result.status;
    if (run == 0) {
        response.body = std::move(transfer.body);
    } else if (transfer.overflow) {
        response.error = "the IGDB answer is too large";
    } else if (result.stopped) {
        response.stopped = true;
        response.error = "stopped";
    } else if (result.error[0] != '\0') {
        response.error = result.error;
    } else {
        response.error = "the request failed";
    }
    return response;
}

std::mutex& RegistryMutex() {
    static std::mutex mutex;
    return mutex;
}

std::shared_ptr<Worker>& Registry() {
    static std::shared_ptr<Worker> worker;
    return worker;
}

} // namespace

void Prefetch(const std::vector<Job>& jobs) {
    if (!Enabled() || jobs.empty() || !Eden::FilesystemAccess()) return;
    const Credential credential = ReadCredentials(Eden::ConfigFile(kCredentialFile));
    if (credential.Empty()) return;
    std::shared_ptr<Worker> worker;
    {
        const std::lock_guard lock(RegistryMutex());
        std::shared_ptr<Worker>& current = Registry();
        if (!current) {
            current = std::make_shared<Worker>(credential, RealTransport,
                                               [](const std::string& line) {
                                                   Eden::Report("igdb", line.c_str());
                                               });
        }
        worker = current;
    }
    worker->Enqueue(jobs);
}

void Stop() {
    std::shared_ptr<Worker> worker;
    {
        const std::lock_guard lock(RegistryMutex());
        worker = std::move(Registry());
    }
    if (worker) worker->Stop();
}

} // namespace Eden::Igdb
