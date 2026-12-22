// SPDX-License-Identifier: GPL-3.0-or-later
// Per-game switch files (EDEN_ENV_GAME_FILE): /data/eglantineps5/config/games/<TITLE_ID>.env, read
// with env_file.h's parser. main applies a game's entries over env.txt before its core loads, and
// the launch restores the env.txt values when it ends.
#pragma once
#include "env_file.h"
#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Eden::GameEnv {

// Switches the app reads once per process: in a static or a file-scope initializer, or in main
// before the first launch. A game's file cannot change them, so an entry for one is ignored.
inline constexpr std::string_view kReadOnceAtStart[] = {
    "EDEN_AUDIO_WINDOW", "EDEN_ENV_GAME_FILE", "EDEN_ENV_NOTICE", "EDEN_FRAMEGEN_REQUIRE_LOSSLESS",
    "EDEN_FASTMEM_REPEAT_LOG", "EDEN_HOME_SHORTCUT", "EDEN_HOME_SHORTCUT_SWEEP",
    "EDEN_IGDB_FACTS", "EDEN_LOADING_CARD", "EDEN_LOADING_FADE", "EDEN_LOADING_TEXTURE",
    "EDEN_NATIVE_DRAW_CAPTURE", "EDEN_NATIVE_DRAW_DIAGNOSTICS",
    "EDEN_NATIVE_FRAME_CAPTURE", "EDEN_NX2_AUDIO_LEVEL", "EDEN_NX2_AUTO_STUB",
    "EDEN_NX2_BACK_WATCH", "EDEN_NX2_BUFFER_TRACE", "EDEN_NX2_CB24_TRACE",
    "EDEN_NX2_CMDPAGE_DIAG", "EDEN_NX2_CMDPAGE_DRAIN", "EDEN_NX2_COMPILE_TIMES",
    "EDEN_NX2_DLSS_CONTRACT_TRACE", "EDEN_NX2_DLSS_REPLACEMENT", "EDEN_NX2_DMA_READ_VERIFY",
    "EDEN_NX2_DOWNLOAD_TRACE", "EDEN_NX2_DRAW_STATE_STATS", "EDEN_NX2_FETCH_DRAIN",
    "EDEN_NX2_FORCE_LOD0", "EDEN_NX2_FPS_LOG", "EDEN_NX2_FRAME_CAPTURE",
    "EDEN_NX2_FS_READ_TRACE", "EDEN_NX2_GPU_TRACE", "EDEN_NX2_GUEST_THREAD_STACKS",
    "EDEN_NX2_GUEST_THREAD_STATS", "EDEN_NX2_HANDLE_TABLE_NOTES", "EDEN_NX2_HWACOD_TRACE",
    "EDEN_NX2_IPC_SUMMARY", "EDEN_NX2_IPC_TRACE", "EDEN_NX2_KEY_GO", "EDEN_NX2_KEY_PIPE",
    "EDEN_NX2_LIST_INDIRECT_CHECK", "EDEN_NX2_LIST_MACRO_TRACE", "EDEN_NX2_LIST_MACRO_VERIFY",
    "EDEN_NX2_LIVE_READ_CHECK", "EDEN_NX2_MACRO_COPY", "EDEN_NX2_MEM_TRACE",
    "EDEN_NX2_MESH_EMULATION_PROBE", "EDEN_NX2_METHOD_TRACE", "EDEN_NX2_MME_DUMP",
    "EDEN_NX2_MME_LOG", "EDEN_NX2_MME_MEMO_STATS", "EDEN_NX2_MME_RECORD",
    "EDEN_NX2_NO_FORMATLESS_READS", "EDEN_NX2_NO_MESH", "EDEN_NX2_NO_MESH_FILE",
    "EDEN_NX2_NO_TENSOR", "EDEN_NX2_PARK_SPLIT_METHODS", "EDEN_NX2_PB_CHECK",
    "EDEN_NX2_PB_DUMP", "EDEN_NX2_PENDING_WRITE_TRACE", "EDEN_NX2_PIPELINE_DIFF",
    "EDEN_NX2_PULLER_TRACE", "EDEN_NX2_QUERY_DMA_TRACE", "EDEN_NX2_READ_CHECK",
    "EDEN_NX2_RENDER_TRACE", "EDEN_NX2_RT_TRACE", "EDEN_NX2_SEM_WATCH_EMITS",
    "EDEN_NX2_SHADER_DUMP", "EDEN_NX2_SPLIT_VERIFY", "EDEN_NX2_TABLE_POINTER_TRACE",
    "EDEN_NX2_TC_LOG", "EDEN_NX2_TC_SHAPES", "EDEN_NX2_TC_STALE_ZERO",
    "EDEN_NX2_TEMPORAL_SHARPEN", "EDEN_NX2_TESS_ATTRIBUTE_REFUSAL", "EDEN_NX2_VDEC_DUMP",
    "EDEN_NX2_VDEC_TRACE", "EDEN_NX2_WINDOW_TRACE", "EDEN_PS5_D24S8_GPU_PACK", "EDEN_PS5_MIC",
    "EDEN_PS5_SYSMIX_READY", "EDEN_STARTUP_FRAME_TRACE",
    "EDEN_SCHED_LOCK_STATS", "EDEN_STARFOX_WINDOW_TRACE", "EDEN_UP_COND_BACK",
    "EDEN_VI2_MAX_RESOLUTION_MODE", "EDEN_CATALOG_SOURCES", "EDEN_REMOTE_HASH_CHECK", "EDEN_CATALOG_LUA_ADAPTER",
    "EDEN_CATALOG_FTP_READ", "EDEN_CATALOG_SMB_READ", "EDEN_CATALOG_SMB_TRACE",
};

inline bool ReadOnceAtStart(std::string_view name) {
    return std::find(std::begin(kReadOnceAtStart), std::end(kReadOnceAtStart), name) !=
           std::end(kReadOnceAtStart);
}

// The file name part of a game's title ID, in the form settings_store.h uses for a game.
inline std::string TitleKey(uint64_t title_id) {
    char key[17];
    std::snprintf(key, sizeof(key), "%016" PRIX64, title_id);
    return key;
}

// The overrides of one launch. The destructor puts back the env.txt values, also when the launch throws.
class Overrides {
public:
    Overrides() = default;
    Overrides(const Overrides&) = delete;
    Overrides& operator=(const Overrides&) = delete;
    ~Overrides() {
        for (auto saved = saved_.rbegin(); saved != saved_.rend(); ++saved) {
            if (saved->was_set) setenv(saved->name.c_str(), saved->value.c_str(), 1);
            else unsetenv(saved->name.c_str());
        }
    }

    // Sets each entry over the current value and adds one log line per entry.
    void Apply(std::string_view title_id, const std::vector<EnvFile::Entry>& entries,
               std::vector<std::string>& log) {
        const std::string prefix = "EDEN_ENV_GAME " + std::string{title_id} + " ";
        for (const EnvFile::Entry& entry : entries) {
            if (ReadOnceAtStart(entry.name)) {
                const std::string line = prefix + entry.name + " ignored: read at app start";
                if (std::find(log.begin(), log.end(), line) == log.end()) log.push_back(line);
                continue;
            }
            Saved saved{entry.name, false, {}};
            if (const char* current = std::getenv(entry.name.c_str())) {
                saved.was_set = true;
                saved.value = current;
            }
            saved_.push_back(std::move(saved));
            setenv(entry.name.c_str(), entry.value.c_str(), 1);
            log.push_back(prefix + entry.text);
        }
    }

private:
    struct Saved {
        std::string name;
        bool was_set;
        std::string value;
    };
    std::vector<Saved> saved_;
};

} // namespace Eden::GameEnv
