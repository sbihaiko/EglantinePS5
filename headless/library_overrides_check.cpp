// SPDX-License-Identifier: GPL-3.0-or-later
// The name and cover a library entry shows (library_overrides.h, #183): a hand-set override wins
// over the ROM's own NACP metadata and survives a rescan.
#include "library_overrides.h"
#include <cassert>
#include <cstdio>
#include <string>

namespace {
using Eden::LibraryOverrides::Overrides;
using Eden::LibraryOverrides::Resolve;
using Eden::LibraryOverrides::Rom;
using Eden::LibraryOverrides::Shown;

// One scan of a ROM: the metadata the scan would read from the file (NACP title "HWAoI" and an
// extracted cover, as Hyrule Warriors: Age of Imprisonment has), then the decision.
Shown Scan(const Overrides& overrides, bool with_metadata = true, bool cover_in_covers = true) {
    const Rom rom{"Hyrule Warriors [04003F40232de000].nsp", with_metadata, with_metadata ? "HWAoI" : "",
                  with_metadata};
    return Resolve(overrides, rom, "/data/eglantineps5/covers/04003F40232de000.tga", cover_in_covers);
}
} // namespace

int main() {
    // No override: the scan shows the ROM's own title and extracted cover, and saves the title.
    {
        const Overrides none;
        const Shown first = Scan(none);
        assert(first.name == "HWAoI");
        assert(first.cover == "/data/eglantineps5/covers/04003F40232de000.tga");
        assert(first.save_title);
        assert(first.rename_cover && !first.remove_staged);
    }

    // The same ROM scanned twice: the owner sets name_override and cover_override between the
    // scans. The second scan shows both overrides and does not rewrite the saved title or the
    // extracted cover; the staged cover is removed.
    {
        const Shown first = Scan(Overrides{});
        assert(first.name == "HWAoI");
        const Overrides written{"Hyrule Warriors", "/data/eglantineps5/covers/hw.tga"};
        const Shown second = Scan(written);
        assert(second.name == "Hyrule Warriors");
        assert(second.cover == "/data/eglantineps5/covers/hw.tga");
        assert(!second.save_title);
        assert(!second.rename_cover && second.remove_staged);
        // A third scan with the same overrides shows the same thing.
        const Shown third = Scan(written);
        assert(third.name == second.name && third.cover == second.cover && !third.save_title);
    }

    // With the override removed the ROM's own title and cover come back.
    {
        const Shown back = Scan(Overrides{});
        assert(back.name == "HWAoI");
        assert(back.cover == "/data/eglantineps5/covers/04003F40232de000.tga");
        assert(back.save_title && back.rename_cover);
    }

    // A name override alone keeps the ROM's cover; a cover override alone keeps the ROM's title.
    {
        const Shown named = Scan(Overrides{"Hyrule Warriors", ""});
        assert(named.name == "Hyrule Warriors" && !named.save_title);
        assert(named.cover == "/data/eglantineps5/covers/04003F40232de000.tga");
        assert(named.rename_cover && !named.remove_staged);

        const Shown covered = Scan(Overrides{"", "/data/eglantineps5/covers/hw.tga"});
        assert(covered.name == "HWAoI" && covered.save_title);
        assert(covered.cover == "/data/eglantineps5/covers/hw.tga");
        assert(!covered.rename_cover && covered.remove_staged);
    }

    // A folder (no metadata to read) keeps its file name; a cover already in covers/ stays, and
    // with nothing in covers/ there is no cover.
    {
        const Shown folder = Scan(Overrides{}, false, true);
        assert(folder.name == "Hyrule Warriors [04003F40232de000].nsp");
        assert(!folder.save_title && !folder.rename_cover);
        assert(folder.cover == "/data/eglantineps5/covers/04003F40232de000.tga");
        assert(folder.remove_staged);

        const Shown bare = Scan(Overrides{}, false, false);
        assert(bare.name == "Hyrule Warriors [04003F40232de000].nsp");
        assert(bare.cover.empty());
        assert(bare.remove_staged);
    }

    std::puts("Library overrides: name/cover win over the ROM metadata across scans PASS");
    return 0;
}
