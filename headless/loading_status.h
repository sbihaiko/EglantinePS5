// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

// The status line and progress bar loading screen (#219), behind EDEN_LOADING_STATUS. Everything the
// screen shows as text or figures is decided here, so the host tests reach it; loading_scene.glsl
// draws the same values from the state words hud.h fills.
namespace Eden::LoadingStatus {
inline constexpr const char* kSwitch = "EDEN_LOADING_STATUS";
inline constexpr uint32_t kStepCount = 4;
inline constexpr std::string_view kStepNames[kStepCount] = {
    "Preparando o jogo", "Carregando o jogo", "Preparando gráficos", "Iniciando"};

// The state words after the five the old screen uses (hud.h Loading::State).
inline constexpr size_t kStateOn = 5;
inline constexpr size_t kStateDetail = 6;
inline constexpr size_t kStateSizeTenths = 7;
inline constexpr size_t kStateSizeUnit = 8;

enum class DetailKind : uint32_t { none = 0, count = 1, size = 2 };
enum class SizeUnit : uint32_t { bytes = 0, kb = 1, mb = 2, gb = 3, tb = 4 };

struct SizeDisplay {
    uint64_t tenths{};  // bytes times ten, or the shown value times ten
    SizeUnit unit{SizeUnit::bytes};
};

struct Detail {
    DetailKind kind{DetailKind::none};
    uint32_t done{};
    uint32_t total{};
    SizeDisplay size{};
};

// The step the start is at (0 before the first, 1 to 4) as an index 0 to 3.
inline int StepIndex(uint32_t step) { return 0; }
inline std::string_view StepName(uint32_t step) { return {}; }
inline std::string StageText(uint32_t step) { return {}; }
// Progress in thousandths as a whole percent from 0 to 100.
inline uint32_t Percent(uint32_t progress_thousandths) { return 0; }
// A whole number with dots between the thousands (pt-BR).
inline std::string Grouped(uint64_t value) { return {}; }
inline std::string FormatCount(uint32_t done, uint32_t total) { return {}; }
inline SizeDisplay Size(uint64_t bytes) { return {}; }
inline std::string FormatSize(uint64_t bytes) { return {}; }
inline Detail MakeDetail(uint32_t step, uint32_t built, uint32_t total, uint64_t bytes) { return {}; }
inline std::string DetailText(const Detail& detail) { return {}; }
} // namespace Eden::LoadingStatus
