// SPDX-License-Identifier: GPL-3.0-or-later
// The catalog registry and adapters; see catalog.h.
#include "remote/catalog.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <sys/stat.h>
#include <utility>

namespace Eden::Remote {
namespace {

using Json = nlohmann::json;

struct Registry {
    std::string folder;
    std::vector<std::string> (*lister)(const std::string&) = nullptr;
    std::vector<CatalogManifest> manifests;
    std::vector<CatalogType> types;
    std::vector<RefusedCatalog> refused;
};

Registry& State() {
    static Registry* registry = new Registry;
    return *registry;
}

std::map<std::string, CatalogAdapter*>& Adapters() {
    static auto* adapters = new std::map<std::string, CatalogAdapter*>;
    return *adapters;
}

std::string Lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string TextOf(const Json& object, const char* key) {
    if (!object.is_object()) return {};
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string{};
}

bool IsDirectory(const std::string& path) {
    struct stat info {};
    return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool IsFile(const std::string& path) {
    struct stat info {};
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

std::string ReadText(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool IdAllowed(const std::string& id) {
    if (id.empty()) return false;
    for (const unsigned char c : id)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    return true;
}

bool SingleFileName(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (const char c : name)
        if (c == '/' || c == '\\' || c == '\0') return false;
    return true;
}

void SortSecrets(std::vector<std::string>* secrets) {
    std::sort(secrets->begin(), secrets->end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    secrets->erase(std::remove(secrets->begin(), secrets->end(), std::string{}), secrets->end());
}

std::string MaskText(std::string text, const std::vector<std::string>& secrets) {
    for (const std::string& secret : secrets) {
        if (secret.empty()) continue;
        for (std::size_t at = 0; (at = text.find(secret, at)) != std::string::npos; at += 3)
            text.replace(at, secret.size(), "***");
    }
    return text;
}

std::string HideUser(std::string url) {
    const auto scheme = url.find("://");
    if (scheme == std::string::npos) return url;
    const std::size_t start = scheme + 3;
    const auto at = url.find('@', start);
    const auto slash = url.find('/', start);
    if (at != std::string::npos && (slash == std::string::npos || at < slash))
        url.erase(start, at - start + 1);
    return url;
}

std::string SettingText(const Json& settings, const std::string& key) {
    if (!settings.is_object()) return {};
    const auto found = settings.find(key);
    if (found == settings.end() || found->is_null()) return {};
    if (found->is_string()) return found->get<std::string>();
    if (found->is_number() || found->is_boolean()) return found->dump();
    return {};
}

bool RequiredValuePresent(const Json& settings, const std::string& key) {
    if (!settings.is_object()) return false;
    const auto found = settings.find(key);
    if (found == settings.end() || found->is_null()) return false;
    if (found->is_string()) return !found->get<std::string>().empty();
    return true;
}

bool ValidateManifest(const std::string& folder_name, const std::string& folder, std::string* reason,
                      CatalogManifest* manifest) {
    const std::string path = folder + "/manifest.json";
    if (!IsFile(path)) {
        *reason = "manifest.json is missing";
        return false;
    }
    const Json json = Json::parse(ReadText(path), nullptr, false);
    if (json.is_discarded() || !json.is_object()) {
        *reason = "manifest.json is not valid JSON";
        return false;
    }
    const auto contract = json.find("contract");
    bool contract_ok = contract != json.end() && contract->is_number_integer();
    if (contract_ok) {
        if (contract->is_number_unsigned()) {
            const auto value = contract->get<std::uint64_t>();
            contract_ok = value == 1;
        } else {
            contract_ok = contract->get<std::int64_t>() == 1;
        }
    }
    if (!contract_ok) {
        *reason = "contract version not supported";
        return false;
    }
    const std::string adapter = TextOf(json, "adapter");
    if (FindCatalogAdapter(adapter) == nullptr) {
        *reason = "adapter not supported in this version";
        return false;
    }
    const std::string id = TextOf(json, "id");
    if (!IdAllowed(id)) {
        *reason = "catalog id has a character that is not allowed";
        return false;
    }
    if (id != folder_name) {
        *reason = "catalog id does not match its folder name";
        return false;
    }
    const std::string entry = TextOf(json, "entry");
    if (adapter == "http") {
        if (entry.rfind("http://", 0) != 0 && entry.rfind("https://", 0) != 0) {
            *reason = "entry is not a URL";
            return false;
        }
    } else if (!SingleFileName(entry) || !IsFile(folder + "/" + entry)) {
        *reason = "entry file is missing";
        return false;
    }
    std::vector<CatalogSetting> settings;
    const auto settings_field = json.find("settings");
    if (settings_field != json.end()) {
        if (!settings_field->is_array()) {
            *reason = "settings is not a list";
            return false;
        }
        for (const Json& item : *settings_field) {
            if (!item.is_object()) {
                *reason = "a setting is not an object";
                return false;
            }
            const std::string key = TextOf(item, "key");
            if (key.empty()) {
                *reason = "a setting has no key";
                return false;
            }
            if (key == "type" || key == "name") {
                *reason = "settings key \"" + key + "\" is not allowed";
                return false;
            }
            const std::string type = TextOf(item, "type");
            SettingType setting_type = SettingType::text;
            if (type == "text") setting_type = SettingType::text;
            else if (type == "url") setting_type = SettingType::url;
            else if (type == "secret") setting_type = SettingType::secret;
            else if (type == "number") setting_type = SettingType::number;
            else if (type == "bool") setting_type = SettingType::boolean;
            else {
                *reason = "unknown settings type \"" + type + "\"";
                return false;
            }
            std::string label = TextOf(item, "label");
            if (label.empty()) label = key;
            bool required = false;
            if (const auto field = item.find("required"); field != item.end() && field->is_boolean())
                required = field->get<bool>();
            settings.push_back({key, label, setting_type, required});
        }
    }
    manifest->id = id;
    manifest->name = TextOf(json, "name");
    if (manifest->name.empty()) manifest->name = id;
    manifest->version = TextOf(json, "version");
    manifest->adapter = adapter;
    manifest->entry = entry;
    manifest->folder = folder;
    manifest->settings = std::move(settings);
    return true;
}

class CatalogSource final : public Source {
  public:
    CatalogSource(std::unique_ptr<Source> inner, CatalogManifest manifest, Json settings,
                  std::vector<std::string> secrets)
        : inner_(std::move(inner)), manifest_(std::move(manifest)), settings_(std::move(settings)),
          secrets_(std::move(secrets)) {
        SortSecrets(&secrets_);
    }

    std::string address() const override {
        for (const CatalogSetting& setting : manifest_.settings) {
            if (setting.type != SettingType::url) continue;
            const std::string value = SettingText(settings_, setting.key);
            if (value.empty()) continue;
            return Mask(HideUser(value));
        }
        return Mask(manifest_.name);
    }

    bool list(std::vector<SourceGame>* games, std::string* error, const Stopped& stopped) override {
        try {
            std::vector<SourceGame> found;
            std::string reason;
            if (inner_->list(&found, &reason, stopped)) {
                *games = std::move(found);
                return true;
            }
            if (error != nullptr) *error = Mask(reason.empty() ? std::string("The source failed") : reason);
            return false;
        } catch (const std::exception& problem) {
            if (error != nullptr) *error = Mask(std::string("The source failed: ") + problem.what());
            return false;
        } catch (...) {
            if (error != nullptr) *error = Mask("The source failed");
            return false;
        }
    }

    bool cover(const SourceGame& game, std::string* picture, const Stopped& stopped) override {
        try {
            return inner_->cover(game, picture, stopped);
        } catch (...) {
            return false;
        }
    }

    bool fetch(const SourceGame& game, const SourceFile& file, std::uint64_t offset, Receiver& receiver,
               std::string* error) override {
        try {
            std::string reason;
            const bool ok = inner_->fetch(game, file, offset, receiver, &reason);
            if (!ok && error != nullptr) *error = Mask(reason.empty() ? std::string("The source failed") : reason);
            return ok;
        } catch (const std::exception& problem) {
            if (error != nullptr) *error = Mask(std::string("The source failed: ") + problem.what());
            return false;
        } catch (...) {
            if (error != nullptr) *error = Mask("The source failed");
            return false;
        }
    }

  private:
    std::string Mask(std::string text) const { return MaskText(std::move(text), secrets_); }

    std::unique_ptr<Source> inner_;
    CatalogManifest manifest_;
    Json settings_;
    std::vector<std::string> secrets_; // longest first
};

} // namespace

const char* SettingTypeName(SettingType type) {
    switch (type) {
    case SettingType::text: return "text";
    case SettingType::url: return "url";
    case SettingType::secret: return "secret";
    case SettingType::number: return "number";
    case SettingType::boolean: return "bool";
    }
    return "text";
}

bool GameFileName(const std::string& name) {
    if (name.size() < 5 || name.size() > 240) return false;
    for (const unsigned char c : name)
        if (c < 32 || c == 127 || c == '/' || c == '\\') return false;
    const std::string extension = Lower(name.substr(name.size() - 4));
    return extension == ".nsp" || extension == ".xci" || extension == ".nup";
}

void RegisterCatalogAdapter(const std::string& name, CatalogAdapter* adapter) {
    if (adapter == nullptr) Adapters().erase(name);
    else Adapters()[name] = adapter;
}

CatalogAdapter* FindCatalogAdapter(const std::string& name) {
    const auto found = Adapters().find(name);
    return found == Adapters().end() ? nullptr : found->second;
}

void ReadCatalogs(const std::string& folder, std::vector<std::string> (*lister)(const std::string&)) {
    Registry& registry = State();
    registry.folder = folder;
    registry.lister = lister;
    registry.manifests.clear();
    registry.types.clear();
    registry.refused.clear();
    if (folder.empty() || lister == nullptr) return;
    std::vector<std::string> names = lister(folder);
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    for (const std::string& name : names) {
        if (name.empty() || name == "." || name == ".." || name.find('/') != std::string::npos) continue;
        const std::string dir = folder + "/" + name;
        if (!IsDirectory(dir)) continue;
        CatalogManifest manifest;
        std::string reason;
        if (!ValidateManifest(name, dir, &reason, &manifest)) {
            registry.refused.push_back({name, std::move(reason)});
            continue;
        }
        CatalogType type;
        type.type = "catalog:" + manifest.id;
        type.id = manifest.id;
        type.name = manifest.name;
        type.version = manifest.version;
        type.settings = manifest.settings;
        registry.types.push_back(std::move(type));
        registry.manifests.push_back(std::move(manifest));
    }
}

void RefreshCatalogs() {
    const Registry& registry = State();
    if (registry.lister != nullptr) ReadCatalogs(registry.folder, registry.lister);
}

const std::vector<CatalogType>& CatalogTypes() { return State().types; }
const std::vector<RefusedCatalog>& RefusedCatalogs() { return State().refused; }

std::unique_ptr<Source> MakeCatalogSource(const std::string& type, const Json& settings, std::string* error) {
    const auto fail = [&](const std::string& reason) -> std::unique_ptr<Source> {
        if (error != nullptr) *error = reason;
        return nullptr;
    };
    if (!type.starts_with("catalog:")) return fail("Unknown source type \"" + type + "\"");
    const std::string id = type.substr(8);
    const Registry& registry = State();
    const CatalogManifest* found = nullptr;
    for (const CatalogManifest& manifest : registry.manifests)
        if (manifest.id == id) {
            found = &manifest;
            break;
        }
    if (found == nullptr) {
        for (const RefusedCatalog& refused : registry.refused)
            if (refused.id == id) return fail(refused.reason);
        return fail("Catalog \"" + id + "\" is not installed");
    }
    const CatalogManifest manifest = *found;
    std::vector<std::string> secrets;
    for (const CatalogSetting& setting : manifest.settings) {
        if (setting.type != SettingType::secret) continue;
        const std::string value = SettingText(settings, setting.key);
        if (!value.empty()) secrets.push_back(value);
    }
    SortSecrets(&secrets);
    for (const CatalogSetting& setting : manifest.settings) {
        if (setting.required && !RequiredValuePresent(settings, setting.key))
            return fail(MaskText("Setting \"" + setting.key + "\" is required", secrets));
    }
    CatalogAdapter* adapter = FindCatalogAdapter(manifest.adapter);
    if (adapter == nullptr) return fail("adapter not supported in this version");
    std::string open_error;
    std::unique_ptr<Source> inner;
    try {
        inner = adapter->open(manifest, settings, &open_error);
    } catch (const std::exception& problem) {
        return fail(MaskText(std::string("The adapter failed: ") + problem.what(), secrets));
    } catch (...) {
        return fail(MaskText("The adapter failed", secrets));
    }
    if (!inner)
        return fail(MaskText(open_error.empty() ? std::string("The catalog adapter failed") : open_error, secrets));
    return std::make_unique<CatalogSource>(std::move(inner), manifest, settings, std::move(secrets));
}

} // namespace Eden::Remote
