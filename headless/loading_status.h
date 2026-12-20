// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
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
inline int StepIndex(uint32_t step) {
    const uint32_t index = step == 0 ? 0 : std::min<uint32_t>(step - 1, kStepCount - 1);
    return static_cast<int>(index);
}
inline std::string_view StepName(uint32_t step) {
    return kStepNames[StepIndex(step)];
}
inline std::string StageText(uint32_t step) {
    return "etapa " + std::to_string(StepIndex(step) + 1) + " de 4";
}
// Progress in thousandths as a whole percent from 0 to 100.
inline uint32_t Percent(uint32_t progress_thousandths) {
    return std::min<uint32_t>(progress_thousandths, 1000u) / 10u;
}
// A whole number with dots between the thousands (pt-BR).
inline std::string Grouped(uint64_t value) {
    const std::string digits = std::to_string(value);
    std::string out;
    out.reserve(digits.size() + (digits.size() - 1) / 3);
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i != 0 && (digits.size() - i) % 3 == 0) out.push_back('.');
        out.push_back(digits[i]);
    }
    return out;
}
inline std::string FormatCount(uint32_t done, uint32_t total) {
    return Grouped(done) + " de " + Grouped(total);
}
inline SizeDisplay Size(uint64_t bytes) {
    if (bytes < 1000) return {bytes * 10, SizeUnit::bytes};
    static constexpr uint64_t kDivisor[] = {1, 1000, 1000000, 1000000000, 1000000000000};
    for (uint32_t unit = 1; unit <= 4; ++unit) {
        const uint64_t divisor = kDivisor[unit];
        const uint64_t whole = bytes / divisor;
        const uint64_t rest = bytes % divisor;
        const uint64_t tenths = whole * 10 + (rest * 10 + divisor / 2) / divisor;
        if (tenths < 10000 || unit == 4) return {tenths, static_cast<SizeUnit>(unit)};
    }
    return {bytes * 10, SizeUnit::bytes};
}
inline const char* UnitName(SizeUnit unit) {
    switch (unit) {
    case SizeUnit::bytes: return "B";
    case SizeUnit::kb: return "KB";
    case SizeUnit::mb: return "MB";
    case SizeUnit::gb: return "GB";
    case SizeUnit::tb: return "TB";
    }
    return "B";
}
inline std::string FormatSizeDisplay(const SizeDisplay& size) {
    const uint64_t whole = size.tenths / 10;
    const uint64_t decimal = size.tenths % 10;
    if (size.unit == SizeUnit::bytes) return Grouped(whole) + " B";
    return Grouped(whole) + "," + std::to_string(decimal) + " " + UnitName(size.unit);
}
inline std::string FormatSize(uint64_t bytes) {
    return FormatSizeDisplay(Size(bytes));
}
inline Detail MakeDetail(uint32_t step, uint32_t built, uint32_t total, uint64_t bytes) {
    Detail detail;
    if (step == 3 && total > 0) {
        detail.kind = DetailKind::count;
        detail.done = built;
        detail.total = total;
    } else if (bytes > 0) {
        detail.kind = DetailKind::size;
        detail.size = Size(bytes);
    }
    return detail;
}
inline std::string DetailText(const Detail& detail) {
    switch (detail.kind) {
    case DetailKind::count: return FormatCount(detail.done, detail.total);
    case DetailKind::size: return FormatSizeDisplay(detail.size);
    case DetailKind::none: break;
    }
    return {};
}
} // namespace Eden::LoadingStatus
