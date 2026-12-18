// SPDX-License-Identifier: GPL-3.0-or-later
#include "remote/http_catalog/http_adapter.h"

#include "remote/catalog.h"
#include "remote/http.h"
#include "remote/lua/lua_adapter.h"
#include "remote/source.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Eden::Remote {
namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

constexpr std::size_t kMaxBody = 32u * 1024u * 1024u; // the lua adapter's memory limit

enum class Op : std::uint8_t { list, cover, fetch };

struct Call {
    Call(Op op_in, std::chrono::milliseconds limit_in, const Stopped* stopped_in)
        : op(op_in), started(Clock::now()), last_progress(started), limit(limit_in), stopped(stopped_in) {}

    Op op;
    Clock::time_point started;
    Clock::time_point last_progress; // fetch: the time limit counts from the last bytes
    std::chrono::milliseconds limit;
    const Stopped* stopped;
    bool timed_out = false;
    bool stopped_by_caller = false;
};

struct Reply {
    Call* call = nullptr;
    Receiver* receiver = nullptr; // fetch only: the answer's bytes go here
    std::uint64_t offset = 0;
    bool to_receiver = false;
    bool refused = false;
    bool too_large = false;
    std::string body;
};

bool Expired(const Call& call) {
    const Clock::time_point since = call.op == Op::fetch ? call.last_progress : call.started;
    return Clock::now() - since >= call.limit;
}

int OnBegin(void* user, int status, std::uint64_t) {
    Reply* reply = static_cast<Reply*>(user);
    if (reply->receiver == nullptr || status < 200 || status >= 300) return 1;
    reply->to_receiver = true;
    if (reply->receiver->begin(status == 200 && reply->offset > 0)) return 1;
    reply->refused = true;
    return 0;
}

int OnSink(void* user, const void* data, std::size_t size) {
    Reply* reply = static_cast<Reply*>(user);
    if (reply->to_receiver) {
        reply->call->last_progress = Clock::now();
        if (reply->receiver->take(data, size)) return 1;
        reply->refused = true;
        return 0;
    }
    if (size > kMaxBody || reply->body.size() > kMaxBody - size) {
        reply->too_large = true;
        return 0;
    }
    reply->body.append(static_cast<const char*>(data), size);
    return 1;
}

int OnStop(void* user) {
    Reply* reply = static_cast<Reply*>(user);
    Call& call = *reply->call;
    if (call.stopped != nullptr && *call.stopped && (*call.stopped)()) {
        call.stopped_by_caller = true;
        return 1;
    }
    if (Expired(call)) {
        call.timed_out = true;
        return 1;
    }
    return 0;
}

std::string Text(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
}

bool Flag(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_boolean() && found->get<bool>();
}

std::uint64_t Number(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end()) return 0;
    if (found->is_number_unsigned()) return found->get<std::uint64_t>();
    if (found->is_number_integer() && found->get<std::int64_t>() > 0)
        return static_cast<std::uint64_t>(found->get<std::int64_t>());
    return 0;
}

SourceFile ParseFile(const Json& item) {
    SourceFile file;
    file.id = Text(item, "id");
    file.name = Text(item, "name");
    file.size = Number(item, "size");
    const std::string kind = Text(item, "kind");
    if (kind == "update") file.kind = FileKind::update;
    else if (kind == "dlc") file.kind = FileKind::dlc;
    const auto hash = item.find("hash");
    if (hash != item.end() && hash->is_object()) {
        for (const auto& entry : hash->items()) {
            const HashAlgorithm algorithm = ParseHashAlgorithm(entry.key());
            if (file.hash_algorithm == HashAlgorithm::none && algorithm != HashAlgorithm::none &&
                entry.value().is_string()) {
                file.hash_algorithm = algorithm;
                file.hash = entry.value().get<std::string>();
            }
        }
    }
    return file;
}

SourceGame ParseGame(const Json& item) {
    SourceGame game;
    game.id = Text(item, "id");
    game.name = Text(item, "name");
    game.title_id = Text(item, "title_id");
    game.identified = Flag(item, "identified");
    game.cover = Text(item, "cover");
    const auto ids = item.find("ids");
    if (ids != item.end() && ids->is_object()) {
        for (const auto& entry : ids->items())
            if (entry.value().is_string()) game.ids[entry.key()] = entry.value().get<std::string>();
    }
    const auto files = item.find("files");
    if (files != item.end() && files->is_array()) {
        for (const Json& file : *files)
            if (file.is_object()) game.files.push_back(ParseFile(file));
    }
    return game;
}

std::string Escape(const std::string& text) {
    std::vector<char> out(text.size() * 3 + 1);
    return remote_http_escape(text.c_str(), out.data(), out.size()) == 0 ? std::string(out.data()) : std::string();
}

std::string ServiceDetail(const std::string& body) {
    const Json json = Json::parse(body, nullptr, false);
    if (json.is_discarded() || !json.is_object()) return {};
    const auto found = json.find("error");
    if (found == json.end() || !found->is_string()) return {};
    return ": " + found->get<std::string>().substr(0, 160);
}

class HttpSource final : public Source {
  public:
    HttpSource(std::string base, std::string authorization)
        : base_(std::move(base)), authorization_(std::move(authorization)) {}

    std::string address() const override { return base_; }

    bool list(std::vector<SourceGame>* games, std::string* error, const Stopped& stopped) override {
        Call call(Op::list, CurrentLuaCatalogLimits().list, &stopped);
        Reply reply;
        reply.call = &call;
        if (!Run(base_ + "/list", &reply, error)) return false;
        const Json json = Json::parse(reply.body, nullptr, false);
        if (json.is_discarded() || !json.is_array()) {
            *error = "list is not a JSON list";
            return false;
        }
        std::vector<SourceGame> found;
        for (const Json& item : json)
            if (item.is_object()) found.push_back(ParseGame(item));
        *games = std::move(found);
        return true;
    }

    bool cover(const SourceGame& game, std::string* picture, const Stopped& stopped) override {
        if (picture == nullptr) return false;
        Call call(Op::cover, CurrentLuaCatalogLimits().cover, &stopped);
        Reply reply;
        reply.call = &call;
        std::string error;
        if (!Run(base_ + "/cover?game=" + Escape(game.id), &reply, &error) || reply.body.empty()) return false;
        *picture = std::move(reply.body);
        return true;
    }

    bool fetch(const SourceGame& game, const SourceFile& file, std::uint64_t offset, Receiver& receiver,
               std::string* error) override {
        const Stopped stopped = [&receiver] { return receiver.stopped(); };
        Call call(Op::fetch, CurrentLuaCatalogLimits().fetch, &stopped);
        Reply reply;
        reply.call = &call;
        reply.receiver = &receiver;
        reply.offset = offset;
        return Run(base_ + "/fetch?game=" + Escape(game.id) + "&file=" + Escape(file.id), &reply, error);
    }

  private:
    bool Run(const std::string& url, Reply* reply, std::string* error) const {
        Call& call = *reply->call;
        remote_http_request request{};
        request.url = url.c_str();
        request.authorization = authorization_.empty() ? nullptr : authorization_.c_str();
        request.resume_from = reply->offset;
        request.raw = call.op == Op::fetch ? 1 : 0;
        request.timeout_ms = call.op == Op::fetch ? 0 : static_cast<long>(call.limit.count());
        request.begin = OnBegin;
        request.sink = OnSink;
        request.stop = OnStop;
        request.user = reply;
        remote_http_result result{};
        const int rc = remote_http_run(&request, &result);
        if (call.timed_out || (rc != 0 && Expired(call))) *error = "time limit";
        else if (call.stopped_by_caller) *error = "Stopped";
        else if (reply->refused) *error = reply->receiver->stopped() ? "Stopped" : "the download stopped";
        else if (reply->too_large) *error = "the answer is larger than the memory limit";
        else if (rc != 0) *error = result.error[0] != '\0' ? result.error : "the request failed";
        else if (result.status < 200 || result.status >= 300)
            *error = "the service answered status " + std::to_string(result.status) + ServiceDetail(reply->body);
        else return true;
        return false;
    }

    std::string base_;
    std::string authorization_;
};

class HttpCatalogAdapter final : public CatalogAdapter {
  public:
    std::unique_ptr<Source> open(const CatalogManifest& manifest, const nlohmann::json& settings,
                                 std::string* error) override {
        std::string base = manifest.entry;
        while (!base.empty() && base.back() == '/') base.pop_back();
        std::string authorization;
        const std::string user = Text(settings, "user");
        const std::string password = Text(settings, "password");
        if (!user.empty() || !password.empty()) {
            char value[512];
            if (remote_http_basic(user.c_str(), password.c_str(), value, sizeof value) != 0) {
                if (error != nullptr) *error = "the user or the password is too long";
                return nullptr;
            }
            authorization = value;
        }
        return std::make_unique<HttpSource>(std::move(base), std::move(authorization));
    }
};

HttpCatalogAdapter& Adapter() {
    static HttpCatalogAdapter adapter;
    return adapter;
}

} // namespace

void RegisterHttpCatalogAdapter() { RegisterCatalogAdapter("http", &Adapter()); }

} // namespace Eden::Remote
