// SPDX-License-Identifier: GPL-3.0-or-later
// A downloadable file's hash; see file_hash.h.
#include "remote/file_hash.h"

#include <openssl/evp.h>

#include <array>
#include <cctype>
#include <cstdio>
#include <memory>
#include <string>

namespace Eden::Remote {
namespace {

const std::uint32_t* CrcTable() {
    static const auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xEDB88320u & (0u - (value & 1u)));
            values[i] = value;
        }
        return values;
    }();
    return table.data();
}

std::string LowerAscii(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string Hex(const unsigned char* bytes, unsigned int length) {
    static const char digits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(length * 2);
    for (unsigned int i = 0; i < length; ++i) {
        hex += digits[bytes[i] >> 4];
        hex += digits[bytes[i] & 15];
    }
    return hex;
}

} // namespace

struct FileHash::Impl {
    EVP_MD_CTX* context = nullptr;
    std::uint32_t crc = 0xFFFFFFFFu;
    std::uint64_t next = 0;
    bool broken = false;

    ~Impl() {
        if (context != nullptr) EVP_MD_CTX_free(context);
    }

    void Reset(HashAlgorithm algorithm) {
        next = 0;
        broken = false;
        if (algorithm == HashAlgorithm::sha256) {
            if (context == nullptr || EVP_DigestInit_ex(context, EVP_sha256(), nullptr) != 1) broken = true;
        } else if (algorithm == HashAlgorithm::crc) {
            crc = 0xFFFFFFFFu;
        }
    }
};

FileHash::FileHash(HashAlgorithm algorithm, const std::string& expected)
    : impl_(std::make_unique<Impl>()), algorithm_(algorithm), expected_(LowerAscii(expected)) {
    active_ = !expected_.empty() && (algorithm == HashAlgorithm::sha256 || algorithm == HashAlgorithm::crc);
    if (!active_) return;
    if (algorithm_ == HashAlgorithm::sha256) impl_->context = EVP_MD_CTX_new();
    impl_->Reset(algorithm_);
}

FileHash::~FileHash() = default;

const char* FileHash::algorithm() const {
    return active_ ? HashAlgorithmName(algorithm_) : "";
}

void FileHash::Feed(std::uint64_t offset, const void* data, std::size_t size) {
    if (!active_ || size == 0 || impl_->broken) return;
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    if (offset > impl_->next) {
        impl_->broken = true; // bytes it never got
        return;
    }
    if (offset + size <= impl_->next) return; // bytes already hashed
    const std::uint64_t skip64 = impl_->next - offset;
    if (skip64 >= size) return;
    bytes += static_cast<std::size_t>(skip64);
    const std::size_t fresh = size - static_cast<std::size_t>(skip64);
    if (algorithm_ == HashAlgorithm::sha256) {
        if (EVP_DigestUpdate(impl_->context, bytes, fresh) != 1) impl_->broken = true;
    } else if (algorithm_ == HashAlgorithm::crc) {
        const std::uint32_t* table = CrcTable();
        std::uint32_t crc = impl_->crc;
        for (std::size_t i = 0; i < fresh; ++i) crc = (crc >> 8) ^ table[(crc ^ bytes[i]) & 0xFFu];
        impl_->crc = crc;
    }
    impl_->next = offset + size;
}

void FileHash::Reset() {
    if (active_) impl_->Reset(algorithm_);
}

bool FileHash::Matches() {
    if (!active_ || impl_->broken) return false;
    if (algorithm_ == HashAlgorithm::sha256) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length = 0;
        if (impl_->context == nullptr || EVP_DigestFinal_ex(impl_->context, digest, &length) != 1) return false;
        return Hex(digest, length) == expected_;
    }
    if (algorithm_ == HashAlgorithm::crc) {
        char text[9];
        std::snprintf(text, sizeof(text), "%08x", impl_->crc ^ 0xFFFFFFFFu);
        return expected_ == text;
    }
    return false;
}

} // namespace Eden::Remote
