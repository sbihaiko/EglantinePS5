// SPDX-License-Identifier: GPL-3.0-or-later
// catalog-check: runs one lua catalog on the host against contract v1, through the catalog registry
// and the lua adapter the emulator uses. tools/catalog-check builds it and passes the arguments on.
#include "remote/catalog.h"
#include "remote/lua/lua_adapter.h"
#include "remote/source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

using namespace Eden::Remote;

namespace {

using Json = nlohmann::json;

std::vector<std::string> ListFolder(const std::string& folder) {
    std::vector<std::string> names;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(folder, error)) names.push_back(entry.path().filename().string());
    return names;
}

bool Never() { return false; }

bool IsPicture(const std::string& bytes) {
    const bool png = bytes.size() >= 8 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0;
    const bool jpeg = bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
                      static_cast<unsigned char>(bytes[1]) == 0xD8 && static_cast<unsigned char>(bytes[2]) == 0xFF;
    return png || jpeg;
}

// Replaces every secret value with *** in the text the tool prints.
class Masker {
  public:
    Masker() = default;
    explicit Masker(std::vector<std::string> secrets) : secrets_(std::move(secrets)) {
        std::sort(secrets_.begin(), secrets_.end(),
                  [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        secrets_.erase(std::remove(secrets_.begin(), secrets_.end(), std::string{}), secrets_.end());
    }

    std::string Mask(std::string text) const {
        for (const std::string& secret : secrets_) {
            for (std::size_t at = 0; (at = text.find(secret, at)) != std::string::npos; at += 3)
                text.replace(at, secret.size(), "***");
        }
        return text;
    }

  private:
    std::vector<std::string> secrets_;
};

void PrintLine(const Masker& masker, const std::string& text) {
    const std::string line = masker.Mask(text);
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

struct Results {
    explicit Results(const Masker& masker) : masker_(masker) {}

    void Pass(const char* operation, const std::string& note = {}) { Line(operation, "pass", note); }

    void Fail(const char* operation, const std::string& reason) {
        all_passed = false;
        Line(operation, "fail", reason);
    }

    bool all_passed = true;

  private:
    void Line(const char* operation, const char* status, const std::string& note) {
        std::string text = std::string(operation) + ": " + status;
        if (!note.empty()) text += " (" + note + ")";
        PrintLine(masker_, text);
    }

    const Masker& masker_;
};

std::string SettingText(const Json& settings, const std::string& key) {
    if (!settings.is_object()) return {};
    const auto found = settings.find(key);
    if (found == settings.end() || !found->is_string()) return {};
    return found->get<std::string>();
}

bool SecretKey(const CatalogType& type, const std::string& key) {
    for (const CatalogSetting& setting : type.settings)
        if (setting.key == key && setting.type == SettingType::secret) return true;
    return false;
}

std::vector<std::string> SecretsOf(const CatalogType& type, const Json& settings) {
    std::vector<std::string> secrets;
    for (const CatalogSetting& setting : type.settings) {
        if (setting.type != SettingType::secret) continue;
        const std::string value = SettingText(settings, setting.key);
        if (!value.empty()) secrets.push_back(value);
    }
    return secrets;
}

std::string GameProblem(const SourceGame& game, std::size_t index) {
    if (game.id.empty()) return "game " + std::to_string(index + 1) + " has no id";
    if (game.name.empty()) return "game " + game.id + " has no name";
    bool accepted = false;
    bool game_file = false;
    for (const SourceFile& file : game.files) {
        if (!GameFileName(file.name)) continue;
        accepted = true;
        if (file.kind == FileKind::game) game_file = true;
    }
    if (!accepted) return "game " + game.id + " has no file the emulator accepts";
    if (!game_file) return "game " + game.id + " has no game file the emulator accepts";
    return {};
}

bool FirstGameFile(const std::vector<SourceGame>& games, const SourceGame** game, const SourceFile** file) {
    for (const SourceGame& candidate : games)
        for (const SourceFile& candidate_file : candidate.files)
            if (candidate_file.kind == FileKind::game && GameFileName(candidate_file.name)) {
                *game = &candidate;
                *file = &candidate_file;
                return true;
            }
    return false;
}

// Keeps the bytes it receives and stops after stop_after of them (0: never stops). The last
// chunk can be kept only up to stop_after, so the stop falls in the middle of the file.
class Collector final : public Receiver {
  public:
    explicit Collector(std::size_t stop_after) : stop_after_(stop_after) {}

    bool begin(bool from_start) override {
        restarted = from_start;
        if (from_start) bytes.clear();
        return true;
    }

    bool take(const void* data, std::size_t size) override {
        if (stop_after_ != 0) {
            if (bytes.size() >= stop_after_) return false;
            const std::size_t room = stop_after_ - bytes.size();
            if (size >= room) {
                bytes.append(static_cast<const char*>(data), room);
                return false;
            }
        }
        bytes.append(static_cast<const char*>(data), size);
        return true;
    }

    bool stopped() override { return false; }

    std::string bytes;
    bool restarted = false;

  private:
    std::size_t stop_after_;
};

// Downloads the file whole, stops a second download in the middle, resumes it, and compares the
// result with the whole file. Returns the reason of a failure, or an empty string when it passes.
std::string FetchCheck(Source& source, const SourceGame& game, const SourceFile& file, const std::string& save_dir,
                       std::string* note) {
    std::string error;
    Collector whole(0);
    if (!source.fetch(game, file, 0, whole, &error)) return error.empty() ? "the fetch from byte 0 failed" : error;
    if (whole.bytes.empty()) return "the file is empty";
    if (file.size != 0 && whole.bytes.size() != file.size)
        return "the file has " + std::to_string(whole.bytes.size()) + " bytes, the catalog says " +
               std::to_string(file.size);

    std::string assembled = whole.bytes;
    const std::size_t half = whole.bytes.size() / 2;
    if (half > 0) {
        Collector first(half);
        std::string stop_error;
        source.fetch(game, file, 0, first, &stop_error);
        if (first.bytes.size() < half)
            return stop_error.empty() ? "the fetch ended before the middle of the file" : stop_error;

        const std::size_t resume_at = first.bytes.size();
        Collector rest(0);
        if (!source.fetch(game, file, resume_at, rest, &error))
            return error.empty() ? "the resumed fetch failed" : error;
        assembled = rest.restarted ? rest.bytes : first.bytes + rest.bytes;
        if (rest.restarted)
            *note = "the catalog restarted from byte 0 at offset " + std::to_string(resume_at);
    }
    if (assembled != whole.bytes) return "the bytes from the offset do not equal the same range of the full file";

    if (!save_dir.empty()) {
        std::error_code directory_error;
        fs::create_directories(save_dir, directory_error);
        const fs::path target = fs::path(save_dir) / file.name;
        std::ofstream out(target, std::ios::binary | std::ios::trunc);
        out.write(assembled.data(), static_cast<std::streamsize>(assembled.size()));
        out.close();
        if (!out) return "cannot write " + target.string();
    }
    return {};
}

int Usage() {
    std::fprintf(stderr, "usage: catalog-check <catalog folder> [--set key=value]... [--save-dir DIR]\n");
    return 2;
}

int Run(int argc, char** argv) {
    std::string folder_arg;
    Json settings = Json::object();
    std::string save_dir;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--set" && i + 1 < argc) {
            const std::string pair = argv[++i];
            const auto equals = pair.find('=');
            if (equals == std::string::npos || equals == 0) return Usage();
            settings[pair.substr(0, equals)] = pair.substr(equals + 1);
        } else if (arg == "--save-dir" && i + 1 < argc) {
            save_dir = argv[++i];
        } else if (!arg.empty() && arg[0] != '-' && folder_arg.empty()) {
            folder_arg = arg;
        } else {
            return Usage();
        }
    }
    if (folder_arg.empty()) return Usage();
    while (folder_arg.size() > 1 && folder_arg.back() == '/') folder_arg.pop_back();

    std::error_code path_error;
    fs::path folder = fs::absolute(folder_arg, path_error).lexically_normal();
    if (path_error) folder = fs::path(folder_arg).lexically_normal();
    std::string folder_text = folder.string();
    while (folder_text.size() > 1 && folder_text.back() == '/') folder_text.pop_back();
    folder = fs::path(folder_text);
    const std::string id = folder.filename().string();

    RegisterLuaCatalogAdapter();
    ReadCatalogs(folder.parent_path().string(), ListFolder);
    const Masker empty_masker;
    for (const RefusedCatalog& refused : RefusedCatalogs()) {
        if (refused.id != id) continue;
        PrintLine(empty_masker, "manifest: fail (" + refused.reason + ")");
        return 1;
    }
    const CatalogType* found = nullptr;
    for (const CatalogType& candidate : CatalogTypes())
        if (candidate.id == id) found = &candidate;
    if (found == nullptr) {
        PrintLine(empty_masker, "manifest: fail (no catalog in " + folder.string() + ")");
        return 1;
    }
    const CatalogType type = *found;
    const Masker masker(SecretsOf(type, settings));
    PrintLine(masker, "manifest: pass (" + type.name + ", version " + type.version + ")");
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        const std::string key = it.key();
        const std::string shown = SecretKey(type, key) ? "***" : it.value().get<std::string>();
        PrintLine(masker, "setting: " + key + "=" + shown);
    }

    Results results(masker);
    std::string error;
    std::unique_ptr<Source> source = MakeCatalogSource(type.type, settings, &error);
    if (!source) {
        results.Fail("adapter", error);
        results.Fail("list", error);
        results.Fail("cover", error);
        results.Fail("fetch", error);
        return 1;
    }

    std::vector<SourceGame> games;
    if (!source->list(&games, &error, Never)) {
        results.Fail("list", error);
        results.Fail("cover", "list failed");
        results.Fail("fetch", "list failed");
        return 1;
    }
    std::string problem;
    for (std::size_t i = 0; i < games.size() && problem.empty(); ++i) problem = GameProblem(games[i], i);
    if (!problem.empty()) {
        results.Fail("list", problem);
        results.Fail("cover", "list failed");
        results.Fail("fetch", "list failed");
        return 1;
    }
    results.Pass("list", std::to_string(games.size()) + (games.size() == 1 ? " game" : " games"));

    const SourceGame* with_cover = nullptr;
    for (const SourceGame& game : games)
        if (!game.cover.empty()) {
            with_cover = &game;
            break;
        }
    if (with_cover == nullptr) {
        results.Pass("cover", "no game has a cover");
    } else {
        std::string picture;
        if (!source->cover(*with_cover, &picture, Never)) results.Fail("cover", "no picture for game " + with_cover->id);
        else if (!IsPicture(picture)) results.Fail("cover", "game " + with_cover->id + " is not a PNG or JPEG");
        else results.Pass("cover");
    }

    const SourceGame* game = nullptr;
    const SourceFile* file = nullptr;
    if (!FirstGameFile(games, &game, &file)) {
        results.Fail("fetch", "no game file to fetch");
    } else {
        std::string note;
        const std::string reason = FetchCheck(*source, *game, *file, save_dir, &note);
        if (reason.empty()) results.Pass("fetch", note);
        else results.Fail("fetch", reason);
    }
    return results.all_passed ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) { return Run(argc, argv); }
