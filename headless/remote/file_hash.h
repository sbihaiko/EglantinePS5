// SPDX-License-Identifier: GPL-3.0-or-later
// A downloadable file's hash (source.h), computed while its bytes go by; see file_hash.cpp.
#pragma once

#include "remote/source.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace Eden::Remote {

// sha256 (OpenSSL) and crc32 (IEEE 802.3) are checked; none, sha1 and md5 are size-only.
class FileHash {
  public:
    FileHash(HashAlgorithm algorithm, const std::string& expected);
    ~FileHash();
    FileHash(const FileHash&) = delete;
    FileHash& operator=(const FileHash&) = delete;

    // True when a hash is checked: sha256 or crc32 with a non-empty expected hash.
    bool active() const { return active_; }
    // The checked algorithm's name; empty when not active.
    const char* algorithm() const;
    // The expected hash, in lower case.
    const std::string& expected() const { return expected_; }
    // The file's bytes from `offset` on, in order. A gap leaves the hash wrong; bytes already
    // fed are not hashed again.
    void Feed(std::uint64_t offset, const void* data, std::size_t size);
    // The file comes again from its start.
    void Reset();
    // After the file's last byte: whether its hash is the expected one.
    bool Matches();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    HashAlgorithm algorithm_ = HashAlgorithm::none;
    bool active_ = false;
    std::string expected_;
};

} // namespace Eden::Remote
