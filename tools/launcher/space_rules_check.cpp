// EglantinePS5 - Check the space check's rule before an item enters the queue: the free space now,
// the free space after the queue, the missing space, and whether the item is accepted.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pe/ui/space_rules.hpp"

#include <cstdint>
#include <cstdio>

namespace
{

constexpr std::uint64_t kMiB = 1ull << 20;
constexpr std::uint64_t kSpare = 256 * kMiB;

int failures = 0;

void expect(bool ok, const char *what)
{
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok)
        ++failures;
}

}

int main()
{
    using pe::ui::space_rules::Judge;

    const auto enough = Judge(1000 * kMiB, 0, 100 * kMiB, kSpare);
    expect(enough.accept, "an item that leaves the spare free is accepted");
    expect(enough.free_now == 1000 * kMiB && enough.free_after == 900 * kMiB && enough.missing == 0,
           "an accepted item shows the free space now and after the queue, with nothing missing");

    const auto short_by = Judge(300 * kMiB, 0, 100 * kMiB, kSpare);
    expect(!short_by.accept, "an item that leaves less than the spare is refused");
    expect(short_by.missing == 56 * kMiB, "a refused item shows the space that is missing, to the spare");
    expect(short_by.free_now == 300 * kMiB && short_by.free_after == 200 * kMiB,
           "a refused item shows the free space now and after the queue");

    const auto exact = Judge(356 * kMiB, 0, 100 * kMiB, kSpare);
    expect(exact.accept && exact.free_after == 256 * kMiB, "an item that leaves exactly the spare is accepted");

    const auto queued = Judge(500 * kMiB, 200 * kMiB, 100 * kMiB, kSpare);
    expect(!queued.accept && queued.missing == 56 * kMiB,
           "the bytes the queue still needs count against the free space");
    expect(queued.free_after == 200 * kMiB, "the free space after the queue leaves out the queued bytes");

    const auto on_disk = Judge(10 * kMiB, 0, 0, kSpare);
    expect(!on_disk.accept && on_disk.missing == 246 * kMiB,
           "an item with no bytes left to download still needs the spare");

    const auto deep = Judge(50 * kMiB, 100 * kMiB, 0, kSpare);
    expect(!deep.accept && deep.free_after == 0 && deep.missing == 306 * kMiB,
           "a queue larger than the free space leaves nothing after it and misses the queue and the spare");

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
