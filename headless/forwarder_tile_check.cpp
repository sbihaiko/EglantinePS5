// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the home screen forwarder (forwarder_tile.h): forwarder.json and param.json as the
// PS5 Forwarder Format v1 writes them, the stable ROM key in forwarder.json and in the sweep, the
// title ID choice, the game's cover as a PNG, one game's folder written and removed, and the sweep
// of folders whose game is gone.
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

struct Fixture
{
    fs::path base;
    fs::path root;
    fs::path tmpl;
    std::string icon = "\x89PNG-icon-bytes";

    explicit Fixture(const char *name)
        : base(fs::temp_directory_path() / (std::string{name} + "-" + std::to_string(getpid()))),
          root(base / "homebrew"), tmpl(base / "template")
    {
        fs::remove_all(base);
        Spit(tmpl / "eboot.bin", Bytes(4096, 37));
        Spit(tmpl / "sce_module" / "libc.prx", Bytes(3000, 91));
        fs::create_directories(root);
    }
    ~Fixture() { fs::remove_all(base); }
};

void CheckKeyOf()
{
    // A plain game file gives its name; a legacy extracted folder gives <folder>.dir. A trailing
    // slash is normalized before the name check (base/ and updates/65536/ end in no file name).
    assert(KeyOf("/x/Zelda/exefs/main") == "Zelda.dir");
    assert(KeyOf("/x/Zelda/base/") == "Zelda.dir");
    assert(KeyOf("/x/Zelda/base") == "Zelda.dir");
    assert(KeyOf("/x/Zelda/updates/65536/") == "Zelda.dir");
    assert(KeyOf("/x/Zelda/updates/65536") == "Zelda.dir");
    assert(KeyOf("/x/Zelda/base/exefs/main") == "Zelda.dir");
    assert(KeyOf("/x/Zelda/updates/65536/exefs/main") == "Zelda.dir");
    assert(KeyOf("/x/Mario/exefs/main") == "Mario.dir");
    assert(KeyOf("/a/roms/Zelda.nsp") == "Zelda.nsp");
    assert(KeyOf("Zelda.nsp") == "Zelda.nsp");
    assert(KeyOf("Zelda.dir") == "Zelda.dir");
    assert(KeyOf("/x/Zelda.nsp/") == "Zelda.nsp");
    assert(KeyOf("").empty());
}

void CheckCreateKey()
{
    Fixture f{"forwarder-key-check"};
    // Create writes the stable key, never the absolute path, into forwarder.json.
    const std::string zelda = Create(f.root.string(), f.tmpl.string(), "/data/eglantineps5/roms/Zelda.nsp",
                                     "Zelda", "EglantinePS5 1.2.3", f.icon);
    assert(zelda == "PPSA99200");
    const std::string zelda_json = Slurp(f.root / zelda / "forwarder.json");
    assert(zelda_json == ForwarderJson("Zelda.nsp", "EglantinePS5 1.2.3"));
    assert(zelda_json.find("\"--rom\",\"Zelda.nsp\"") != std::string::npos);

    const std::string mario = Create(f.root.string(), f.tmpl.string(), "/x/Mario/exefs/main", "Mario",
                                     "EglantinePS5 1.2.3", f.icon);
    assert(mario == "PPSA99201");
    const std::string mario_json = Slurp(f.root / mario / "forwarder.json");
    assert(mario_json == ForwarderJson("Mario.dir", "EglantinePS5 1.2.3"));
    assert(mario_json.find("\"--rom\",\"Mario.dir\"") != std::string::npos);
}

void CheckLegacyAbsolutePath()
{
    Fixture f{"forwarder-legacy-check"};
    // A tile of an earlier version stored the absolute ROM path.
    const std::string legacy = "PPSA99200";
    Spit(f.root / legacy / "forwarder.json",
         R"({"format":"ps5-forwarder/1","target":"PPSA98515","args":["--rom","/a/roms/Zelda.nsp"],"creator":"EglantinePS5 1.0.0"})");
    assert(Exists(f.root.string(), "Zelda.nsp"));
    assert(Exists(f.root.string(), "/b/roms/Zelda.nsp"));
    assert(!Exists(f.root.string(), "Mario.nsp"));
    // Creating the game again finds that folder: there is no duplicate, and the JSON is rewritten
    // with the stable key.
    assert(Create(f.root.string(), f.tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", f.icon) == legacy);
    assert(Slurp(f.root / legacy / "forwarder.json") == ForwarderJson("Zelda.nsp", "EglantinePS5 1.2.3"));
    assert(Create(f.root.string(), f.tmpl.string(), "/b/roms/Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", f.icon) ==
           legacy);
    assert(Slurp(f.root / legacy / "forwarder.json") == ForwarderJson("Zelda.nsp", "EglantinePS5 1.2.3"));
    std::size_t folders = 0;
    for (const auto &entry : fs::directory_iterator(f.root))
        if (entry.is_directory())
            ++folders;
    assert(folders == 1);
    // Removing by the old absolute path removes the legacy tile.
    assert(Remove(f.root.string(), "/a/roms/Zelda.nsp") == 1);
    assert(!fs::exists(f.root / legacy));
    // A legacy tile of another game is matched by its key too.
    Spit(f.root / "PPSA99201" / "forwarder.json", ForwarderJson("/a/roms/Link.nsp", "EglantinePS5 1.0.0"));
    assert(Remove(f.root.string(), "Link.nsp") == 1);
    assert(!fs::exists(f.root / "PPSA99201"));
}

void CheckExtractedFoldersDistinct()
{
    Fixture f{"forwarder-folders-check"};
    const std::string zelda = Create(f.root.string(), f.tmpl.string(), "/x/Zelda/exefs/main", "Zelda",
                                     "EglantinePS5 1.2.3", f.icon);
    const std::string mario = Create(f.root.string(), f.tmpl.string(), "/y/Mario/exefs/main", "Mario",
                                     "EglantinePS5 1.2.3", f.icon);
    assert(zelda == "PPSA99200" && mario == "PPSA99201");
    const std::string zelda_json = Slurp(f.root / zelda / "forwarder.json");
    const std::string mario_json = Slurp(f.root / mario / "forwarder.json");
    assert(zelda_json == ForwarderJson("Zelda.dir", "EglantinePS5 1.2.3"));
    assert(mario_json == ForwarderJson("Mario.dir", "EglantinePS5 1.2.3"));
    assert(!IsForwarderFor(zelda_json, "/y/Mario/exefs/main"));
    assert(IsForwarderFor(zelda_json, "/z/Other/Zelda/exefs/main"));
    // The live list has Zelda only: the sweep removes Mario's folder and keeps Zelda's.
    std::vector<std::string> logged;
    const int removed = SweepOrphans(f.root.string(), {"Zelda.dir"},
                                     [&](const std::string &line) { logged.push_back(line); });
    assert(removed == 1);
    assert(fs::exists(f.root / zelda));
    assert(!fs::exists(f.root / mario));
    assert(logged.size() == 1 && logged[0].find(mario) != std::string::npos);
}

void CheckIncompleteSweep()
{
    Fixture f{"forwarder-incomplete-check"};
    const std::string zelda = Create(f.root.string(), f.tmpl.string(), "Zelda.nsp", "Zelda",
                                     "EglantinePS5 1.2.3", f.icon);
    assert(zelda == "PPSA99200");
    std::vector<std::string> logged;
    const auto log = [&](const std::string &line) { logged.push_back(line); };
    // An empty live set is a scan that did not finish: nothing is removed.
    assert(SweepOrphans(f.root.string(), {}, log) == 0);
    assert(fs::exists(f.root / zelda));
    // A list with no usable game key is the same.
    assert(SweepOrphans(f.root.string(), {"", "/"}, log) == 0);
    assert(fs::exists(f.root / zelda));
    // An incomplete scan keeps every tile even when the list names another game.
    assert(SweepOrphans(f.root.string(), {"Mario.nsp"}, log, false) == 0);
    assert(fs::exists(f.root / zelda));
    assert(logged.empty());
    // A complete scan with the game gone removes it.
    assert(SweepOrphans(f.root.string(), {"Mario.nsp"}, log, true) == 1);
    assert(!fs::exists(f.root / zelda));
}

void CheckSourceTile()
{
    Fixture f{"forwarder-source-check"};
    const std::string usb = Create(f.root.string(), f.tmpl.string(), "/mnt/usb0/games/Zelda.nsp", "Zelda",
                                   "EglantinePS5 1.2.3", f.icon, "USB");
    assert(usb == "PPSA99200");
    const std::string json = Slurp(f.root / usb / "forwarder.json");
    assert(json == ForwarderJson("Zelda.nsp", "EglantinePS5 1.2.3", "USB"));
    assert(json.find("\"source\":\"USB\"") != std::string::npos);
    const std::string nfs = Create(f.root.string(), f.tmpl.string(), "/nfs/nas/roms/Link.nsp", "Link",
                                   "EglantinePS5 1.2.3", f.icon, "NFS");
    const std::string ntfs = Create(f.root.string(), f.tmpl.string(), "/ntfs/disk/games/Samus.nsp", "Samus",
                                    "EglantinePS5 1.2.3", f.icon, "NTFS");
    assert(nfs == "PPSA99201" && ntfs == "PPSA99202");
    // The library does not see USB/NFS/NTFS games every time: their tiles stay.
    std::vector<std::string> logged;
    const auto log = [&](const std::string &line) { logged.push_back(line); };
    assert(SweepOrphans(f.root.string(), {"Mario.nsp"}, log) == 0);
    assert(fs::exists(f.root / usb) && fs::exists(f.root / nfs) && fs::exists(f.root / ntfs));
    assert(logged.empty());
    // A local tile of a game that is gone is still removed beside them.
    const std::string local = Create(f.root.string(), f.tmpl.string(), "Kirby.nsp", "Kirby",
                                     "EglantinePS5 1.2.3", f.icon);
    assert(!local.empty());
    assert(SweepOrphans(f.root.string(), {"Mario.nsp"}, log) == 1);
    assert(fs::exists(f.root / usb) && fs::exists(f.root / nfs) && fs::exists(f.root / ntfs));
    assert(!fs::exists(f.root / local));
    assert(logged.size() == 1 && logged[0].find(local) != std::string::npos);
    // Removing the shortcut by hand still removes a tile with a source tag.
    assert(Remove(f.root.string(), "Zelda.nsp") == 1);
    assert(!fs::exists(f.root / usb));
}

void CheckLegacySourceTiles()
{
    Fixture f{"forwarder-legacy-source-check"};
    // A tile from before the source tag holds the absolute path on the disk or share, with no tag.
    const char *ids[] = {"PPSA99200", "PPSA99201", "PPSA99202"};
    const char *roms[] = {"/mnt/usb0/games/Zelda.nsp", "/nfs/nas/roms/Link.nsp", "/ntfs/disk/games/Samus.nsp"};
    const char *keys[] = {"Zelda.nsp", "Link.nsp", "Samus.nsp"};
    const char *sources[] = {"USB", "NFS", "NTFS"};
    for (int i = 0; i < 3; ++i)
        Spit(f.root / ids[i] / "forwarder.json", ForwarderJson(roms[i], "EglantinePS5 1.0.0"));
    // A complete sweep keeps every untagged tile whose path is on a USB drive, NFS share or NTFS disk.
    std::vector<std::string> logged;
    const auto log = [&](const std::string &line) { logged.push_back(line); };
    assert(SweepOrphans(f.root.string(), {"Mario.nsp"}, log) == 0);
    for (const char *id : ids)
        assert(fs::exists(f.root / id));
    assert(logged.empty());
    // Create finds each legacy tile by KeyOf, returns the same title ID and rewrites forwarder.json
    // with the stable key and the source tag.
    for (int i = 0; i < 3; ++i) {
        assert(Create(f.root.string(), f.tmpl.string(), keys[i], "Game", "EglantinePS5 1.2.3", f.icon, sources[i]) ==
               ids[i]);
        assert(Slurp(f.root / ids[i] / "forwarder.json") ==
               ForwarderJson(keys[i], "EglantinePS5 1.2.3", sources[i]));
        assert(fs::exists(f.root / ids[i]));
    }
    // After the migration the tagged tiles stay through another complete sweep.
    assert(SweepOrphans(f.root.string(), {"Mario.nsp"}, log) == 0);
    for (const char *id : ids)
        assert(fs::exists(f.root / id));
    assert(Remove(f.root.string(), "Link.nsp") == 1);
    assert(!fs::exists(f.root / "PPSA99201"));
}

void CheckExtractedLayouts()
{
    Fixture f{"forwarder-extracted-layout-check"};
    // Legacy tiles written with .../base/ and .../updates/<n>/ resolve to <folder>.dir.
    Spit(f.root / "PPSA99200" / "forwarder.json",
         R"({"format":"ps5-forwarder/1","target":"PPSA98515","args":["--rom","/a/roms/Zelda/base/"],"creator":"EglantinePS5 1.0.0"})");
    Spit(f.root / "PPSA99201" / "forwarder.json",
         R"({"format":"ps5-forwarder/1","target":"PPSA98515","args":["--rom","/a/roms/Mario/updates/65536/"],"creator":"EglantinePS5 1.0.0"})");
    Spit(f.root / "PPSA99202" / "forwarder.json",
         R"({"format":"ps5-forwarder/1","target":"PPSA98515","args":["--rom","/a/roms/Kirby/updates/65536/"],"creator":"EglantinePS5 1.0.0"})");
    assert(Exists(f.root.string(), "Zelda.dir"));
    assert(Exists(f.root.string(), "Mario.dir"));
    assert(Exists(f.root.string(), "/x/Other/Zelda/updates/65536/"));
    std::vector<std::string> logged;
    const auto log = [&](const std::string &line) { logged.push_back(line); };
    assert(SweepOrphans(f.root.string(), {"Zelda.dir", "Mario.dir"}, log) == 1);
    assert(fs::exists(f.root / "PPSA99200") && fs::exists(f.root / "PPSA99201"));
    assert(!fs::exists(f.root / "PPSA99202"));
    assert(logged.size() == 1 && logged[0].find("PPSA99202") != std::string::npos);
    // Create migrates both legacy layouts to the key and keeps the same title ID.
    assert(Create(f.root.string(), f.tmpl.string(), "/a/roms/Zelda/base/", "Zelda", "EglantinePS5 1.2.3", f.icon) ==
           "PPSA99200");
    assert(Slurp(f.root / "PPSA99200" / "forwarder.json") == ForwarderJson("Zelda.dir", "EglantinePS5 1.2.3"));
    assert(Create(f.root.string(), f.tmpl.string(), "/a/roms/Mario/updates/65536/", "Mario", "EglantinePS5 1.2.3",
                  f.icon) == "PPSA99201");
    assert(Slurp(f.root / "PPSA99201" / "forwarder.json") == ForwarderJson("Mario.dir", "EglantinePS5 1.2.3"));
    // A migrated extracted tile whose game left the live list is swept.
    assert(SweepOrphans(f.root.string(), {"Zelda.dir"}, log) == 1);
    assert(fs::exists(f.root / "PPSA99200") && !fs::exists(f.root / "PPSA99201"));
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

void CheckLibraryPin()
{
    // The library's pin action (#185): Options in the library creates the game's home screen tile
    // and removes it again. The tile on disk is the pin state: nothing else remembers it, so a
    // fresh read of the homebrew folder (a reload) sees the same state.
    Fixture f{"forwarder-library-pin"};
    const std::string file = "Moving Out 2 [010065D018172000].nsp";
    const std::string name = "Moving Out 2";
    const std::string creator = "EglantinePS5 1.000.004";

    // Not pinned: no tile for the game.
    assert(!Exists(f.root.string(), file));

    // Pin: the tile appears for that game, named by the game's name.
    const std::string id = Create(f.root.string(), f.tmpl.string(), file, name, creator, f.icon);
    assert(id == "PPSA99200");
    assert(Exists(f.root.string(), file));
    assert(Exists(f.root.string(), KeyOf(file)));
    assert(Slurp(f.root / id / "forwarder.json") == ForwarderJson(file, creator));
    assert(Slurp(f.root / id / "sce_sys" / "param.json") == ParamJson(id, name));
    // A reload reads the folder from disk again: the pin is still there, another game is not.
    assert(Exists(f.root.string(), file));
    assert(!Exists(f.root.string(), "Other.nsp"));

    // Pin again: the same tile, not a second one.
    assert(Create(f.root.string(), f.tmpl.string(), file, name, creator, f.icon) == id);
    int tiles = 0;
    for (const auto &entry : fs::directory_iterator(f.root))
        if (entry.is_directory() && entry.path().filename().string().rfind("PPSA99", 0) == 0)
            ++tiles;
    assert(tiles == 1);

    // Unpin: the tile goes and the game is no longer pinned.
    assert(Remove(f.root.string(), file) == 1);
    assert(!Exists(f.root.string(), file));
    assert(!fs::exists(f.root / id));
    assert(Remove(f.root.string(), file) == 0);

    // Pin again after the unpin makes a tile again.
    assert(Create(f.root.string(), f.tmpl.string(), file, name, creator, f.icon) == id);
    assert(Exists(f.root.string(), file));

    // A game outside roms/ carries its source tag in the tile, so a sweep never removes it.
    assert(SourceTag("USB NSP") == "USB");
    assert(SourceTag("NFS DIR") == "NFS");
    assert(SourceTag("NTFS XCI") == "NTFS");
    assert(SourceTag("NSP").empty() && SourceTag("NUP").empty() && SourceTag("").empty());
    assert(SourceTag("USBX NSP").empty() && SourceTag("NFS").empty());
    const std::string usb_file = "Unrailed! [010042C011476000].nsp";
    const std::string usb_format = "USB NSP";
    const std::string usb = Create(f.root.string(), f.tmpl.string(), usb_file, "Unrailed!", creator, f.icon,
                                   SourceTag(usb_format));
    assert(!usb.empty());
    assert(Slurp(f.root / usb / "forwarder.json") == ForwarderJson(usb_file, creator, "USB"));
    std::vector<std::string> logs;
    assert(SweepOrphans(f.root.string(), {file}, [&](const std::string &line) { logs.push_back(line); }) == 0);
    assert(fs::exists(f.root / usb) && fs::exists(f.root / id));
}

// The home screen shortcut is on only while the console still registers the tile.
void CheckRegistration()
{
    const fs::path base = fs::temp_directory_path() / ("forwarder-reg-" + std::to_string(getpid()));
    fs::remove_all(base);
    const fs::path root = base / "homebrew";
    const fs::path apps = base / "user-app";
    const fs::path tmpl = base / "template";
    Spit(tmpl / "eboot.bin", "eboot");
    Spit(tmpl / "sce_module" / "libc.prx", "libc");
    fs::create_directories(root);
    fs::create_directories(apps);
    const std::string r = root.string();
    const std::string a = apps.string();

    // None: no folder.
    assert(!Registered(r, "Zelda.nsp", a));
    // Folder only: the owner removed the tile from the Home.
    const std::string id = Create(r, tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", "png");
    assert(!id.empty() && Exists(r, "Zelda.nsp"));
    assert(!Registered(r, "Zelda.nsp", a));
    // Create again on the folder stays safe and keeps its title ID.
    assert(Create(r, tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", "png") == id);
    // Folder plus registration.
    fs::create_directories(apps / id);
    assert(Registered(r, "Zelda.nsp", a));
    assert(Registered(r, "/b/roms/Zelda.nsp", a));
    assert(!Registered(r, "Mario.nsp", a));
    // A stale folder and a live one share a ROM: the registered one decides.
    fs::copy(root / id, root / "PPSA99299", fs::copy_options::recursive);
    fs::remove_all(apps / id);
    fs::create_directories(apps / "PPSA99299");
    assert(Registered(r, "Zelda.nsp", a));
    fs::remove_all(root / "PPSA99299");
    fs::remove_all(apps / "PPSA99299");
    // Remove deletes an unregistered folder too.
    fs::remove_all(apps / id);
    assert(Remove(r, "Zelda.nsp") == 1);
    assert(!fs::exists(root / id));
    // An unreadable apps root falls back to the folder alone.
    assert(!Registered(r, "Zelda.nsp", (base / "missing").string()));
    const std::string again = Create(r, tmpl.string(), "Zelda.nsp", "Zelda", "EglantinePS5 1.2.3", "png");
    assert(Registered(r, "Zelda.nsp", (base / "missing").string()));
    (void)again;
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
    CheckKeyOf();
    CheckCreateKey();
    CheckLegacyAbsolutePath();
    CheckExtractedFoldersDistinct();
    CheckIncompleteSweep();
    CheckSourceTile();
    CheckLegacySourceTiles();
    CheckExtractedLayouts();
    CheckWriteRemoveSweep();
    CheckSweepMatchesBasename();
    CheckLibraryPin();
    CheckRegistration();
    std::puts("forwarder tile check passed");
    return 0;
}
