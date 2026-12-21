// SPDX-License-Identifier: GPL-3.0-or-later
// Applies the env.txt files of the tile filter payload and its restore ELF (spec #195, issue #215).
#pragma once

#include "../env_file.h"

#include <cstdlib>
#include <vector>

namespace Eden::TileFilter {

// Applies the same env.txt places the app reads, in the same order, so the owner can set the tile filter
// switches where the other switches live. Each switch is read once, after this.
inline void ApplyEnvFiles()
{
    for (const char* path : {"/data/eglantineps5/config/env.txt",
                             "/data/homebrew/PPSA98515/env.txt", "/data/eglantineps5/env.txt"}) {
        std::vector<Eden::EnvFile::Entry> entries;
        if (!Eden::EnvFile::Read(path, entries))
            continue;
        for (const Eden::EnvFile::Entry& entry : entries)
            setenv(entry.name.c_str(), entry.value.c_str(), 1);
    }
}

} // namespace Eden::TileFilter
