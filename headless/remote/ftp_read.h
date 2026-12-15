// SPDX-License-Identifier: GPL-3.0-or-later
// EglantinePS5 - The FTP read client of the catalog Lua host calls ftp.list and ftp.read (#168).
// Copyright (C) 2026 BlackBearReloaded
//
// Reads a folder's entries and a file's bytes from an FTP server (LIST, SIZE, REST and RETR over
// a passive connection). The console's own FTP server takes downloads (ftp.h); this client takes
// them from a source. Every wait asks the tick first, so a stop request ends a call within a second.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Eden::Remote {

// Asked before each wait: false stops the call, and the reason is left in the error text.
using FtpTick = std::function<bool(std::string* error)>;
// Takes the next bytes of a file: false stops the call, and the reason is left in the error text.
using FtpSink = std::function<bool(const void* data, std::size_t size, std::string* error)>;

struct FtpLogin {
    std::string user;
    std::string password;
};

struct FtpEntry {
    std::string name;
    std::uint64_t size = 0;
    bool dir = false;
};

// The entries of the folder an ftp:// URL names.
bool FtpListFolder(const std::string& url, const FtpLogin& login, const FtpTick& tick,
                   std::vector<FtpEntry>* entries, std::string* error);
// The bytes of the file an ftp:// URL names, from byte offset on.
bool FtpReadFile(const std::string& url, const FtpLogin& login, std::uint64_t offset, const FtpTick& tick,
                 const FtpSink& sink, std::string* error);

} // namespace Eden::Remote
