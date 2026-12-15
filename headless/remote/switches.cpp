// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_* switches of the download sources; see switches.h.
#include "remote/switches.h"

#include "../env_file.h"

#include <cstdlib>

namespace Eden::Remote {
namespace {

// Read once, at start: a game's env file cannot change them.
const bool kCatalogSources = Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_SOURCES"));
const bool kRemoteHashCheck = Eden::EnvFile::Truthy(std::getenv("EDEN_REMOTE_HASH_CHECK"));
const bool kSourceEditing = Eden::EnvFile::Truthy(std::getenv("EDEN_SOURCE_EDITING"));

} // namespace

bool CatalogSourcesEnabled() { return kCatalogSources; }
bool RemoteHashCheckEnabled() { return kRemoteHashCheck; }
bool SourceEditingEnabled() { return kSourceEditing; }

} // namespace Eden::Remote
