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
const bool kQueuePickedFiles = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_PICKED_FILES"));
const bool kQueueUpdateAlone = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_UPDATE_ALONE"));
const bool kQueueDefaultSource = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_DEFAULT_SOURCE"));
const bool kQueuePauseResume = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_PAUSE_RESUME"));
const bool kQueueReorder = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_REORDER"));
const bool kQueueSourceChange = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_SOURCE_CHANGE"));
const bool kQueueFinished = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_FINISHED"));
const bool kQueueSpaceCheck = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_SPACE_CHECK"));
const bool kQueueSourceRemoved = Eden::EnvFile::Truthy(std::getenv("EDEN_QUEUE_SOURCE_REMOVED"));
const bool kSourceEditing = Eden::EnvFile::Truthy(std::getenv("EDEN_SOURCE_EDITING"));
const bool kDownloadsScreen = Eden::EnvFile::Truthy(std::getenv("EDEN_DOWNLOADS_SCREEN"));
const bool kCatalogLuaAdapter = Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_LUA_ADAPTER"));
const bool kCatalogHttpAdapter = Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_HTTP_ADAPTER"));
const bool kCatalogFtpRead = Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_FTP_READ"));
const bool kCatalogSmbRead = Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_SMB_READ"));
const bool kCatalogSmbTrace = Eden::EnvFile::Truthy(std::getenv("EDEN_CATALOG_SMB_TRACE"));

} // namespace

bool CatalogSourcesEnabled() { return kCatalogSources; }
bool RemoteHashCheckEnabled() { return kRemoteHashCheck; }
bool QueuePickedFilesEnabled() { return kQueuePickedFiles; }
bool QueueUpdateAloneEnabled() { return kQueueUpdateAlone; }
bool QueueDefaultSourceEnabled() { return kQueueDefaultSource; }
bool QueuePauseResumeEnabled() { return kQueuePauseResume; }
bool QueueReorderEnabled() { return kQueueReorder; }
bool QueueSourceChangeEnabled() { return kQueueSourceChange; }
bool QueueFinishedEnabled() { return kQueueFinished; }
bool QueueSpaceCheckEnabled() { return kQueueSpaceCheck; }
bool QueueSourceRemovedEnabled() { return kQueueSourceRemoved; }
bool SourceEditingEnabled() { return kSourceEditing; }
bool DownloadsScreenEnabled() { return kDownloadsScreen; }
bool CatalogLuaAdapterEnabled() { return kCatalogLuaAdapter; }
bool CatalogHttpAdapterEnabled() { return kCatalogHttpAdapter; }
bool CatalogFtpReadEnabled() { return kCatalogFtpRead; }
bool CatalogSmbReadEnabled() { return kCatalogSmbRead; }
bool CatalogSmbTraceEnabled() { return kCatalogSmbTrace; }

} // namespace Eden::Remote
