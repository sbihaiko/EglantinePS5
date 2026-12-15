// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_* switches of the download sources, read once at start, default off (switches.cpp).
#pragma once

namespace Eden::Remote {

// EDEN_CATALOG_SOURCES: reads the catalogs folder and accepts catalog:<id> sources.
bool CatalogSourcesEnabled();
// EDEN_REMOTE_HASH_CHECK: checks a downloaded file against its source's hash (sha256, crc32).
bool RemoteHashCheckEnabled();
// EDEN_SOURCE_EDITING: adding, editing, removing, testing and ordering sources in Settings > Downloads.
bool SourceEditingEnabled();

} // namespace Eden::Remote
