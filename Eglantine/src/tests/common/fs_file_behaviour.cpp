// SPDX-FileCopyrightText: Copyright 2026 Lichii Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <filesystem>
#include <span>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/fs/file.h"
#include "temp_dir.h"

namespace {

using Common::FS::FileAccessMode;
using Common::FS::IOFile;
using Common::FS::SeekOrigin;

using Bytes = std::array<u8, 256>;

Bytes Pattern() {
    Bytes bytes{};
    for (size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<u8>(index);
    }
    return bytes;
}

bool Matches(const u8* chunk, size_t size, const Bytes& pattern, size_t offset) {
    return std::equal(chunk, chunk + size, pattern.begin() + offset);
}

} // Anonymous namespace

TEST_CASE("IOFile writes bytes and reports the size it wrote", "[fs_file]") {
    const Tests::TempDir dir{"fs-file-write"};
    const auto path = dir / "pattern.bin";
    const Bytes pattern = Pattern();

    {
        const IOFile file{path, FileAccessMode::Write};
        REQUIRE(file.IsOpen());
        CHECK(file.GetPath() == path);
        CHECK(file.Write(pattern) == pattern.size());
        CHECK(file.GetSize() == pattern.size());
    }

    REQUIRE(std::filesystem::is_regular_file(path));
    CHECK(std::filesystem::file_size(path) == pattern.size());

    const IOFile reopened{path, FileAccessMode::Read};
    REQUIRE(reopened.IsOpen());
    CHECK(reopened.GetSize() == pattern.size());
}

TEST_CASE("IOFile reads from a seek on each origin", "[fs_file]") {
    const Tests::TempDir dir{"fs-file-seek"};
    const auto path = dir / "pattern.bin";
    const Bytes pattern = Pattern();
    {
        const IOFile file{path, FileAccessMode::Write};
        REQUIRE(file.Write(pattern) == pattern.size());
    }

    const IOFile file{path, FileAccessMode::Read};
    REQUIRE(file.IsOpen());

    // A sequential read from the start returns the whole file.
    Bytes whole{};
    REQUIRE(file.Read(whole) == whole.size());
    CHECK(whole == pattern);

    // SetOrigin.
    std::array<u8, 4> chunk{};
    REQUIRE(file.Seek(10, SeekOrigin::SetOrigin));
    REQUIRE(file.ReadSpan<u8>(std::span<u8>{chunk}) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 10));

    // CurrentPosition: after the 4 bytes above, skip 2 and read 4 more.
    REQUIRE(file.Seek(2, SeekOrigin::CurrentPosition));
    REQUIRE(file.ReadSpan<u8>(std::span<u8>{chunk}) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 16));

    // End.
    REQUIRE(file.Seek(-4, SeekOrigin::End));
    REQUIRE(file.ReadSpan<u8>(std::span<u8>{chunk}) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, pattern.size() - 4));

    // A read at the end returns nothing.
    REQUIRE(file.Seek(0, SeekOrigin::End));
    CHECK(file.ReadSpan<u8>(std::span<u8>{chunk}) == 0);
}

TEST_CASE("IOFile reads at an offset without moving the stream", "[fs_file]") {
    const Tests::TempDir dir{"fs-file-read-at"};
    const auto path = dir / "pattern.bin";
    const Bytes pattern = Pattern();
    {
        const IOFile file{path, FileAccessMode::Write};
        REQUIRE(file.Write(pattern) == pattern.size());
    }

    const IOFile file{path, FileAccessMode::Read};
    REQUIRE(file.IsOpen());

    // A positional read returns the bytes at the offset.
    std::array<u8, 4> chunk{};
    REQUIRE(file.ReadAt(10, chunk) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 10));

    // It leaves the stream untouched, so a sequential read still starts at the beginning.
    std::array<u8, 8> head{};
    REQUIRE(file.ReadSpan<u8>(std::span<u8>{head}) == head.size());
    CHECK(Matches(head.data(), head.size(), pattern, 0));

    // It can go backwards, and it can span further than the old buffered position.
    REQUIRE(file.ReadAt(2, chunk) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 2));

    // A read larger than the rest of the file stops at the end.
    std::array<u8, 300> wide{};
    REQUIRE(file.ReadAt(4, wide) == pattern.size() - 4);
    CHECK(std::equal(wide.begin(), wide.begin() + (pattern.size() - 4), pattern.begin() + 4));
}

TEST_CASE("IOFile ReadAt stops at the end and on an unopened file", "[fs_file]") {
    const Tests::TempDir dir{"fs-file-read-at-limits"};
    const auto path = dir / "pattern.bin";
    const Bytes pattern = Pattern();
    {
        const IOFile file{path, FileAccessMode::Write};
        REQUIRE(file.Write(pattern) == pattern.size());
    }

    const IOFile file{path, FileAccessMode::Read};
    REQUIRE(file.IsOpen());

    // A read at the end returns nothing.
    std::array<u8, 4> chunk{};
    CHECK(file.ReadAt(pattern.size(), chunk) == 0);

    // A read with a zero-length span returns nothing.
    CHECK(file.ReadAt(10, std::span<u8>{}) == 0);

    // A read that starts before the end stops there.
    std::array<u8, 8> tail{};
    REQUIRE(file.ReadAt(pattern.size() - 3, tail) == 3);
    CHECK(Matches(tail.data(), 3, pattern, pattern.size() - 3));

    // An unopened file returns nothing.
    IOFile unopened{};
    REQUIRE_FALSE(unopened.IsOpen());
    CHECK(unopened.ReadAt(0, chunk) == 0);
}

TEST_CASE("IOFile keeps its stream when it is moved", "[fs_file]") {
    const Tests::TempDir dir{"fs-file-move"};
    const auto path = dir / "pattern.bin";
    const Bytes pattern = Pattern();
    {
        const IOFile file{path, FileAccessMode::Write};
        REQUIRE(file.Write(pattern) == pattern.size());
    }

    IOFile source{path, FileAccessMode::Read};
    REQUIRE(source.IsOpen());
    std::array<u8, 8> chunk{};
    REQUIRE(source.ReadSpan<u8>(std::span<u8>{chunk}) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 0));

    // The move carries the open stream and its position.
    IOFile moved{std::move(source)};
    REQUIRE(moved.IsOpen());
    CHECK(moved.GetSize() == pattern.size());
    REQUIRE(moved.ReadSpan<u8>(std::span<u8>{chunk}) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 8));

    // Move assignment carries the stream the same way.
    IOFile assigned{path, FileAccessMode::Read};
    REQUIRE(assigned.IsOpen());
    assigned = std::move(moved);
    REQUIRE(assigned.IsOpen());
    REQUIRE(assigned.ReadSpan<u8>(std::span<u8>{chunk}) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 16));

    // The moved-to stream also answers a positional read.
    REQUIRE(assigned.ReadAt(0, chunk) == chunk.size());
    CHECK(Matches(chunk.data(), chunk.size(), pattern, 0));
}
