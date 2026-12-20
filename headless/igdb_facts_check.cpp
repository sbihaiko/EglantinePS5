// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the IGDB facts cache next to the cover (igdb_facts.h, #220): the cache format,
// missing fields, the Twitch client credential, a stubbed IGDB, and a game start that never waits
// on the network.
#include "igdb_facts.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

using Eden::Igdb::CachePath;
using Eden::Igdb::Credential;
using Eden::Igdb::Facts;
using Eden::Igdb::HttpRequest;
using Eden::Igdb::HttpResponse;
using Eden::Igdb::Job;
using Eden::Igdb::ReadFacts;
using Eden::Igdb::Transport;
using Eden::Igdb::WriteFacts;
namespace fs = std::filesystem;

constexpr const char* kId = "fake-client-id-7Q";
constexpr const char* kSecret = "fake-client-secret-9Z";
constexpr const char* kToken = "fake-access-token-3T";

int failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

bool ReadFile(const fs::path& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

bool WriteFile(const fs::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("eden-igdb-facts-check-" + std::to_string(static_cast<long long>(::getpid())));
        std::error_code error;
        fs::remove_all(path, error);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

struct Recorder {
    std::mutex mutex;
    std::vector<HttpRequest> requests;
    void Add(const HttpRequest& request) {
        const std::lock_guard lock(mutex);
        requests.push_back(request);
    }
    std::vector<HttpRequest> Snapshot() {
        const std::lock_guard lock(mutex);
        return requests;
    }
};

struct Logs {
    std::mutex mutex;
    std::vector<std::string> lines;
    Eden::Igdb::Log Sink() {
        return [this](const std::string& line) {
            const std::lock_guard lock(mutex);
            lines.push_back(line);
        };
    }
    std::vector<std::string> Snapshot() {
        const std::lock_guard lock(mutex);
        return lines;
    }
};

const std::string kTokenReply = std::string{"{\"access_token\":\""} + kToken +
                                "\",\"expires_in\":3600,\"token_type\":\"bearer\"}";

const std::string kFullGame =
    R"([{"name":"Test Game","first_release_date":1483228800,)"
    R"("involved_companies":[{"developer":true,"publisher":false,"company":{"name":"Dev Studio"}},)"
    R"({"developer":false,"publisher":true,"company":{"name":"Pub House"}}],)"
    R"("platforms":[{"name":"Nintendo Switch"},{"name":"PC"}],"cover":{"image_id":"co123"}}])";

const std::string kMissingFieldsGame =
    R"([{"name":"Missing Game","first_release_date":1577836800,)"
    R"("involved_companies":[{"developer":true,"company":{"name":""}},{"publisher":true,"company":{}}],)"
    R"("platforms":[{"name":""}],"cover":{"image_id":""}}])";

const std::string kMissingYearGame =
    R"([{"name":"No Year","involved_companies":[{"developer":true,"company":{"name":"Only Dev"}}]}])";

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

bool HasHeader(const HttpRequest& request, const std::string& name, const std::string& value) {
    for (const auto& [key, header_value] : request.headers)
        if (key == name && header_value == value) return true;
    return false;
}

void TestSwitchAndCredential(const TempDir& temp) {
    unsetenv(Eden::Igdb::kSwitch);
    const bool default_off = Eden::Igdb::Enabled();
    setenv(Eden::Igdb::kSwitch, "1", 1);
    const bool after_set = Eden::Igdb::Enabled();
    unsetenv(Eden::Igdb::kSwitch);
    Check(std::string{Eden::Igdb::kSwitch} == "EDEN_IGDB_FACTS",
          "the switch name is not EDEN_IGDB_FACTS");
    Check(!default_off, "EDEN_IGDB_FACTS is not off by default");
    Check(!after_set, "EDEN_IGDB_FACTS is not read once at start");
    Check(!Eden::Igdb::SwitchEnabled(nullptr) && !Eden::Igdb::SwitchEnabled("") &&
              !Eden::Igdb::SwitchEnabled("0"),
          "an unset, empty or zero switch turned the facts on");
    Check(Eden::Igdb::SwitchEnabled("1") && Eden::Igdb::SwitchEnabled("true") &&
              Eden::Igdb::SwitchEnabled("yes") && Eden::Igdb::SwitchEnabled("on"),
          "a truthy switch did not turn the facts on");

    const fs::path credential_path = temp.path / "igdb.txt";
    Check(WriteFile(credential_path,
                    "# Twitch client credential\nclient_id=fake-client-id-7Q\n"
                    "client_secret = fake-client-secret-9Z \nother=ignored\n"),
          "could not write the test credential file");
    const Credential credential = Eden::Igdb::ReadCredentials(credential_path.string());
    Check(credential.client_id == kId && credential.client_secret == kSecret &&
              !credential.Empty(),
          "the credential file did not give the client id and secret");
    Check(Eden::Igdb::ReadCredentials((temp.path / "missing.txt").string()).Empty(),
          "a missing credential file gave a credential");
}

void TestCacheFormatAndMissingFields(const TempDir& temp) {
    Check(CachePath("/data/eglantineps5/covers/1234abcd.tga") ==
              "/data/eglantineps5/covers/1234abcd.json",
          "the cache path is not next to the local game cover");
    Check(CachePath("/data/eglantineps5/covers/remote-romm-42.tga") ==
              "/data/eglantineps5/covers/remote-romm-42.json",
          "the cache path is not next to the remote game cover");
    Check(CachePath("/data/foo.bar/cover.tga") == "/data/foo.bar/cover.json",
          "a dot in a folder name changed the cache path");
    Check(CachePath("/data/eglantineps5/covers/cover") == "/data/eglantineps5/covers/cover.json",
          "a cover without an extension did not get a .json cache path");

    const auto recorder = std::make_shared<Recorder>();
    const Transport transport = [recorder](const HttpRequest& request) {
        recorder->Add(request);
        if (request.url == "https://id.twitch.tv/oauth2/token") return HttpResponse{200, kTokenReply, "", false};
        if (request.url == "https://api.igdb.com/v4/games") {
            if (Contains(request.body, "Missing Game")) return HttpResponse{200, kMissingFieldsGame, "", false};
            if (Contains(request.body, "No Year")) return HttpResponse{200, kMissingYearGame, "", false};
            return HttpResponse{200, kFullGame, "", false};
        }
        return HttpResponse{0, "", "unexpected request", false};
    };
    Logs logs;
    const Credential credential{kId, kSecret};
    Eden::Igdb::Worker worker(credential, transport, logs.Sink());
    const std::string cover = (temp.path / "1234abcd.tga").string();
    const std::string missing_cover = (temp.path / "missing.tga").string();
    const std::string no_year_cover = (temp.path / "noyear.tga").string();
    worker.Enqueue({{"Test Game", "", cover},
                    {"Missing Game", "", missing_cover},
                    {"No Year", "", no_year_cover}});
    worker.WaitIdle();
    worker.Stop();
    worker.Wait();

    std::string cache;
    Check(ReadFile(CachePath(cover), cache), "the fetch did not write the .json cache next to the cover");
    const std::string expected =
        "{\n"
        "  \"year\": 2017,\n"
        "  \"developer\": \"Dev Studio\",\n"
        "  \"publisher\": \"Pub House\",\n"
        "  \"platforms\": [\"Nintendo Switch\", \"PC\"],\n"
        "  \"portrait_cover\": \"https://images.igdb.com/igdb/image/upload/t_cover_big/co123.jpg\"\n"
        "}\n";
    Check(cache == expected, "the cache format is not the expected JSON object: " + cache);

    Facts facts;
    Check(ReadFacts(cover, &facts), "ReadFacts did not read the written cache");
    Check(facts.year == 2017 && facts.developer == "Dev Studio" && facts.publisher == "Pub House",
          "ReadFacts did not read year, developer and publisher");
    Check(facts.platforms == std::vector<std::string>{"Nintendo Switch", "PC"},
          "ReadFacts did not read the platforms");
    Check(facts.portrait_cover ==
              "https://images.igdb.com/igdb/image/upload/t_cover_big/co123.jpg",
          "ReadFacts did not read the portrait cover");

    std::string missing_cache;
    Check(ReadFile(CachePath(missing_cover), missing_cache),
          "the fetch did not write the cache for the game with missing fields");
    Check(missing_cache == "{\n  \"year\": 2020\n}\n",
          "the missing fields were not absent from the cache: " + missing_cache);
    Check(!Contains(missing_cache, "developer") && !Contains(missing_cache, "publisher") &&
              !Contains(missing_cache, "platforms") && !Contains(missing_cache, "portrait_cover") &&
              !Contains(missing_cache, "\"\""),
          "a missing field left a placeholder in the cache");
    Facts missing_facts;
    Check(ReadFacts(missing_cover, &missing_facts) && missing_facts.year == 2020 &&
              missing_facts.developer.empty() && missing_facts.publisher.empty() &&
              missing_facts.platforms.empty() && missing_facts.portrait_cover.empty(),
          "ReadFacts did not leave the missing fields absent");

    std::string no_year_cache;
    Check(ReadFile(CachePath(no_year_cover), no_year_cache),
          "the fetch did not write the cache for the game with no year");
    Check(no_year_cache == "{\n  \"developer\": \"Only Dev\"\n}\n",
          "the missing year was not absent from the cache: " + no_year_cache);
    Check(!Contains(no_year_cache, "year") && !Contains(no_year_cache, "N/A") &&
              !Contains(no_year_cache, "Unknown"),
          "a missing year left a placeholder in the cache");

    const auto requests = recorder->Snapshot();
    Check(requests.size() == 4,
          "the fetch did not make one token request and one IGDB request per game: " +
              std::to_string(requests.size()));
    if (requests.size() >= 2) {
        Check(requests[0].url == "https://id.twitch.tv/oauth2/token" &&
                  requests[0].method == "POST" &&
                  requests[0].content_type == "application/x-www-form-urlencoded",
              "the Twitch token request is not a form POST");
        Check(Contains(requests[0].body, "client_id=") &&
                  Contains(requests[0].body, "client_secret=") &&
                  Contains(requests[0].body, "grant_type=client_credentials"),
              "the Twitch token request body lacks the client credential");
        Check(!Contains(requests[0].url, kId) && !Contains(requests[0].url, kSecret) &&
                  !Contains(requests[0].url, kToken),
              "the client credential is in the Twitch token request URL");
        Check(requests[1].url == "https://api.igdb.com/v4/games" &&
                  requests[1].method == "POST" && requests[1].content_type == "text/plain",
              "the IGDB request is not a text POST");
        Check(requests[1].authorization == std::string{"Bearer "} + kToken,
              "the IGDB request does not carry the Twitch bearer token");
        Check(HasHeader(requests[1], "Client-ID", kId),
              "the IGDB request does not carry the Twitch Client-ID header");
        Check(Contains(requests[1].body, "search \"Test Game\";") &&
                  Contains(requests[1].body, "first_release_date") &&
                  Contains(requests[1].body, "involved_companies.company.name") &&
                  Contains(requests[1].body, "involved_companies.developer") &&
                  Contains(requests[1].body, "involved_companies.publisher") &&
                  Contains(requests[1].body, "platforms.name") &&
                  Contains(requests[1].body, "cover.image_id"),
              "the IGDB request does not ask for all the facts");
    }
    for (const HttpRequest& request : requests)
        Check(!Contains(request.url, kId) && !Contains(request.url, kSecret) &&
                  !Contains(request.url, kToken),
              "a credential is in a request URL");

    Check(!Contains(cache, kId) && !Contains(cache, kSecret) && !Contains(cache, kToken),
          "a credential was written to the cache");
    for (const std::string& line : logs.Snapshot())
        Check(!Contains(line, kId) && !Contains(line, kSecret) && !Contains(line, kToken),
              "a credential was written to a log line: " + line);

    // Escapes and absent fields in the cache itself.
    Facts special;
    special.year = 2024;
    special.developer = "A \"quoted\" \\ studio";
    special.platforms = {"Nintendo Switch 2", "PC"};
    const std::string special_cover = (temp.path / "special.tga").string();
    Check(WriteFacts(special_cover, special), "WriteFacts did not write the cache");
    Facts special_read;
    Check(ReadFacts(special_cover, &special_read) && special_read.year == 2024 &&
              special_read.developer == special.developer &&
              special_read.platforms == special.platforms &&
              special_read.publisher.empty() && special_read.portrait_cover.empty(),
          "the cache did not round-trip an escaped developer or absent fields");
    Facts invalid;
    Check(!Eden::Igdb::ParseFacts("not json", &invalid), "ParseFacts accepted invalid JSON");
    Check(!ReadFacts((temp.path / "absent.tga").string(), &invalid),
          "ReadFacts accepted a missing cache file");
}

void TestCredentialNeverLoggedOnError(const TempDir& temp) {
    const Credential credential{kId, kSecret};
    const std::string token_failure =
        std::string{"denied client_id="} + kId + " client_secret=" + kSecret;
    {
        Logs logs;
        const auto recorder = std::make_shared<Recorder>();
        const Transport transport = [recorder, &token_failure](const HttpRequest& request) {
            recorder->Add(request);
            if (request.url == "https://id.twitch.tv/oauth2/token")
                return HttpResponse{401, std::string{"{\"message\":\""} + kSecret + "\"}", token_failure, false};
            return HttpResponse{0, "", "unexpected request", false};
        };
        Eden::Igdb::Worker worker(credential, transport, logs.Sink());
        const std::string cover = (temp.path / "token-error.tga").string();
        worker.Enqueue({{"Token Error", "", cover}});
        worker.WaitIdle();
        worker.Stop();
        worker.Wait();
        Check(!fs::exists(CachePath(cover)), "a failed token request wrote a cache file");
        const auto lines = logs.Snapshot();
        Check(!lines.empty(), "a failed token request wrote no log line");
        for (const std::string& line : lines)
            Check(!Contains(line, kId) && !Contains(line, kSecret) && !Contains(line, kToken),
                  "a failed token request logged a credential: " + line);
    }
    {
        Logs logs;
        const auto recorder = std::make_shared<Recorder>();
        const Transport transport = [recorder](const HttpRequest& request) {
            recorder->Add(request);
            if (request.url == "https://id.twitch.tv/oauth2/token")
                return HttpResponse{200, kTokenReply, "", false};
            if (request.url == "https://api.igdb.com/v4/games") {
                const std::string error = std::string{"rejected token "} + kToken +
                                          " for client_id=" + kId + " secret=" + kSecret;
                return HttpResponse{500, std::string{"{\"message\":\""} + kSecret + "\"}", error, false};
            }
            return HttpResponse{0, "", "unexpected request", false};
        };
        Eden::Igdb::Worker worker(credential, transport, logs.Sink());
        const std::string cover = (temp.path / "api-error.tga").string();
        worker.Enqueue({{"API Error", "", cover}});
        worker.WaitIdle();
        worker.Stop();
        worker.Wait();
        Check(!fs::exists(CachePath(cover)), "a failed IGDB request wrote a cache file");
        const auto lines = logs.Snapshot();
        Check(!lines.empty(), "a failed IGDB request wrote no log line");
        for (const std::string& line : lines)
            Check(!Contains(line, kId) && !Contains(line, kSecret) && !Contains(line, kToken),
                  "a failed IGDB request logged a credential: " + line);
    }
}

void TestGameStartNeverWaitsOnNetwork(const TempDir& temp) {
    const Credential credential{kId, kSecret};
    const std::string cover = (temp.path / "loading.tga").string();
    Facts cached;
    cached.year = 2016;
    cached.developer = "Cached Dev";
    Check(WriteFacts(cover, cached), "could not write the cached facts for the loading screen");

    struct Gate {
        std::mutex mutex;
        std::condition_variable cv;
        bool entered = false;
        bool release = false;
    };
    const auto gate = std::make_shared<Gate>();
    const auto calls = std::make_shared<std::atomic<int>>(0);
    const Transport blocking = [gate, calls](const HttpRequest&) {
        calls->fetch_add(1);
        std::unique_lock lock(gate->mutex);
        gate->entered = true;
        gate->cv.notify_all();
        gate->cv.wait(lock, [&gate] { return gate->release; });
        return HttpResponse{200, kTokenReply, "", false};
    };
    Logs logs;
    Eden::Igdb::Worker worker(credential, blocking, logs.Sink());
    worker.Enqueue({{"Loading Game", "", cover}});
    bool entered = false;
    {
        std::unique_lock lock(gate->mutex);
        entered = gate->cv.wait_for(lock, std::chrono::seconds(2), [&gate] { return gate->entered; });
    }
    Check(entered, "the background fetch did not reach the network request");

    const auto read_start = std::chrono::steady_clock::now();
    Facts launch;
    const bool have = ReadFacts(cover, &launch);
    const auto read_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - read_start)
                             .count();
    Check(have && launch.year == 2016 && launch.developer == "Cached Dev",
          "the loading screen did not read the cached facts");
    Check(read_ms < 200, "the loading screen waited on the blocked network request");

    const auto stop_start = std::chrono::steady_clock::now();
    worker.Stop();
    const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - stop_start)
                             .count();
    Check(stop_ms < 200, "the game start stop waited on the blocked network request");

    {
        const std::lock_guard lock(gate->mutex);
        gate->release = true;
    }
    gate->cv.notify_all();
    worker.Wait();
    Check(calls->load() == 1, "the stopped fetch started another network request");
    Facts after;
    Check(ReadFacts(cover, &after) && after.year == 2016 && after.developer == "Cached Dev",
          "the stopped fetch overwrote the cache the loading screen reads");
}

} // namespace

int main() {
    TempDir temp;
    TestSwitchAndCredential(temp);
    TestCacheFormatAndMissingFields(temp);
    TestCredentialNeverLoggedOnError(temp);
    TestGameStartNeverWaitsOnNetwork(temp);
    if (failures != 0) {
        std::fprintf(stderr, "igdb facts check failed: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("igdb facts cache PASS");
    return 0;
}
