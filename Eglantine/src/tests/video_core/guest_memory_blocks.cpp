// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "common/host_memory.h"
#include "common/literals.h"

using Common::HostMemory;
using namespace Common::Literals;

TEST_CASE("Two guest blocks in one process are both freed", "[video_core][guest_memory]") {
    auto first = std::make_unique<HostMemory>(4_GiB, 0);
    auto second = std::make_unique<HostMemory>(4_GiB, 0);
    REQUIRE(first->BackingBasePointer() != nullptr);
    REQUIRE(second->BackingBasePointer() != nullptr);
    first.reset();
    second.reset();
}
