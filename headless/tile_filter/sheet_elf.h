// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sheet_policy.h"
#include "../update_check/self_update_sha256.h"

#include <cstdio>
#include <string>

namespace Eden::TileFilter {

// Computes the SHA-256 of the running ELF into a 64-character hex string.
inline bool ElfHashFile(const char* path, std::string& hex_out) {
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        return false;
    }
    self_update_sha256 hash;
    self_update_sha256_start(&hash);
    unsigned char buffer[4096];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        self_update_sha256_add(&hash, buffer, count);
    }
    const bool read_ok = std::ferror(file) == 0;
    std::fclose(file);
    if (!read_ok) {
        return false;
    }
    unsigned char digest[32];
    char text[65];
    self_update_sha256_finish(&hash, digest);
    self_update_sha256_hex(digest, text);
    hex_out = text;
    return true;
}

} // namespace Eden::TileFilter
