// SPDX-License-Identifier: GPL-3.0-or-later
// IGDB game facts next to the game's cover (EDEN_IGDB_FACTS, issue #220).
//
// The console only reads. tools/igdb-fetch.py runs on the Mac, takes the Twitch client
// credential from the macOS Keychain, asks IGDB for each game, and copies `<hash>.json` into the
// covers folder next to `<hash>.tga`. The console holds no credential and makes no IGDB request.
//
// The loading screen reads the cache file next to the game's cover (same folder and stem,
// `.tga` -> `.json`). A file that is missing, malformed, oversized or of another schema is not
// read. A field that is missing or of the wrong type stays empty, never a placeholder. The switch
// is read once at start and defaults off.
#pragma once
#include "env_file.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace Eden::Igdb {

inline constexpr const char* kSwitch = "EDEN_IGDB_FACTS";
inline constexpr const char* kSchema = "igdb-facts/1";
// The largest cache file the reader opens. tools/igdb-fetch.py keeps its files under this size.
inline constexpr std::size_t kMaxCacheBytes = 64u * 1024u;

// The fields of `<hash>.json` the loading screen shows. tools/igdb-fetch.py also writes source,
// igdb_id, cover, keyart, logo, icon and match_score; the reader does not need them.
struct Facts {
    std::string title;                  // IGDB name; empty: missing
    int year = 0;                       // 0: missing
    std::string developer;              // empty: missing
    std::string publisher;              // empty: missing
    std::vector<std::string> platforms; // empty: missing
};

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

inline std::string StringField(const Json& root, std::string_view key) {
    const Json* item = root.Find(key);
    return item != nullptr && item->IsString() ? item->string : std::string{};
}

} // namespace detail

// The cache path next to the game's cover: same folder and stem, `.json`.
inline std::string CachePath(const std::string& cover_path) {
    const std::size_t slash = cover_path.find_last_of('/');
    const std::size_t dot = cover_path.find_last_of('.');
    const std::size_t stem = slash == std::string::npos ? 0 : slash + 1;
    if (dot != std::string::npos && dot > stem)
        return cover_path.substr(0, dot) + ".json";
    return cover_path + ".json";
}

// The facts of one cache file's text. False when the text is not a JSON object of kSchema.
inline bool ParseFacts(const std::string& text, Facts* facts) {
    if (facts == nullptr) return false;
    detail::Json root;
    if (!detail::ParseJson(text, root) || !root.IsObject()) return false;
    if (detail::StringField(root, "schema") != kSchema) return false;
    Facts parsed;
    parsed.title = detail::StringField(root, "title");
    if (const detail::Json* year = root.Find("year");
        year != nullptr && year->IsInteger() && year->integer > 0 && year->integer <= 9999)
        parsed.year = static_cast<int>(year->integer);
    parsed.developer = detail::StringField(root, "developer");
    parsed.publisher = detail::StringField(root, "publisher");
    if (const detail::Json* list = root.Find("platforms"); list != nullptr && list->IsArray()) {
        for (const detail::Json& entry : list->children) {
            if (!entry.IsString() || entry.string.empty()) continue;
            if (std::find(parsed.platforms.begin(), parsed.platforms.end(), entry.string) ==
                parsed.platforms.end())
                parsed.platforms.push_back(entry.string);
        }
    }
    *facts = std::move(parsed);
    return true;
}

// The loading screen's read: the cache file next to cover_path only, never the network.
inline bool ReadFacts(const std::string& cover_path, Facts* facts) {
    if (facts == nullptr || cover_path.empty()) return false;
    const std::string path = CachePath(cover_path);
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
        static_cast<std::uint64_t>(info.st_size) > kMaxCacheBytes)
        return false;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::string text;
    text.resize(kMaxCacheBytes + 1);
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    const std::size_t got = static_cast<std::size_t>(file.gcount());
    if (got == 0 || got > kMaxCacheBytes) return false;
    text.resize(got);
    return ParseFacts(text, facts);
}

} // namespace Eden::Igdb
