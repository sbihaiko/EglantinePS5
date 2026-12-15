// SPDX-License-Identifier: GPL-3.0-or-later
// Per-game switch files (EDEN_ENV_GAME_FILE): /data/eglantineps5/config/games/<TITLE_ID>.env, read
// with env_file.h's parser. main applies a game's entries over env.txt before its core loads, and
// the launch restores the env.txt values when it ends.
#pragma once
#include "env_file.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::GameEnv {

inline bool ReadOnceAtStart(std::string_view) { return false; }

inline std::string TitleKey(uint64_t) { return {}; }

class Overrides {
public:
    void Apply(std::string_view, const std::vector<EnvFile::Entry>&, std::vector<std::string>&) {}
};

} // namespace Eden::GameEnv
