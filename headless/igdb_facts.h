// SPDX-License-Identifier: GPL-3.0-or-later
// IGDB game facts next to the game's cover (EDEN_IGDB_FACTS, issue #220).
//
// A background fetch asks IGDB, with a Twitch client credential, for a game's year, developer,
// publisher, platforms and portrait cover. It writes the facts as a `.json` file next to the
// game's cover in the covers folder (same folder and stem, `.tga` -> `.json`). The loading screen
// reads only that cache: ReadFacts never touches the network, and a missing field is absent from
// the file, never a placeholder. The switch is read once at start and defaults off.
//
// The credential is kept in config/igdb.txt (`client_id=...` and `client_secret=...`, one per
// line). It is not read from env.txt, whose lines main prints. It is never written to a log line
// or to the cache; transport errors are scrubbed before they reach a log. The OAuth token lives
// only in memory.
//
// The pure cache, parse, fetch and background worker code is inline here so host checks can run
// it against a stubbed IGDB without libcurl. headless/igdb_facts.cpp adds the real HTTP transport
// and the app-wide Prefetch/Stop.
#pragma once
#include "env_file.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

namespace Eden::Igdb {

inline constexpr const char* kSwitch = "EDEN_IGDB_FACTS";
inline constexpr const char* kCredentialFile = "igdb.txt";

using Cancel = std::shared_ptr<std::atomic<bool>>;

struct Facts {
    int year = 0;                 // 0: missing
    std::string developer;        // empty: missing
    std::string publisher;        // empty: missing
    std::vector<std::string> platforms; // empty: missing
    std::string portrait_cover;   // IGDB portrait cover URL; empty: missing
};

struct Credential {
    std::string client_id;
    std::string client_secret;
    bool Empty() const noexcept { return client_id.empty() || client_secret.empty(); }
};

struct Job {
    std::string title;      // game name to search for
    std::string igdb_id;    // when known, search by IGDB id instead
    std::string cover_path; // the game's cover; the cache goes next to it
};

struct HttpRequest {
    std::string url;
    std::string method;
    std::string body;
    std::string content_type;
    std::string authorization; // full header value; empty when none
    std::vector<std::pair<std::string, std::string>> headers;
    long timeout_ms = 30000;
    Cancel cancel; // set: a transport may stop the transfer when it turns true
};

struct HttpResponse {
    int status = 0;
    std::string body;
    std::string error;
    bool stopped = false;
};

using Transport = std::function<HttpResponse(const HttpRequest&)>;
using Log = std::function<void(const std::string&)>;

// The switch uses env_file.h's spelling (set, non-empty and not "0").
inline bool SwitchEnabled(const char* value) noexcept { return Eden::EnvFile::Truthy(value); }

// Read once at app start; off when unset or empty.
inline bool Enabled() {
    static const bool enabled = SwitchEnabled(std::getenv(kSwitch));
    return enabled;
}

namespace detail {

struct Json {
    enum class Type { null_value, boolean, integer, real, string, array, object };
    Type type = Type::null_value;
    bool boolean = false;
    long long integer = 0;
    std::string string;
    // Array items, or object values with their keys in keys (same order). A vector of Json
    // alone is valid while Json is still incomplete; a pair<string, Json> is not for libstdc++.
    std::vector<std::string> keys;
    std::vector<Json> children;

    bool IsObject() const noexcept { return type == Type::object; }
    bool IsArray() const noexcept { return type == Type::array; }
    bool IsString() const noexcept { return type == Type::string; }
    bool IsBoolean() const noexcept { return type == Type::boolean; }
    bool IsInteger() const noexcept { return type == Type::integer; }
    const Json* Find(std::string_view key) const noexcept {
        if (type != Type::object) return nullptr;
        for (std::size_t i = 0; i < keys.size() && i < children.size(); ++i)
            if (keys[i] == key) return &children[i];
        return nullptr;
    }
};

class JsonParser {
  public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    bool Parse(Json& out) {
        if (!ParseValue(out, 0)) return false;
        SkipSpace();
        return pos_ == text_.size();
    }

  private:
    static constexpr int kMaxDepth = 64;

    void SkipSpace() noexcept {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
            ++pos_;
        }
    }

    static void AppendUtf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool Hex4(std::uint32_t& cp) noexcept {
        if (pos_ + 4 > text_.size()) return false;
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            cp <<= 4;
            if (c >= '0' && c <= '9') cp |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') cp |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') cp |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool ParseString(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c != '\\') {
                if (c < 0x20) return false;
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= text_.size()) return false;
            const char escape = text_[pos_++];
            switch (escape) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!Hex4(cp)) return false;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos_ + 2 > text_.size() || text_[pos_] != '\\' || text_[pos_ + 1] != 'u')
                        return false;
                    pos_ += 2;
                    std::uint32_t low = 0;
                    if (!Hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return false;
                }
                AppendUtf8(out, cp);
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool ParseNumber(Json& out) {
        const std::size_t start = pos_;
        if (text_[pos_] == '-') ++pos_;
        if (pos_ >= text_.size()) return false;
        if (text_[pos_] == '0') {
            ++pos_;
            if (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') return false;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }
        bool real = false;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            real = true;
            ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') return false;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            real = true;
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') return false;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        }
        if (real) {
            out.type = Json::Type::real;
            return true;
        }
        const std::string number = text_.substr(start, pos_ - start);
        char* end = nullptr;
        errno = 0;
        const long long value = std::strtoll(number.c_str(), &end, 10);
        if (errno == ERANGE || end == nullptr || *end != '\0') return false;
        out.type = Json::Type::integer;
        out.integer = value;
        return true;
    }

    bool ParseArray(Json& out, int depth) {
        ++pos_;
        out.type = Json::Type::array;
        out.keys.clear();
        out.children.clear();
        SkipSpace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            Json value;
            if (!ParseValue(value, depth + 1)) return false;
            out.children.push_back(std::move(value));
            SkipSpace();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
    }

    bool ParseObject(Json& out, int depth) {
        ++pos_;
        out.type = Json::Type::object;
        out.keys.clear();
        out.children.clear();
        SkipSpace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            SkipSpace();
            std::string key;
            if (!ParseString(key)) return false;
            SkipSpace();
            if (pos_ >= text_.size() || text_[pos_] != ':') return false;
            ++pos_;
            Json value;
            if (!ParseValue(value, depth + 1)) return false;
            out.keys.push_back(std::move(key));
            out.children.push_back(std::move(value));
            SkipSpace();
            if (pos_ >= text_.size()) return false;
            if (text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
    }

    bool ParseValue(Json& out, int depth) {
        if (depth > kMaxDepth) return false;
        SkipSpace();
        if (pos_ >= text_.size()) return false;
        const char c = text_[pos_];
        if (c == '{') return ParseObject(out, depth);
        if (c == '[') return ParseArray(out, depth);
        if (c == '"') {
            out.type = Json::Type::string;
            return ParseString(out.string);
        }
        if (c == 't' && text_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.type = Json::Type::boolean;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && text_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.type = Json::Type::boolean;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && text_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.type = Json::Type::null_value;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber(out);
        return false;
    }

    const std::string& text_;
    std::size_t pos_ = 0;
};

inline bool ParseJson(const std::string& text, Json& out) {
    JsonParser parser(text);
    return parser.Parse(out);
}

inline std::string Escape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 2);
    for (const unsigned char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buffer[7];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(c));
                out += buffer;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

inline std::string Trim(std::string_view text) {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r')) ++start;
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) --end;
    return std::string{text.substr(start, end - start)};
}

inline std::string UrlEncode(const std::string& text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

inline std::string Scrub(std::string text, const std::vector<std::string>& secrets) {
    std::vector<std::string> ordered;
    for (const std::string& secret : secrets)
        if (!secret.empty()) ordered.push_back(secret);
    std::sort(ordered.begin(), ordered.end(), [](const std::string& a, const std::string& b) {
        return a.size() > b.size();
    });
    for (const std::string& secret : ordered) {
        std::size_t at = 0;
        while ((at = text.find(secret, at)) != std::string::npos) {
            text.replace(at, secret.size(), "***");
            at += 3;
        }
    }
    return text;
}

inline std::string ApicalypseEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == '\r' || c == '\n' || c == '\t') {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

inline bool AllDigits(const std::string& text) {
    if (text.empty()) return false;
    for (const char c : text)
        if (c < '0' || c > '9') return false;
    return true;
}

// The UTC year of a Unix timestamp (Howard Hinnant's civil_from_days); 0 when absent.
inline int YearFromTimestamp(long long seconds) noexcept {
    if (seconds <= 0) return 0;
    const long long days = seconds / 86400;
    const long long z = days + 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long y = static_cast<long long>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    return static_cast<int>(y + (m <= 2));
}

inline std::string StatusSuffix(const HttpResponse& response) {
    std::string text;
    if (response.status != 0) text += " (HTTP " + std::to_string(response.status) + ")";
    if (!response.error.empty()) text += ": " + response.error;
    return text;
}

} // namespace detail

// The Twitch client credential in config/igdb.txt: `client_id=...` and `client_secret=...`, one per
// line. Absent parts stay empty; the file's contents are never logged.
inline Credential ReadCredentials(const std::string& path) {
    Credential credential;
    std::ifstream file(path);
    if (!file) return credential;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '#') continue;
        const std::size_t split = line.find('=');
        if (split == std::string::npos || split == 0) continue;
        const std::string name = detail::Trim(std::string_view{line}.substr(0, split));
        const std::string value = detail::Trim(std::string_view{line}.substr(split + 1));
        if (name == "client_id") credential.client_id = value;
        else if (name == "client_secret") credential.client_secret = value;
    }
    return credential;
}

// The cache path next to the game's cover: same folder and stem, `.json`.
inline std::string CachePath(const std::string& cover_path) {
    const std::size_t slash = cover_path.find_last_of('/');
    const std::size_t dot = cover_path.find_last_of('.');
    const std::size_t stem = slash == std::string::npos ? 0 : slash + 1;
    if (dot != std::string::npos && dot > stem)
        return cover_path.substr(0, dot) + ".json";
    return cover_path + ".json";
}

// The cache JSON: only the fields present, in a fixed order. An absent field is omitted.
inline std::string FormatFacts(const Facts& facts) {
    std::vector<std::string> lines;
    if (facts.year > 0)
        lines.push_back("  \"year\": " + std::to_string(facts.year));
    if (!facts.developer.empty())
        lines.push_back("  \"developer\": \"" + detail::Escape(facts.developer) + "\"");
    if (!facts.publisher.empty())
        lines.push_back("  \"publisher\": \"" + detail::Escape(facts.publisher) + "\"");
    if (!facts.platforms.empty()) {
        std::string list = "  \"platforms\": [";
        bool first = true;
        for (const std::string& platform : facts.platforms) {
            if (platform.empty()) continue;
            if (!first) list += ", ";
            list += "\"" + detail::Escape(platform) + "\"";
            first = false;
        }
        if (!first) lines.push_back(list + "]");
    }
    if (!facts.portrait_cover.empty())
        lines.push_back("  \"portrait_cover\": \"" + detail::Escape(facts.portrait_cover) + "\"");
    if (lines.empty()) return "{}\n";
    std::string out = "{\n";
    for (std::size_t i = 0; i < lines.size(); ++i) {
        out += lines[i];
        if (i + 1 < lines.size()) out += ",";
        out += "\n";
    }
    out += "}\n";
    return out;
}

inline bool ParseFacts(const std::string& text, Facts* facts) {
    if (facts == nullptr) return false;
    detail::Json root;
    if (!detail::ParseJson(text, root) || !root.IsObject()) return false;
    Facts parsed;
    if (const detail::Json* year = root.Find("year");
        year != nullptr && year->IsInteger() && year->integer > 0 && year->integer <= 9999)
        parsed.year = static_cast<int>(year->integer);
    if (const detail::Json* item = root.Find("developer");
        item != nullptr && item->IsString() && !item->string.empty())
        parsed.developer = item->string;
    if (const detail::Json* item = root.Find("publisher");
        item != nullptr && item->IsString() && !item->string.empty())
        parsed.publisher = item->string;
    if (const detail::Json* list = root.Find("platforms"); list != nullptr && list->IsArray()) {
        for (const detail::Json& entry : list->children) {
            if (!entry.IsString() || entry.string.empty()) continue;
            if (std::find(parsed.platforms.begin(), parsed.platforms.end(), entry.string) ==
                parsed.platforms.end())
                parsed.platforms.push_back(entry.string);
        }
    }
    if (const detail::Json* item = root.Find("portrait_cover");
        item != nullptr && item->IsString() && !item->string.empty())
        parsed.portrait_cover = item->string;
    *facts = std::move(parsed);
    return true;
}

// The loading screen's read: the cache file next to cover_path only, never the network.
inline bool ReadFacts(const std::string& cover_path, Facts* facts) {
    if (facts == nullptr) return false;
    std::ifstream file(CachePath(cover_path), std::ios::binary);
    if (!file) return false;
    std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (text.size() > (1u << 20)) return false;
    return ParseFacts(text, facts);
}

inline bool WriteFacts(const std::string& cover_path, const Facts& facts) {
    if (cover_path.empty()) return false;
    const std::string path = CachePath(cover_path);
    const std::string staged = path + ".tmp";
    const std::string text = FormatFacts(facts);
    {
        std::ofstream file(staged, std::ios::binary | std::ios::trunc);
        if (!file) return false;
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!file.good()) {
            file.close();
            (void)std::remove(staged.c_str());
            return false;
        }
    }
    if (std::rename(staged.c_str(), path.c_str()) != 0) {
        (void)std::remove(staged.c_str());
        return false;
    }
    return true;
}

struct TokenCache {
    std::string access_token; // memory only, never written to a log or the cache
    std::chrono::steady_clock::time_point expires_at{};
};

// One game's facts from IGDB into facts; the caller writes the cache. The OAuth token request
// sends the credential in its form body, never in the URL. Any transport error text is scrubbed
// of the client id, the client secret and the token before it reaches log or error.
inline bool FetchFacts(const Job& job, const Credential& credential, const Transport& transport,
                       const Log& log, TokenCache& token, Facts* facts, std::string* error = nullptr,
                       const Cancel& cancel = {}) {
    if (facts == nullptr || !transport) {
        if (error != nullptr) *error = "the IGDB fetch is not configured";
        return false;
    }
    const auto stopped = [&cancel] {
        return cancel && cancel->load(std::memory_order_relaxed);
    };
    std::vector<std::string> secrets;
    const auto refresh_secrets = [&secrets, &credential, &token] {
        secrets.clear();
        if (!credential.client_id.empty()) secrets.push_back(credential.client_id);
        if (!credential.client_secret.empty()) secrets.push_back(credential.client_secret);
        if (!token.access_token.empty()) secrets.push_back(token.access_token);
    };
    refresh_secrets();
    const auto fail = [&](const std::string& message) {
        const std::string scrubbed = detail::Scrub(message, secrets);
        if (error != nullptr) *error = scrubbed;
        if (!stopped() && log) {
            const std::string line = detail::Scrub("IGDB facts: " + message, secrets);
            log(line);
        }
        return false;
    };

    if (credential.Empty()) return fail("no Twitch client credential");
    if (stopped()) {
        if (error != nullptr) *error = "stopped";
        return false;
    }

    using Clock = std::chrono::steady_clock;
    if (token.access_token.empty() || Clock::now() >= token.expires_at) {
        HttpRequest request;
        request.url = "https://id.twitch.tv/oauth2/token";
        request.method = "POST";
        request.content_type = "application/x-www-form-urlencoded";
        request.body = "client_id=" + detail::UrlEncode(credential.client_id) +
                       "&client_secret=" + detail::UrlEncode(credential.client_secret) +
                       "&grant_type=client_credentials";
        request.timeout_ms = 30000;
        request.cancel = cancel;
        const HttpResponse response = transport(request);
        if (stopped()) {
            if (error != nullptr) *error = "stopped";
            return false;
        }
        if (response.status != 200)
            return fail("the Twitch token request failed" + detail::StatusSuffix(response));
        detail::Json root;
        if (!detail::ParseJson(response.body, root) || !root.IsObject())
            return fail("the Twitch token answer is not valid JSON");
        const detail::Json* access = root.Find("access_token");
        if (access == nullptr || !access->IsString() || access->string.empty())
            return fail("the Twitch token answer has no access_token");
        long long expires_in = 3600;
        if (const detail::Json* expiry = root.Find("expires_in");
            expiry != nullptr && expiry->IsInteger() && expiry->integer > 0)
            expires_in = expiry->integer;
        if (expires_in > 86400) expires_in = 86400;
        token.access_token = access->string;
        const long long lifetime = std::max<long long>(60, expires_in - 60);
        token.expires_at = Clock::now() + std::chrono::seconds(lifetime);
        refresh_secrets();
    }

    if (stopped()) {
        if (error != nullptr) *error = "stopped";
        return false;
    }
    std::string query;
    if (!job.igdb_id.empty() && detail::AllDigits(job.igdb_id)) {
        query = "where id = " + job.igdb_id + "; ";
    } else if (!job.title.empty()) {
        query = "search \"" + detail::ApicalypseEscape(job.title) + "\"; ";
    } else {
        return fail("the job has no title or IGDB id");
    }
    query += "fields name,first_release_date,involved_companies.company.name,"
             "involved_companies.developer,involved_companies.publisher,platforms.name,"
             "cover.image_id; limit 1;";
    HttpRequest request;
    request.url = "https://api.igdb.com/v4/games";
    request.method = "POST";
    request.content_type = "text/plain";
    request.authorization = "Bearer " + token.access_token;
    request.headers.emplace_back("Client-ID", credential.client_id);
    request.body = std::move(query);
    request.timeout_ms = 30000;
    request.cancel = cancel;
    const HttpResponse response = transport(request);
    if (stopped()) {
        if (error != nullptr) *error = "stopped";
        return false;
    }
    if (response.status != 200)
        return fail("the IGDB request failed" + detail::StatusSuffix(response));
    detail::Json root;
    if (!detail::ParseJson(response.body, root) || !root.IsArray())
        return fail("the IGDB answer is not a JSON array");
    if (root.children.empty() || !root.children.front().IsObject())
        return fail("IGDB found no game for " + (job.title.empty() ? job.igdb_id : job.title));

    const detail::Json& game = root.children.front();
    Facts result;
    if (const detail::Json* release = game.Find("first_release_date");
        release != nullptr && release->IsInteger())
        result.year = detail::YearFromTimestamp(release->integer);
    if (const detail::Json* companies = game.Find("involved_companies");
        companies != nullptr && companies->IsArray()) {
        for (const detail::Json& entry : companies->children) {
            if (!entry.IsObject()) continue;
            const detail::Json* company = entry.Find("company");
            const detail::Json* name = company != nullptr ? company->Find("name") : nullptr;
            if (name == nullptr || !name->IsString() || name->string.empty()) continue;
            const detail::Json* developer = entry.Find("developer");
            const detail::Json* publisher = entry.Find("publisher");
            if (result.developer.empty() && developer != nullptr && developer->IsBoolean() &&
                developer->boolean)
                result.developer = name->string;
            if (result.publisher.empty() && publisher != nullptr && publisher->IsBoolean() &&
                publisher->boolean)
                result.publisher = name->string;
        }
    }
    if (const detail::Json* platforms = game.Find("platforms");
        platforms != nullptr && platforms->IsArray()) {
        for (const detail::Json& entry : platforms->children) {
            if (!entry.IsObject()) continue;
            const detail::Json* name = entry.Find("name");
            if (name == nullptr || !name->IsString() || name->string.empty()) continue;
            if (std::find(result.platforms.begin(), result.platforms.end(), name->string) ==
                result.platforms.end())
                result.platforms.push_back(name->string);
        }
    }
    if (const detail::Json* cover = game.Find("cover"); cover != nullptr && cover->IsObject()) {
        const detail::Json* image = cover->Find("image_id");
        if (image != nullptr && image->IsString() && !image->string.empty())
            result.portrait_cover =
                "https://images.igdb.com/igdb/image/upload/t_cover_big/" + image->string + ".jpg";
    }
    *facts = std::move(result);
    if (error != nullptr) error->clear();
    return true;
}

// A background queue of facts fetches. Stop() never waits for the network; Wait() is for tests
// and orderly shutdown, never a game start. The destructor detaches a worker still in a request,
// so a request still blocked keeps the worker state alive without holding its owner.
class Worker {
  public:
    Worker(Credential credential, Transport transport, Log log = {})
        : state_(std::make_shared<State>()) {
        state_->credential = std::move(credential);
        state_->transport = std::move(transport);
        state_->log = std::move(log);
        thread_ = std::thread(Run, state_);
    }
    ~Worker() {
        Stop();
        if (thread_.joinable()) thread_.detach();
    }
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;

    void Enqueue(const std::vector<Job>& jobs) {
        {
            const std::lock_guard lock(state_->mutex);
            if (state_->stop) return;
            for (const Job& job : jobs) {
                if (job.cover_path.empty() || (job.title.empty() && job.igdb_id.empty())) continue;
                const std::string cache = CachePath(job.cover_path);
                if (state_->seen.contains(cache)) continue;
                state_->seen.insert(cache);
                state_->queue.push_back(job);
            }
        }
        state_->changed.notify_all();
    }

    // Signals a stop and returns at once. A transport aborts through HttpRequest::cancel when it
    // watches it; a response that arrives later is not fetched further and not written.
    void Stop() {
        state_->cancel->store(true, std::memory_order_relaxed);
        {
            const std::lock_guard lock(state_->mutex);
            state_->stop = true;
        }
        state_->changed.notify_all();
    }

    // Waits for the thread to end. Never call at a game start.
    void Wait() {
        if (thread_.joinable()) thread_.join();
    }

    // Waits for the queued jobs to finish unless Stop() was called first.
    void WaitIdle() {
        std::unique_lock lock(state_->mutex);
        state_->changed.wait(lock, [this] {
            return state_->stop || (state_->queue.empty() && !state_->busy);
        });
    }

  private:
    struct State {
        Credential credential;
        Transport transport;
        Log log;
        Cancel cancel = std::make_shared<std::atomic<bool>>(false);
        std::mutex mutex;
        std::condition_variable changed;
        std::deque<Job> queue;
        std::set<std::string> seen;
        TokenCache token;
        bool stop = false;
        bool busy = false;
    };

    static void Run(const std::shared_ptr<State>& state) {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(state->mutex);
                state->changed.wait(lock, [&state] { return state->stop || !state->queue.empty(); });
                if (state->stop) break;
                job = std::move(state->queue.front());
                state->queue.pop_front();
                state->busy = true;
            }
            Facts facts;
            std::string error;
            const bool ok = FetchFacts(job, state->credential, state->transport, state->log,
                                       state->token, &facts, &error, state->cancel);
            if (ok && !state->cancel->load(std::memory_order_relaxed))
                (void)WriteFacts(job.cover_path, facts);
            {
                const std::lock_guard lock(state->mutex);
                state->busy = false;
            }
            state->changed.notify_all();
        }
        {
            const std::lock_guard lock(state->mutex);
            state->busy = false;
        }
        state->changed.notify_all();
    }

    std::shared_ptr<State> state_;
    std::thread thread_;
};

// App-wide background prefetch (headless/igdb_facts.cpp). Prefetch does nothing unless
// EDEN_IGDB_FACTS is on and config/igdb.txt holds both parts. Stop returns without waiting.
void Prefetch(const std::vector<Job>& jobs);
void Stop();

} // namespace Eden::Igdb
