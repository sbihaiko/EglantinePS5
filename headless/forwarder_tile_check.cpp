// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the home screen forwarder (forwarder_tile.h): forwarder.json and param.json as the
// PS5 Forwarder Format v1 writes them, the title ID choice, the game's cover as a PNG, one game's
// folder written and removed, and the sweep of folders whose game is gone.
#include "forwarder_tile.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace Eden::Forwarder;

namespace {

std::string Slurp(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void Spit(const fs::path &path, const std::string &bytes)
{
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << bytes;
}

std::string Bytes(std::size_t count, int step)
{
    std::string bytes;
    for (std::size_t i = 0; i < count; ++i)
        bytes.push_back(static_cast<char>(static_cast<unsigned char>(i * step)));
    return bytes;
}

std::uint32_t Be32(const std::string &bytes, std::size_t at)
{
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 2])) << 8) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + 3]));
}

// Output of upstream psfwd_param_json() (heydemoura/ps5-forwarder-format at 22e8762) for
// PPSA99231 named "Zelda".
const std::string kParamGolden = R"PARAM({
  "ageLevel": {
    "default": 0
  },
  "applicationCategoryType": 0,
  "applicationDrmType": "free",
  "attribute": 0,
  "attribute2": 0,
  "attribute3": 0,
  "conceptId": "99231",
  "contentBadgeType": 1,
  "contentId": "UP9000-PPSA99231_00-PS5FORWARDER0000",
  "contentVersion": "01.000.000",
  "downloadDataSize": 256,
  "gameIntent": {
    "permittedIntents": [
      {
        "intentType": "launchActivity"
      }
    ]
  },
  "localizedParameters": {
    "defaultLanguage": "en-US",
    "en-US": {
      "titleName": "Zelda"
    }
  },
  "masterVersion": "01.00",
  "pubtools": {
    "creationDate": "2026-08-22 00:00:00",
    "loudnessSnd0": "-28.00",
    "toolVersion": "2.00"
  },
  "requiredSystemSoftwareVersion": "0x0000000000000000",
  "sdkVersion": "0x0000000000000000",
  "titleId": "PPSA99231",
  "versionFileUri": ""
}
)PARAM";

void CheckForwarderJson()
{
    const std::string json = ForwarderJson("Zelda.nsp", "EglantinePS5 1.2.3");
    assert(json == R"({"format":"ps5-forwarder/1","target":"PPSA98515","args":["--rom","Zelda.nsp"],"creator":"EglantinePS5 1.2.3"})");
    assert(IsForwarderFor(json, "Zelda.nsp"));
    assert(!IsForwarderFor(json, "Mario.nsp"));
    assert(!IsForwarderFor(R"({"format":"ps5-forwarder/1","target":"PPSA99008","args":["--rom","Zelda.nsp"]})", "Zelda.nsp"));
    assert(!IsForwarderFor(R"({"target":"PPSA98515","args":["--exit-after-game","Zelda.nsp"]})", "Zelda.nsp"));
    assert(!IsForwarderFor("not json", "Zelda.nsp"));
    assert(IsForwarderFor(R"({"target":"PPSA98515","args":["--rom","Zelda.nsp","--exit-after-game"],"unknown":{"a":[1,true,null]}})", "Zelda.nsp"));
}

void CheckParamJson()
{
    assert(ParamJson("PPSA99231", "Zelda") == kParamGolden);
}

void CheckTitleIds()
{
    assert(FirstFreeTitleId({}) == "PPSA99200");
    assert(FirstFreeTitleId({"PPSA99200", "PPSA99201"}) == "PPSA99202");
    // PPSA99203 is the PS5SX2 registry entry: it is skipped.
    assert(FirstFreeTitleId({"PPSA99200", "PPSA99201", "PPSA99202"}) == "PPSA99204");
    std::vector<std::string> all;
    for (int n = 99200; n <= 99899; ++n)
        all.push_back("PPSA" + std::to_string(n));
    assert(FirstFreeTitleId(all).empty());
}

void CheckPng()
{
    std::vector<std::uint8_t> rgba(4 * 4 * 4);
    for (std::size_t i = 0; i < rgba.size(); i += 4)
    {
        rgba[i] = 200;
        rgba[i + 1] = 100;
        rgba[i + 2] = 50;
        rgba[i + 3] = 255;
    }
    const std::string png = ScaleToPng512(rgba.data(), 4, 4);
    assert(png.compare(0, 8, std::string("\x89PNG\r\n\x1a\n", 8)) == 0);
    assert(png.compare(12, 4, "IHDR") == 0);
    assert(Be32(png, 16) == 512 && Be32(png, 20) == 512);
    assert(static_cast<unsigned char>(png[24]) == 8 && static_cast<unsigned char>(png[25]) == 2);
    // The first scaled pixel keeps the source color.
    assert(static_cast<unsigned char>(png[49]) == 200 && static_cast<unsigned char>(png[50]) == 100 &&
           static_cast<unsigned char>(png[51]) == 50);
    assert(png.compare(png.size() - 8, 4, "IEND") == 0);
    assert(Be32(png, png.size() - 4) == 0xAE426082u);

    const std::string placeholder = PlaceholderPng();
    assert(placeholder.compare(0, 8, std::string("\x89PNG\r\n\x1a\n", 8)) == 0);
    assert(Be32(placeholder, 16) == 512 && Be32(placeholder, 20) == 512);
    assert(placeholder.compare(placeholder.size() - 8, 4, "IEND") == 0);
}

void CheckCoverPng()
{
    const fs::path base = fs::temp_directory_path() / ("forwarder-cover-" + std::to_string(getpid()));
    fs::remove_all(base);
    fs::create_directories(base);

    // A 4x4 uncompressed TGA, 32 bits per pixel, top-left origin, BGRA pixels, as metadata_bridge writes it.
    std::string tga(18, '\0');
    tga[2] = 2;
    tga[12] = 4;
    tga[14] = 4;
    tga[16] = 32;
    tga[17] = 0x28;
    for (int i = 0; i < 16; ++i)
    {
        tga.push_back(10);
        tga.push_back(20);
        tga.push_back(30);
        tga.push_back(static_cast<char>(255));
    }
    Spit(base / "cover.tga", tga);

    const std::string png = CoverPng((base / "cover.tga").string());
    assert(png.compare(0, 8, std::string("\x89PNG\r\n\x1a\n", 8)) == 0);
    assert(Be32(png, 16) == 512 && Be32(png, 20) == 512);
    // Blue 10, green 20, red 30 in the TGA become red 30, green 20, blue 10 in the PNG.
    assert(static_cast<unsigned char>(png[49]) == 30 && static_cast<unsigned char>(png[50]) == 20 &&
           static_cast<unsigned char>(png[51]) == 10);

    assert(CoverPng((base / "missing.tga").string()).empty());

    fs::remove_all(base);
}

void CheckWriteRemoveSweep()
{
    const fs::path base = fs::temp_directory_path() / ("forwarder-check-" + std::to_string(getpid()));
    fs::remove_all(base);
    const fs::path root = base / "homebrew";
    const fs::path tmpl = base / "template";
    const std::string eboot = Bytes(4096, 37);
    const std::string libc = Bytes(3000, 91);
    Spit(tmpl / "eboot.bin", eboot);
    Spit(tmpl / "sce_module" / "libc.prx", libc);
    fs::create_directories(root);
    const std::string icon = "\x89PNG-icon-bytes";

    const std::string zelda = Create(root.string(), tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", icon);
    assert(zelda == "PPSA99200");
    assert(Slurp(root / zelda / "eboot.bin") == eboot);
    assert(Slurp(root / zelda / "sce_module" / "libc.prx") == libc);
    assert(Slurp(root / zelda / "forwarder.json") == ForwarderJson("Zelda.nsp", "EglantinePS5 1.2.3"));
    assert(Slurp(root / zelda / "sce_sys" / "param.json") == ParamJson(zelda, "Zelda"));
    assert(Slurp(root / zelda / "sce_sys" / "icon0.png") == icon);
    assert(Exists(root.string(), "Zelda.nsp"));
    assert(!Exists(root.string(), "Mario.nsp"));

    // The same game again keeps the folder it has.
    assert(Create(root.string(), tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", icon) == zelda);

    const std::string mario = Create(root.string(), tmpl.string(), "Mario.nsp", "Mario", "EglantinePS5 1.2.3", icon);
    assert(mario == "PPSA99201");
    for (const auto &entry : fs::directory_iterator(root))
        assert(entry.path().filename().string().front() != '.');

    // Another emulator's forwarder, and a folder that is no forwarder: neither is ours to touch.
    Spit(root / "PPSA99300" / "forwarder.json", R"({"format":"ps5-forwarder/1","target":"PPSA99008","args":["--rom","Gone.nsp"]})");
    Spit(root / "PPSA99301" / "readme.txt", "not a forwarder");

    assert(Remove(root.string(), "Zelda.nsp") == 1);
    assert(!fs::exists(root / zelda));
    assert(fs::exists(root / mario));
    assert(fs::exists(root / "PPSA99300"));
    assert(fs::exists(root / "PPSA99301"));

    // The game's file is gone from the library: its folder goes, the others stay, and the log
    // names the folder it removed.
    const std::string zelda_again = Create(root.string(), tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", icon);
    assert(zelda_again == "PPSA99200");
    std::vector<std::string> logged;
    const int removed = SweepOrphans(root.string(), {"Zelda.nsp"}, [&](const std::string &line) { logged.push_back(line); });
    assert(removed == 1);
    assert(!fs::exists(root / mario));
    assert(fs::exists(root / zelda_again));
    assert(fs::exists(root / "PPSA99300"));
    assert(fs::exists(root / "PPSA99301"));
    assert(logged.size() == 1 && logged[0].find("PPSA99201") != std::string::npos);

    fs::remove_all(base);
}

void CheckSweepMatchesBasename()
{
    const fs::path base = fs::temp_directory_path() / ("forwarder-basename-" + std::to_string(getpid()));
    fs::remove_all(base);
    const fs::path root = base / "homebrew";
    const auto put = [&](const std::string &id, const std::string &rom) {
        Spit(root / id / "forwarder.json", ForwarderJson(rom, "EglantinePS5 1.2.3"));
    };

    // A reinstall, a reboot or a changed assets folder moves the library path: the shortcut stays
    // when the game's file name is still there. A game the player removed loses its shortcut.
    put("PPSA99310", "/data/eglantineps5/roms/Zelda.nsp");
    put("PPSA99311", "/data/eglantineps5/roms/Gone.nsp");
    std::vector<std::string> logged;
    const int removed = SweepOrphans(root.string(), {"/mnt/usb0/eden/roms/Zelda.nsp"},
                                     [&](const std::string &line) { logged.push_back(line); });
    assert(removed == 1);
    assert(fs::exists(root / "PPSA99310"));
    assert(!fs::exists(root / "PPSA99311"));
    assert(logged.size() == 1 && logged[0].find("PPSA99311") != std::string::npos);

    // Two ROMs with the same file name in different folders: a live file with that name keeps
    // the shortcut, because a stale path cannot tell which folder still holds the game.
    put("PPSA99312", "/data/eglantineps5/roms/old/Shared.nsp");
    put("PPSA99313", "/data/eglantineps5/roms/other/Shared.nsp");
    assert(SweepOrphans(root.string(),
                        {"/mnt/usb0/eden/roms/Zelda.nsp", "/mnt/usb0/eden/roms/a/Shared.nsp",
                         "/mnt/usb0/eden/roms/b/Shared.nsp"},
                        [&](const std::string &) {}) == 0);
    assert(fs::exists(root / "PPSA99312"));
    assert(fs::exists(root / "PPSA99313"));

    // With no live file of that name, both duplicate-name shortcuts are orphans.
    assert(SweepOrphans(root.string(), {"/mnt/usb0/eden/roms/Zelda.nsp"}, [&](const std::string &) {}) == 2);
    assert(!fs::exists(root / "PPSA99312"));
    assert(!fs::exists(root / "PPSA99313"));
    assert(fs::exists(root / "PPSA99310"));

    fs::remove_all(base);
}

} // namespace

int main()
{
    CheckForwarderJson();
    CheckParamJson();
    CheckTitleIds();
    CheckPng();
    CheckCoverPng();
    CheckWriteRemoveSweep();
    CheckSweepMatchesBasename();
    std::puts("forwarder tile check passed");
    return 0;
}
