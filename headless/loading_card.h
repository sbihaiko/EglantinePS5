// SPDX-License-Identifier: GPL-3.0-or-later
// The per-game loading card, composed on the CPU (#221): the game's cover on a Switch case in
// perspective, the facts from the IGDB cache (igdb_facts.h), and the collection position.
// EDEN_LOADING_CARD is read once at start and defaults off. The card is a 1920x1080 RGBA8 image
// for loading_texture.h.
#pragma once

#include "env_file.h"
#include "igdb_facts.h"
#include "loading_texture.h"
#include "stb_truetype.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace Eden::LoadingCard {

inline constexpr const char* kSwitch = "EDEN_LOADING_CARD";
inline constexpr int kLabelPx = 24;
inline constexpr int kValuePx = 32;
inline constexpr int kCountPx = 44;
inline constexpr int kTitlePx = 56;
inline constexpr std::uint8_t kLabelColor[3] = {0xB8, 0xB0, 0xB6};

inline bool Requested(const char* value) {
    return EnvFile::Truthy(value);
}

inline bool Enabled() {
    static const bool on = Requested(std::getenv(kSwitch));
    return on;
}

struct Row {
    std::string label;
    std::string value;
};

// The fact rows that have a value, in order. A missing fact has no row.
inline std::vector<Row> FactRows(const Igdb::Facts& facts) {
    std::vector<Row> rows;
    if (facts.year > 0) rows.push_back({"ANO", std::to_string(facts.year)});
    if (!facts.developer.empty()) rows.push_back({"DESENVOLVEDORA", facts.developer});
    if (!facts.publisher.empty()) rows.push_back({"PUBLICADORA", facts.publisher});
    if (!facts.platforms.empty()) {
        std::string joined;
        for (const std::string& platform : facts.platforms) {
            if (!joined.empty()) joined += ", ";
            joined += platform;
        }
        rows.push_back({"PLATAFORMAS", joined});
    }
    return rows;
}

// "n / total" for a 1-based position in the library; empty when the position is unknown.
inline std::string CollectionText(int index, int total) {
    if (index < 1 || total < 1 || index > total) return {};
    return std::to_string(index) + " / " + std::to_string(total);
}

namespace detail {

struct Pt {
    double x, y;
};

struct Color {
    float r, g, b, a;
};

class Canvas {
  public:
    Canvas(int width, int height)
        : width_(width), height_(height), rgb_(std::size_t(width) * std::size_t(height) * 3, 0.0f) {}

    void Blend(int x, int y, Color c) {
        if (x < 0 || y < 0 || x >= width_ || y >= height_ || c.a <= 0.0f) return;
        float* p = &rgb_[(std::size_t(y) * std::size_t(width_) + std::size_t(x)) * 3];
        p[0] = p[0] * (1 - c.a) + c.r * c.a;
        p[1] = p[1] * (1 - c.a) + c.g * c.a;
        p[2] = p[2] * (1 - c.a) + c.b * c.a;
    }

    std::vector<std::uint8_t> ToRgba() const {
        std::vector<std::uint8_t> out(rgb_.size() / 3 * 4);
        for (std::size_t i = 0; i < rgb_.size() / 3; ++i) {
            for (int k = 0; k < 3; ++k)
                out[i * 4 + k] = static_cast<std::uint8_t>(
                    std::lround(std::clamp(rgb_[i * 3 + k], 0.0f, 1.0f) * 255.0f));
            out[i * 4 + 3] = 255;
        }
        return out;
    }

    int width() const { return width_; }
    int height() const { return height_; }

  private:
    int width_, height_;
    std::vector<float> rgb_;
};

// The 3x3 homography (h33 = 1) that maps the four src points onto the four dst points.
inline bool SolveHomography(const Pt (&src)[4], const Pt (&dst)[4], std::array<double, 8>& h) {
    std::array<std::array<double, 9>, 8> m{};
    for (int i = 0; i < 4; ++i) {
        const double x = src[i].x, y = src[i].y, u = dst[i].x, v = dst[i].y;
        m[2 * i] = {x, y, 1, 0, 0, 0, -u * x, -u * y, u};
        m[2 * i + 1] = {0, 0, 0, x, y, 1, -v * x, -v * y, v};
    }
    for (int col = 0; col < 8; ++col) {
        int pivot = col;
        for (int row = col + 1; row < 8; ++row)
            if (std::fabs(m[row][col]) > std::fabs(m[pivot][col])) pivot = row;
        if (std::fabs(m[pivot][col]) < 1e-12) return false;
        std::swap(m[col], m[pivot]);
        for (int row = 0; row < 8; ++row) {
            if (row == col) continue;
            const double f = m[row][col] / m[col][col];
            for (int k = col; k < 9; ++k) m[row][k] -= f * m[col][k];
        }
    }
    for (int i = 0; i < 8; ++i) h[i] = m[i][8] / m[i][i];
    return true;
}

inline Pt Apply(const std::array<double, 8>& h, Pt p) {
    const double w = h[6] * p.x + h[7] * p.y + 1.0;
    return {(h[0] * p.x + h[1] * p.y + h[2]) / w, (h[3] * p.x + h[4] * p.y + h[5]) / w};
}

// Fills the screen quad q (top left, top right, bottom right, bottom left) with shade(u, v),
// where (u, v) runs 0 to 1 across and down the quad.
template <class Shade>
void DrawQuad(Canvas& canvas, const Pt (&q)[4], Shade shade) {
    const Pt unit[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    std::array<double, 8> h{};
    if (!SolveHomography(q, unit, h)) return;
    double min_x = q[0].x, max_x = q[0].x, min_y = q[0].y, max_y = q[0].y;
    for (const Pt& p : q) {
        min_x = std::min(min_x, p.x);
        max_x = std::max(max_x, p.x);
        min_y = std::min(min_y, p.y);
        max_y = std::max(max_y, p.y);
    }
    for (int y = int(std::floor(min_y)); y <= int(std::ceil(max_y)); ++y) {
        for (int x = int(std::floor(min_x)); x <= int(std::ceil(max_x)); ++x) {
            const Pt uv = Apply(h, {x + 0.5, y + 0.5});
            if (uv.x < 0 || uv.x > 1 || uv.y < 0 || uv.y > 1) continue;
            canvas.Blend(x, y, shade(uv.x, uv.y));
        }
    }
}

struct Cover {
    const std::vector<std::uint8_t>& rgba;
    int width, height;

    // Bilinear sample of the cover at (u, v) in 0 to 1.
    std::array<float, 3> Sample(double u, double v) const {
        const double fx = std::clamp(u, 0.0, 1.0) * (width - 1);
        const double fy = std::clamp(v, 0.0, 1.0) * (height - 1);
        const int x0 = int(fx), y0 = int(fy);
        const int x1 = std::min(x0 + 1, width - 1), y1 = std::min(y0 + 1, height - 1);
        const double tx = fx - x0, ty = fy - y0;
        std::array<float, 3> out{};
        for (int k = 0; k < 3; ++k) {
            auto at = [&](int x, int y) {
                return double(rgba[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4 + k]);
            };
            const double top = at(x0, y0) * (1 - tx) + at(x1, y0) * tx;
            const double bottom = at(x0, y1) * (1 - tx) + at(x1, y1) * tx;
            out[k] = float((top * (1 - ty) + bottom * ty) / 255.0);
        }
        return out;
    }
};

struct Font {
    stbtt_fontinfo info{};
    bool ok = false;

    explicit Font(const std::vector<std::uint8_t>& data) {
        ok = !data.empty() && stbtt_InitFont(&info, data.data(), 0) != 0;
    }

    std::vector<std::uint32_t> Codepoints(const std::string& utf8) const {
        std::vector<std::uint32_t> out;
        for (std::size_t i = 0; i < utf8.size();) {
            const unsigned char lead = static_cast<unsigned char>(utf8[i]);
            std::size_t length = 1;
            std::uint32_t cp = lead;
            if (lead >= 0xF0) { length = 4; cp = lead & 0x07; }
            else if (lead >= 0xE0) { length = 3; cp = lead & 0x0F; }
            else if (lead >= 0xC0) { length = 2; cp = lead & 0x1F; }
            for (std::size_t k = 1; k < length && i + k < utf8.size(); ++k)
                cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
            out.push_back(cp);
            i += length;
        }
        return out;
    }

    float Width(const std::vector<std::uint32_t>& cps, float px, float tracking) const {
        const float scale = stbtt_ScaleForMappingEmToPixels(&info, px);
        float width = 0;
        for (std::uint32_t cp : cps) {
            int advance = 0, bearing = 0;
            stbtt_GetCodepointHMetrics(&info, int(cp), &advance, &bearing);
            width += advance * scale + tracking;
        }
        return width;
    }

    // Draws the text with its baseline at y and returns the pen's end position.
    float Draw(Canvas& canvas, const std::string& utf8, float px, float x, float baseline,
               Color color, float tracking = 0.0f) const {
        const float scale = stbtt_ScaleForMappingEmToPixels(&info, px);
        float pen = x;
        for (std::uint32_t cp : Codepoints(utf8)) {
            int advance = 0, bearing = 0;
            stbtt_GetCodepointHMetrics(&info, int(cp), &advance, &bearing);
            int w = 0, h = 0, xoff = 0, yoff = 0;
            unsigned char* bitmap = stbtt_GetCodepointBitmap(&info, scale, scale, int(cp), &w, &h,
                                                             &xoff, &yoff);
            for (int j = 0; j < h; ++j) {
                for (int i = 0; i < w; ++i) {
                    const float coverage = bitmap[j * w + i] / 255.0f;
                    canvas.Blend(int(std::lround(pen)) + xoff + i, int(std::lround(baseline)) + yoff + j,
                                 {color.r, color.g, color.b, color.a * coverage});
                }
            }
            stbtt_FreeBitmap(bitmap, nullptr);
            pen += advance * scale + tracking;
        }
        return pen;
    }

    // Greedy word wrap at max_width; a single word wider than the column stays on its own line.
    std::vector<std::string> Wrap(const std::string& utf8, float px, float max_width) const {
        std::vector<std::string> lines;
        std::string line;
        std::size_t start = 0;
        while (start <= utf8.size()) {
            const std::size_t space = utf8.find(' ', start);
            const std::string word = utf8.substr(start, space == std::string::npos ? std::string::npos : space - start);
            const std::string candidate = line.empty() ? word : line + " " + word;
            if (!line.empty() && Width(Codepoints(candidate), px, 0) > max_width) {
                lines.push_back(line);
                line = word;
            } else {
                line = candidate;
            }
            if (space == std::string::npos) break;
            start = space + 1;
        }
        if (!line.empty()) lines.push_back(line);
        return lines;
    }
};

inline std::array<float, 3> Lerp(std::array<float, 3> a, std::array<float, 3> b, float t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}

} // namespace detail

struct Input {
    std::vector<std::uint8_t> cover_rgba;
    int cover_width = 0;
    int cover_height = 0;
    Igdb::Facts facts;
    int index = 0;
    int total = 0;
    std::vector<std::uint8_t> font;
};

// The card: 1920x1080 RGBA8 for loading_texture.h, or empty when the font or the cover is unusable.
inline std::vector<std::uint8_t> Compose(const Input& in) {
    using namespace detail;
    const Font font(in.font);
    const std::size_t cover_bytes =
        std::size_t(in.cover_width) * std::size_t(in.cover_height) * 4;
    if (!font.ok || in.cover_width <= 0 || in.cover_height <= 0 || in.cover_rgba.size() != cover_bytes)
        return {};
    const int width = int(LoadingTexture::kWidth), height = int(LoadingTexture::kHeight);
    Canvas canvas(width, height);
    const Cover cover{in.cover_rgba, in.cover_width, in.cover_height};

    for (int y = 0; y < height; ++y) {
        const float t = float(y) / float(height - 1);
        for (int x = 0; x < width; ++x)
            canvas.Blend(x, y, {0.09f + 0.05f * t, 0.07f + 0.03f * t, 0.10f + 0.06f * t, 1.0f});
    }

    // The case: a light spine insert on the left edge, the front in red-tinted plastic on the right.
    const Pt spine[4] = {{1150, 205}, {1200, 190}, {1200, 960}, {1150, 975}};
    DrawQuad(canvas, spine, [](double, double v) {
        const float shade = float(0.94 - 0.10 * v);
        return Color{shade, shade * 0.97f, shade * 0.98f, 0.96f};
    });

    const Pt front[4] = {{1200, 190}, {1640, 140}, {1640, 900}, {1200, 960}};
    // The cover window keeps the cover's 3:4 proportion, centred in the front, between the band and the foot.
    constexpr double kWindowU0 = 0.08, kWindowU1 = 0.92;
    constexpr double kWindowV0 = 0.235, kWindowV1 = 0.875;
    constexpr double kBandV = 0.10;
    DrawQuad(canvas, front, [&](double u, double v) {
        const bool rim = u < 0.008 || u > 0.992 || v < 0.006 || v > 0.994;
        if (rim) return Color{0.95f, 0.72f, 0.78f, 0.85f};
        if (v < kBandV) return Color{0.45f, 0.04f, 0.09f, 1.0f};
        const float glow = float(0.10 * (1.0 - u));
        if (u >= kWindowU0 && u <= kWindowU1 && v >= kWindowV0 && v <= kWindowV1) {
            const auto c = cover.Sample((u - kWindowU0) / (kWindowU1 - kWindowU0),
                                        (v - kWindowV0) / (kWindowV1 - kWindowV0));
            const auto tinted = Lerp(c, {0.55f, 0.04f, 0.08f}, 0.18f);
            return Color{tinted[0] + glow, tinted[1], tinted[2], 1.0f};
        }
        return Color{0.62f + glow, 0.07f, 0.12f, 0.92f};
    });

    font.Draw(canvas, "SWITCH", 30, 1420 - font.Width(font.Codepoints("SWITCH"), 30, 4) / 2, 210, Color{0.97f, 0.96f, 0.97f, 1.0f}, 4);

    // The left column's dark scrim, then the lettering on it.
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < 1040; ++x) {
            const float t = std::clamp((x - 880.0f) / 160.0f, 0.0f, 1.0f);
            canvas.Blend(x, y, {0.0f, 0.0f, 0.0f, 0.78f * (1.0f - t * t * (3 - 2 * t))});
        }
    }

    const Color white{0.97f, 0.96f, 0.97f, 1.0f};
    const Color label{kLabelColor[0] / 255.0f, kLabelColor[1] / 255.0f, kLabelColor[2] / 255.0f, 1.0f};
    const float kLeft = 120, kValueX = 420, kLineHeight = 40, kRowGap = 12;

    float y = 330;
    if (!in.facts.title.empty()) {
        for (const std::string& line : font.Wrap(in.facts.title, kTitlePx, 800)) {
            font.Draw(canvas, line, kTitlePx, kLeft, y, white);
            y += 64;
        }
        y += 6;
    }
    for (const Row& row : FactRows(in.facts)) {
        const auto lines = font.Wrap(row.value, kValuePx, 560);
        font.Draw(canvas, row.label, kLabelPx, kLeft, y, label, 1.5f);
        for (std::size_t k = 0; k < lines.size(); ++k)
            font.Draw(canvas, lines[k], kValuePx, kValueX, y + float(k) * kLineHeight, white);
        y += float(std::max<std::size_t>(1, lines.size())) * kLineHeight + kRowGap;
    }

    const std::string count = CollectionText(in.index, in.total);
    if (!count.empty()) {
        font.Draw(canvas, "DA SUA COLEÇÃO", kLabelPx, kLeft, 190, label, 1.5f);
        font.Draw(canvas, count, kCountPx, kLeft, 245, white);
    }

    return canvas.ToRgba();
}

} // namespace Eden::LoadingCard
