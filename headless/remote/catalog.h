// SPDX-License-Identifier: GPL-3.0-or-later
// Catalogs: /data/eglantineps5/catalogs/<id>/manifest.json, the source types they give Settings >
// Downloads and sources.json ("catalog:<id>"), and the adapter interface that turns a catalog and
// one source's settings into a Source. The registry validates every manifest, lists the valid
// catalogs as source types and the refused ones with their reasons (remote/catalog.cpp).
#pragma once

#include "remote/source.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Eden::Remote {

// A setting a catalog manifest declares; the source entry in sources.json gives its value.
enum class SettingType : std::uint8_t { text, url, secret, number, boolean };
// Its name as the manifest writes it ("text", "url", "secret", "number", "bool").
const char* SettingTypeName(SettingType type);

struct CatalogSetting {
    std::string key;
    std::string label;
    SettingType type = SettingType::text;
    bool required = false;
};

// A valid catalog as Settings > Downloads offers it and sources.json names it.
struct CatalogType {
    std::string type; // "catalog:<id>"
    std::string id;
    std::string name;
    std::string version;
    std::vector<CatalogSetting> settings;
};

// True when a file name is one the console accepts for a game file: an NSP, XCI or NUP with a
// plain name (no path separators or control characters, at most 240 characters).
bool GameFileName(const std::string& name);

// A catalog folder the registry refused, with why (English).
struct RefusedCatalog {
    std::string id; // its folder name
    std::string reason;
};

// A valid manifest as its adapter gets it.
struct CatalogManifest {
    std::string id;
    std::string name;
    std::string version;
    std::string adapter;
    std::string entry;  // the entry file's name in the catalog folder
    std::string folder; // the catalog folder's path on the console
    std::vector<CatalogSetting> settings;
};

// Turns a catalog and one source's entry in sources.json into a Source; nullptr with *error when
// it cannot (the error becomes the source's error, with secrets masked). Release 1 ships no
// adapter: the lua adapter comes with #163.
class CatalogAdapter {
  public:
    virtual ~CatalogAdapter() = default;
    virtual std::unique_ptr<Source> open(const CatalogManifest& manifest, const nlohmann::json& settings,
                                         std::string* error) = 0;
};

// Registers an adapter under its manifest "adapter" name ("lua"); nullptr removes it. Release 1
// accepts only "lua"; a manifest whose adapter has none is refused.
void RegisterCatalogAdapter(const std::string& name, CatalogAdapter* adapter);
CatalogAdapter* FindCatalogAdapter(const std::string& name);

// Reads every folder in `folder`: <folder>/<id>/manifest.json, using lister for its names.
void ReadCatalogs(const std::string& folder, std::vector<std::string> (*lister)(const std::string&));
// Reads the folder and lister last given to ReadCatalogs again (Settings > Downloads opens).
void RefreshCatalogs();
// The valid catalogs' source types, and the refused catalogs with their reasons, in folder order.
const std::vector<CatalogType>& CatalogTypes();
const std::vector<RefusedCatalog>& RefusedCatalogs();
// A source of a catalog:<id> type (backends.cpp); error when the catalog is refused or missing,
// a required setting has no value, or the adapter fails.
std::unique_ptr<Source> MakeCatalogSource(const std::string& type, const nlohmann::json& settings, std::string* error);

} // namespace Eden::Remote
