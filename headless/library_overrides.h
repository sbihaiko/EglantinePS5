// SPDX-License-Identifier: GPL-3.0-or-later
// The name and cover a library entry shows (#183). A name_override or cover_override written by
// hand in eglantineps5.json wins over the ROM's own NACP metadata and survives a rescan; with no
// override the ROM's title and extracted cover are used, as before. The library scan
// (eden_services.cpp) reads the ROM, then asks here what the entry shows and what files it writes.
#pragma once
#include <string>

namespace Eden::LibraryOverrides {

struct Overrides {
    std::string name;   // name_override: empty when the owner set none
    std::string cover;  // cover_override: empty when the owner set none
};

struct Rom {
    std::string file_name;   // the name the scan gives the entry until a title is read
    bool has_title = false;  // the NACP title was read
    std::string title;       // the NACP title
    bool has_cover = false;  // a cover was extracted into the staged file
};

// What the entry shows and what the scan writes for it.
struct Shown {
    std::string name;
    std::string cover;          // the cover path shown; empty when there is none
    bool save_title = false;    // write name to the saved-title file
    bool rename_cover = false;  // move the staged cover into covers/<hash> (a failed rename removes it)
    bool remove_staged = true;  // remove the staged cover file when nothing moved
};

// cover_path is the game's own covers/<hash> file; cover_in_covers says whether a cover is
// already there (kept when nothing else was chosen, as the home screen does).
inline Shown Resolve(const Overrides& overrides, const Rom& rom, const std::string& cover_path,
                     bool cover_in_covers) {
    Shown shown;
    shown.name = rom.file_name;
    if (!overrides.name.empty()) {
        shown.name = overrides.name;
    } else if (rom.has_title) {
        shown.name = rom.title;
        shown.save_title = true;
    }
    if (!overrides.cover.empty()) {
        shown.cover = overrides.cover;
        shown.remove_staged = true;
    } else if (rom.has_cover) {
        shown.rename_cover = true;
        shown.remove_staged = false;  // the rename moves it; a failed rename removes it
        if (cover_in_covers) shown.cover = cover_path;
    } else {
        shown.remove_staged = true;
        if (cover_in_covers) shown.cover = cover_path;
    }
    return shown;
}

} // namespace Eden::LibraryOverrides
