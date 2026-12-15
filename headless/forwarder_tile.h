// SPDX-License-Identifier: GPL-3.0-or-later
// A home screen tile that starts EglantinePS5 on one game, in the PS5 Forwarder Format v1
// (heydemoura/ps5-forwarder-format, SPEC.md). File I/O and the forwarder rules live here, not in the view.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::Forwarder {

inline constexpr std::string_view kTarget = "PPSA98515";
inline constexpr std::string_view kFormat = "ps5-forwarder/1";
inline constexpr std::string_view kHomebrewRoot = "/data/homebrew";
// Reserved by heydemoura/ps5-forwarder-format registry/targets.json at 22e8762.
inline constexpr std::string_view kReservedTitleIds[] = {"PPSA99008", "PPSA99764", "PPSA99203",
                                                         "PPSA50011", "PPSA00000"};
inline constexpr int kFirstTitleNumber = 99200;
inline constexpr int kLastTitleNumber = 99899;

std::string ForwarderJson(std::string_view rom, std::string_view creator);
std::string ParamJson(std::string_view title_id, std::string_view name);
std::string FirstFreeTitleId(const std::vector<std::string> &taken);
bool IsForwarderFor(std::string_view forwarder_json, std::string_view rom);
std::string ScaleToPng512(const std::uint8_t *rgba, int width, int height);
// The game's cover (an uncompressed TGA, as the library writes it) as a 512x512 PNG; empty if unreadable.
std::string CoverPng(const std::string &tga_path);
// A 512x512 PNG for a game without cover art.
std::string PlaceholderPng();

// Builds the folder beside its place and renames it in one step. Returns the new title ID, or an
// empty string when the folder could not be made.
std::string Create(const std::string &root, const std::string &template_dir, std::string_view rom,
                   std::string_view name, std::string_view creator, std::string_view png);
bool Exists(const std::string &root, std::string_view rom);
// Removes the forwarders of that game. Returns how many folders were removed.
int Remove(const std::string &root, std::string_view rom);
// Removes the forwarders whose game is not in live_roms, naming each removed folder to log.
int SweepOrphans(const std::string &root, const std::vector<std::string> &live_roms,
                 const std::function<void(const std::string &)> &log);

} // namespace Eden::Forwarder
