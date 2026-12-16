// SPDX-License-Identifier: GPL-3.0-or-later
// EglantinePS5 - The SMB client of the catalog Lua host calls smb.list and smb.read (#168).
// Copyright (C) 2026 BlackBearReloaded
//
// Reads a share's folder and a file's bytes from an SMB2 or SMB3 server with libsmb2
// (.deps/libsmb2-5.0.0, fetched by tools/deps.json). The types of ftp_read.h (the tick, the sink,
// the login and the entry) serve this client too. Every wait asks the tick first, so a stop request
// ends a call within a second.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "remote/ftp_read.h"

namespace Eden::Remote {

// The entries of the folder an smb://host[:port]/share/path URL names.
bool SmbListFolder(const std::string& url, const FtpLogin& login, const FtpTick& tick,
                   std::vector<FtpEntry>* entries, std::string* error);
// The bytes of the file an smb:// URL names, from byte offset on.
bool SmbReadFile(const std::string& url, const FtpLogin& login, std::uint64_t offset, const FtpTick& tick,
                 const FtpSink& sink, std::string* error);

} // namespace Eden::Remote
