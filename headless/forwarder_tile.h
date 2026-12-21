// SPDX-License-Identifier: GPL-3.0-or-later
// A home screen tile that starts EglantinePS5 on one game, in the PS5 Forwarder Format v1
// (heydemoura/ps5-forwarder-format, SPEC.md). File I/O and the forwarder rules live here, not in the view.
#pragma once
#include <cstddef>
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
// Where the console registers an installed tile, one folder per title ID.
inline constexpr std::string_view kAppsRoot = "/user/app";
inline constexpr int kFirstTitleNumber = 99200;
inline constexpr int kLastTitleNumber = 99899;

// The stable key of a game's ROM path: the file name of a plain game file, or "<folder>.dir"
// for an extracted game folder (.../<Game>/exefs/main, .../<Game>/base/, .../<Game>/updates/<n>/).
// Trailing slashes are ignored; any other path gives its last name.
// Inline so a native launcher build without the forwarder files (main.cpp) uses the same rule.
inline std::string KeyOf(std::string_view rom)
{
    std::vector<std::string_view> parts;
    for (std::size_t i = 0; i < rom.size();)
    {
        while (i < rom.size() && rom[i] == '/')
            ++i;
        const std::size_t start = i;
        while (i < rom.size() && rom[i] != '/')
            ++i;
        if (i > start)
            parts.push_back(rom.substr(start, i - start));
    }
    if (parts.empty())
        return {};
    const auto is_version = [](std::string_view name) {
        if (name.empty())
            return false;
        for (const char c : name)
            if (c < '0' || c > '9')
                return false;
        return true;
    };
    std::size_t count = parts.size();
    bool extracted = false;
    // .../<Game>/exefs/main
    if (count >= 2 && parts[count - 2] == "exefs" && parts[count - 1] == "main")
    {
        count -= 2;
        extracted = true;
    }
    // .../<Game>/base/, .../<Game>/updates/<n>/ and their exefs/main.
    if (count >= 1 && parts[count - 1] == "base")
    {
        --count;
        extracted = true;
    }
    else if (count >= 2 && parts[count - 2] == "updates" && is_version(parts[count - 1]))
    {
        count -= 2;
        extracted = true;
    }
    if (!extracted || count == 0)
        return std::string{parts.back()};
    return std::string{parts[count - 1]} + ".dir";
}
// The source tag of a game outside roms/, from the format the library gives it ("USB NSP",
// "NFS DIR", "NTFS NSP"): "USB", "NFS" or "NTFS". Empty for a game in roms/. A tile with a source
// is never swept as an orphan.
inline std::string SourceTag(std::string_view format)
{
    for (const char *label : {"USB", "NFS", "NTFS"})
    {
        const std::string prefix = std::string{label} + " ";
        if (format.starts_with(prefix))
            return label;
    }
    return {};
}
// The source tags a tile of a game outside roms/ ("USB", "NFS" or "NTFS"); it is empty for a game in roms/.
std::string ForwarderJson(std::string_view rom, std::string_view creator, std::string_view source = {});
std::string ParamJson(std::string_view title_id, std::string_view name);
std::string FirstFreeTitleId(const std::vector<std::string> &taken);
// True when the forwarder starts a game with the same KeyOf as rom.
bool IsForwarderFor(std::string_view forwarder_json, std::string_view rom);
std::string ScaleToPng512(const std::uint8_t *rgba, int width, int height);
// The game's cover (an uncompressed TGA, as the library writes it) as a 512x512 PNG; empty if unreadable.
std::string CoverPng(const std::string &tga_path);
// A 512x512 PNG for a game without cover art.
std::string PlaceholderPng();

// Builds the folder beside its place and renames it in one step. Returns the new title ID, or an
// empty string when the folder could not be made.
std::string Create(const std::string &root, const std::string &template_dir, std::string_view rom,
                   std::string_view name, std::string_view creator, std::string_view png,
                   std::string_view source = {});
bool Exists(const std::string &root, std::string_view rom);
// True when the game's folder exists and the console registered it: /user/app/<TITLE_ID> exists.
// After the owner removes the tile from the Home, the folder stays and the registration is gone.
// When apps_root cannot be read as a directory, or a check fails, the folder alone decides.
bool Registered(const std::string &root, std::string_view rom, const std::string &apps_root = std::string{kAppsRoot});
// Removes the forwarders of that game. Returns how many folders were removed.
int Remove(const std::string &root, std::string_view rom);
// Removes the forwarders whose game is not in live_roms, naming each removed folder to log.
// A tile tagged with a source (USB, NFS or NTFS) is never removed. With complete false or an
// empty live list, nothing is removed: an incomplete scan cannot tell a gone game from a
// missing one.
int SweepOrphans(const std::string &root, const std::vector<std::string> &live_roms,
                 const std::function<void(const std::string &)> &log, bool complete = true);

} // namespace Eden::Forwarder
