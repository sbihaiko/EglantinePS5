// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the IGDB facts cache reader (igdb_facts.h, #220). The console only reads
// `<hash>.json` next to `<hash>.tga` in the covers folder; tools/igdb-fetch.py writes it on the
// Mac. The check covers a valid file, a missing file, a malformed file, an oversized file, a
// missing field and an unknown schema, with no network.
//
// With one argument (a cover path), the check prints the facts it reads from the cache next to
// that cover, one `key=value` line each, so tools/check-igdb-facts.py can feed it a file that
// tools/igdb-fetch.py wrote and compare the two sides.
#include "igdb_facts.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/types.h>
#include <unistd.h>

namespace {

using Eden::Igdb::CachePath;
using Eden::Igdb::Facts;
using Eden::Igdb::ReadFacts;
namespace fs = std::filesystem;

int failures = 0;

void Check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

bool WriteFile(const fs::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return file.good();
}

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("eden-igdb-facts-check-" + std::to_string(static_cast<long long>(::getpid())));
        std::error_code error;
        fs::remove_all(path, error);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

const std::string kFull = R"({
 "schema": "igdb-facts/1",
 "source": "igdb",
 "igdb_id": 400709,
 "title": "Star Fox",
 "year": 2026,
 "developer": "Nintendo EPD",
 "publisher": "Nintendo",
 "platforms": ["Nintendo Switch 2", "Nintendo Switch 2"],
 "cover": "0a1b2c3d.cover.jpg",
 "keyart": "0a1b2c3d.keyart.jpg",
 "match_score": 1.0
}
)";

void TestPathNextToCover() {
    Check(CachePath("/data/eglantineps5/covers/0a1b2c3d.tga") ==
              "/data/eglantineps5/covers/0a1b2c3d.json",
          "the cache sits next to the cover with the same stem");
    Check(CachePath("/a.b/cover") == "/a.b/cover.json", "a cover with no extension keeps its name");
}

void TestValid(const TempDir& temp) {
    const fs::path cover = temp.path / "0a1b2c3d.tga";
    Check(WriteFile(temp.path / "0a1b2c3d.json", kFull), "write the valid cache");
    Facts facts;
    Check(ReadFacts(cover.string(), &facts), "a valid cache is read");
    Check(facts.title == "Star Fox", "the title is read");
    Check(facts.year == 2026, "the year is read");
    Check(facts.developer == "Nintendo EPD", "the developer is read");
    Check(facts.publisher == "Nintendo", "the publisher is read");
    Check(facts.platforms.size() == 1 && facts.platforms[0] == "Nintendo Switch 2",
          "the platforms are read once each");
}

void TestMissingField(const TempDir& temp) {
    const fs::path cover = temp.path / "11111111.tga";
    Check(WriteFile(temp.path / "11111111.json",
                    R"({"schema":"igdb-facts/1","title":"Only Year","year":1999})"),
          "write the cache with missing fields");
    Facts facts;
    Check(ReadFacts(cover.string(), &facts), "a cache with missing fields is read");
    Check(facts.year == 1999, "the present year is read");
    Check(facts.developer.empty() && facts.publisher.empty() && facts.platforms.empty(),
          "a missing field stays empty, never a placeholder");
}

void TestMissingFile(const TempDir& temp) {
    Facts facts;
    facts.title = "untouched";
    Check(!ReadFacts((temp.path / "22222222.tga").string(), &facts), "a missing cache is not read");
    Check(facts.title == "untouched", "a missing cache leaves the facts alone");
    Check(!ReadFacts((temp.path / "22222222.tga").string(), nullptr), "a null target is refused");
}

void TestMalformed(const TempDir& temp) {
    const char* bad[] = {
        "",
        "{",
        "[]",
        "not json",
        R"({"schema":"igdb-facts/1","year":2020,})",
        R"({"schema":"igdb-facts/1","title":"x"} trailing)",
        R"({"title":"no schema","year":2020})",
        R"({"schema":"igdb-facts/2","year":2020})",
    };
    int index = 0;
    for (const char* text : bad) {
        const std::string stem = "3333333" + std::to_string(index++);
        Check(WriteFile(temp.path / (stem + ".json"), text), "write a malformed cache");
        Facts facts;
        facts.title = "untouched";
        Check(!ReadFacts((temp.path / (stem + ".tga")).string(), &facts),
              std::string{"a malformed cache is refused: "} + text);
        Check(facts.title == "untouched", "a malformed cache leaves the facts alone");
    }
    // Wrong types are dropped one by one; the rest of the file still counts.
    Check(WriteFile(temp.path / "44444444.json",
                    R"({"schema":"igdb-facts/1","title":"Typed","year":"2020","developer":7,)"
                    R"("publisher":"","platforms":"Switch"})"),
          "write a cache with wrong types");
    Facts facts;
    Check(ReadFacts((temp.path / "44444444.tga").string(), &facts), "a cache with wrong types is read");
    Check(facts.title == "Typed" && facts.year == 0 && facts.developer.empty() &&
              facts.publisher.empty() && facts.platforms.empty(),
          "a field of the wrong type stays empty");
}

void TestOversized(const TempDir& temp) {
    std::string text = R"({"schema":"igdb-facts/1","title":")";
    text.append(Eden::Igdb::kMaxCacheBytes, 'x');
    text += "\"}";
    Check(WriteFile(temp.path / "55555555.json", text), "write an oversized cache");
    Facts facts;
    Check(!ReadFacts((temp.path / "55555555.tga").string(), &facts), "an oversized cache is refused");
}

void TestSwitch() {
    Check(!Eden::Igdb::SwitchEnabled(nullptr), "the switch is off when unset");
    Check(!Eden::Igdb::SwitchEnabled(""), "the switch is off when empty");
    Check(!Eden::Igdb::SwitchEnabled("0"), "the switch is off at 0");
    Check(Eden::Igdb::SwitchEnabled("1"), "the switch is on at 1");
}

int Print(const char* cover) {
    Facts facts;
    if (!ReadFacts(cover, &facts)) {
        std::printf("read=0\n");
        return 1;
    }
    std::printf("read=1\ntitle=%s\nyear=%d\ndeveloper=%s\npublisher=%s\n", facts.title.c_str(),
                facts.year, facts.developer.c_str(), facts.publisher.c_str());
    for (const std::string& platform : facts.platforms) std::printf("platform=%s\n", platform.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) return Print(argv[1]);
    const TempDir temp;
    TestPathNextToCover();
    TestValid(temp);
    TestMissingField(temp);
    TestMissingFile(temp);
    TestMalformed(temp);
    TestOversized(temp);
    TestSwitch();
    if (failures != 0) {
        std::fprintf(stderr, "igdb facts reader: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("igdb facts reader PASS\n");
    return 0;
}
