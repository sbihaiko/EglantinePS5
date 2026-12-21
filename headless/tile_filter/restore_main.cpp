// SPDX-License-Identifier: GPL-3.0-or-later
// Restore ELF of the single-tile visibility write (spec #195, issue #208). It reads only the journal,
// so it runs without the tile filter's env.txt switches.
#include "env_files.h"
#include "single_write.h"
#include "switch.h"
#include <cstdlib>
#include <string>

int main()
{
    Eden::TileFilter::ApplyEnvFiles();
    const char* const output = std::getenv(Eden::TileFilter::kOutputSwitch);
    const std::string output_dir = (output != nullptr && output[0] != '\0')
                                       ? output
                                       : Eden::TileFilter::kDefaultOutputDir;
    return Eden::TileFilter::RunRestore(output_dir);
}
