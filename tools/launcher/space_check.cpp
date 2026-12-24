// EglantinePS5 - Check the space check's arithmetic: the free space now, the free space after the
// queue, and the space that is missing for an item.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote/space_check.h"

#include <cstdio>

namespace
{

int failures = 0;

void expect(bool ok, const char *what)
{
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok)
        ++failures;
}

constexpr std::uint64_t kGiB = 1073741824ull;
constexpr std::uint64_t kMiB = 1048576ull;
constexpr std::uint64_t kSpare = 256 * kMiB;

}

int main()
{
    using Eden::Remote::space::Compute;

    const auto fits = Compute(10 * kGiB, 1 * kGiB, 2 * kGiB, kSpare);
    expect(fits.free_now == 10737418240ull, "free now is the free space of the drive");
    expect(fits.free_after_queue == 7516192768ull, "free after the queue takes the queue and the item away");
    expect(fits.fits, "an item that leaves the spare free fits");
    expect(fits.missing == 0, "an item that fits misses no space");

    const auto short_by_spare = Compute(2 * kGiB, 1 * kGiB, 1 * kGiB, kSpare);
    expect(short_by_spare.free_after_queue == 0, "free after the queue is zero when the queue takes all of it");
    expect(!short_by_spare.fits, "an item that leaves no spare does not fit");
    expect(short_by_spare.missing == 268435456ull, "the missing space is the spare that is not free");

    const auto boundary = Compute(3489660928ull, 1 * kGiB, 2 * kGiB, kSpare);
    expect(boundary.fits, "free space equal to the need and the spare fits");
    expect(boundary.missing == 0, "no space is missing at the boundary");
    expect(boundary.free_after_queue == 268435456ull, "the free space after the queue keeps the spare");

    const auto one_short = Compute(3489660927ull, 1 * kGiB, 2 * kGiB, kSpare);
    expect(!one_short.fits, "one byte short of the need and the spare does not fit");
    expect(one_short.missing == 1, "one byte is missing one byte short");

    const auto nothing = Compute(5, 0, 0, 0);
    expect(nothing.fits && nothing.free_after_queue == 5 && nothing.missing == 0,
           "an item with no bytes to download fits any free space");

    std::printf("%d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
