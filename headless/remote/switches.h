// SPDX-License-Identifier: GPL-3.0-or-later
// EDEN_* switches of the download sources, read once at start, default off (switches.cpp).
#pragma once

namespace Eden::Remote {

// EDEN_CATALOG_SOURCES: reads the catalogs folder and accepts catalog:<id> sources.
bool CatalogSourcesEnabled();
// EDEN_REMOTE_HASH_CHECK: checks a downloaded file against its source's hash (sha256, crc32).
bool RemoteHashCheckEnabled();
// EDEN_QUEUE_PICKED_FILES: a queue item is the picked files of a game, not all of them.
bool QueuePickedFilesEnabled();
// EDEN_QUEUE_UPDATE_ALONE: an update file of an installed game is queued alone.
bool QueueUpdateAloneEnabled();
// EDEN_QUEUE_DEFAULT_SOURCE: an item without a source uses the first source with its title.
bool QueueDefaultSourceEnabled();
// EDEN_QUEUE_PAUSE_RESUME: an item can pause and resume, and the Paused state survives a restart.
bool QueuePauseResumeEnabled();
// EDEN_QUEUE_REORDER: a waiting item can move in the queue.
bool QueueReorderEnabled();
// EDEN_QUEUE_SOURCE_CHANGE: an item can change source and restart from byte 0.
bool QueueSourceChangeEnabled();
// EDEN_QUEUE_FINISHED: the Finished list keeps the last 50 finished items.
bool QueueFinishedEnabled();
// EDEN_QUEUE_SPACE_CHECK: the queue checks free space before it takes an item.
bool QueueSpaceCheckEnabled();
// EDEN_QUEUE_SOURCE_REMOVED: items of a removed source become Failed with "source removed".
bool QueueSourceRemovedEnabled();
// EDEN_SOURCE_EDITING: adding, editing, removing, testing and ordering sources in Settings > Downloads.
bool SourceEditingEnabled();
// EDEN_DOWNLOADS_SCREEN: the queue lives on the Downloads screen (tabs, pause, reorder), not in Settings > Downloads.
bool DownloadsScreenEnabled();
// EDEN_CATALOG_LUA_ADAPTER: registers the lua catalog adapter at start.
bool CatalogLuaAdapterEnabled();
// EDEN_CATALOG_HTTP_ADAPTER: registers the http catalog adapter at start.
bool CatalogHttpAdapterEnabled();
// EDEN_CATALOG_FTP_READ: the catalog Lua runtime offers ftp.list and ftp.read.
bool CatalogFtpReadEnabled();
// EDEN_CATALOG_SMB_READ: the catalog Lua runtime offers smb.list and smb.read.
bool CatalogSmbReadEnabled();
// EDEN_CATALOG_SMB_TRACE: smb.list and smb.read log each call and its result to stderr.
bool CatalogSmbTraceEnabled();

} // namespace Eden::Remote
