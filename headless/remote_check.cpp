// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the download sources (remote/remote.h) and the save sync (remote/save_sync.h)
// where no real server is needed or a real one cannot be made to do it. Their basic workings are
// checked against real RomM servers and ftpsrv by tools/check-romm.py (romm_live_check.cpp); this
// has the rest: which game is which, the RomM backend's reading of RomM's answers, the save data's
// zips and RomM's times and versions, the check of a download's contents (stream_check.h) fed in
// every way a download feeds it, and, against tools/romm-mock-server.py and
// tools/ftp-mock-server.py, what a real RomM and ftpsrv do not do on demand: a server that hands out
// fewer games a page than asked for, games told apart by their ids at metadata providers and their
// title IDs, the same game under another file name on a second source, an update larger than its
// game, a server that cannot resume and a full drive. tools/check-remote.py runs it.
//
//   remote_check <server address> <empty folder> <FTP server's port>
#include "remote/backends.h"
#include "remote/catalog.h"
#include "remote/file_hash.h"
#include "remote/ftp.h"
#include "remote/http.h"
#include "remote/http_catalog/http_adapter.h"
#include "remote/lua/lua_adapter.h"
#include "remote/remote.h"
#include "remote/romm/romm_client.h"
#include "remote/romm/romm_saves.h"
#include "remote/save_archive.h"
#include "remote/save_sync.h"
#include "remote/stream_check.h"

#include "miniz.h"

#include <lua.hpp>
#include <openssl/evp.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/vfs.h>
#else
#include <sys/mount.h>
#endif

namespace fs = std::filesystem;
using namespace Eden::Remote;

namespace {
int failures = 0;
void Expect(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::string Pattern(int file_id, std::size_t size) {
    std::string data(size, '\0');
    for (std::size_t i = 0; i < size; ++i) data[i] = static_cast<char>((i * 7 + static_cast<std::size_t>(file_id)) & 0xFF);
    return data;
}

std::string Read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void Write(const fs::path& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary);
    out << data;
}

std::vector<std::string> ListFolder(const std::string& folder) {
    std::vector<std::string> names;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(folder, error)) names.push_back(entry.path().filename().string());
    return names;
}

// The same for the save sync (SaveArchive::Lister): false when the folder cannot be read.
bool ReadFolder(const std::string& folder, std::vector<std::string>* names) {
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(folder, error)) names->push_back(entry.path().filename().string());
    return !error;
}

bool CopyCover(const std::string& encoded, const std::string& path) {
    Write(path, encoded);
    return encoded.size() > 8 && encoded.compare(1, 3, "PNG") == 0;
}

template <typename Done>
bool WaitFor(Done done, int seconds = 20) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < until) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

// A game's entry in the queue; an empty id when it has none.
Download Find(const std::vector<Download>& list, const std::string& source, const std::string& id) {
    for (const Download& download : list)
        if (download.source == source && download.id == id) return download;
    return {};
}
bool Queued(const std::string& source, const std::string& id) { return !Find(Downloads(), source, id).id.empty(); }

SourceStatus SourceOf(const std::string& key) {
    for (const SourceStatus& source : Current().sources)
        if (source.key == key) return source;
    return {};
}

// The games of a page of /api/roms as the RomM backend reads it; ok: whether it was one.
std::vector<SourceGame> Parse(const std::string& json, std::size_t* listed = nullptr, std::size_t* total = nullptr,
                              bool* ok = nullptr) {
    std::vector<SourceGame> games;
    const bool page = Romm::ParsePage(json, &games, listed, total);
    if (ok) *ok = page;
    return games;
}

// Which game is which (remote.h): title IDs, then provider ids, then names, then file names.
void Identity() {
    Expect(NormalName("Café: Let's Go, Nocturne!") == "cafeletsgonocturne", "accents and marks go");
    Expect(NormalName("THE STORY OF EMBER™ Knights of the Wild") == "thestoryofemberknightsofthewild",
           "case, spaces and symbols go");
    Expect(NormalName("Æon Straße Øresund") == "aeonstrasseoresund", "letters of two");
    Expect(NormalName("星のかけら") == "星のかけら" && NormalName("Маяк 3") == "Маяк3",
           "other scripts stay as they are, only spaces and marks go");
    const auto game = [](std::string name, std::string file, bool identified, std::string title_id,
                         std::map<std::string, std::string> ids) {
        Game g;
        g.name = std::move(name);
        g.file = std::move(file);
        g.identified = identified;
        g.title_id = std::move(title_id);
        g.ids = std::move(ids);
        return g;
    };
    const Game journey = game("Great Ember Journey", "Great.Ember.Journey.Dump.xci", true, "", {{"screenscraper", "123456"}});
    Expect(SameGame(journey, game("Great Ember Journey (EU)", "gej.xci", true, "", {{"screenscraper", "123456"}})),
           "the same provider id: the same game, whatever the names");
    Expect(!SameGame(journey, game("Great Ember Journey", "gej.xci", true, "", {{"screenscraper", "1"}})),
           "another id at the same provider: another game, although the names agree");
    Expect(SameGame(journey, game("GREAT EMBER JOURNEY", "other.xci", true, "", {{"igdb", "4321"}})),
           "no provider in common: the names decide");
    Expect(!SameGame(journey, game("Great Ember Journey", "other.xci", false, "", {})),
           "a name that is only guessed from a file name does not decide");
    Expect(SameGame(game("A", "Same File.nsp", false, "", {}), game("B", "same file.NSP", false, "", {})),
           "else the file names decide");
    Expect(!SameGame(game("Ember", "a.xci", true, "0100000000010000", {{"igdb", "1"}}),
                     game("Ember", "a.xci", true, "0100000000020000", {{"igdb", "1"}})),
           "the title IDs come first");
    const auto local = [](Game g, std::uint64_t title_id, const std::string& name, const std::string& file) {
        g.normal_name = NormalName(g.name); // as a source's list has it
        return SameAsLocal(g, title_id, NormalName(name), file);
    };
    Expect(local(game("Journey", "x.xci", true, "0100000000010000", {}), 0x0100000000010000ull, "Other", "y.xci"),
           "a game on the console by its title ID");
    Expect(local(journey, 0x0100000000010000ull, "Great Ember Journey™", "gej.xci"),
           "by its name, when the source does not know the title ID");
    Expect(!local(game("Ember", "x.xci", false, "", {}), 1, "Ember", "y.xci") &&
               local(game("Ember", "x.xci", false, "", {}), 1, "Other", "X.xci"),
           "by its file name, when the source's name is a guess");
    Expect(local(game("Galaxy 2", "Galaxy.2.nsp", true, "01B84DBAFD84A000", {}), 0x0100000000020000ull, "Galaxy 2",
                 "galaxy.2.NSP"),
           "the file it was downloaded as, although the title IDs disagree");
    Expect(TitleKey(journey) == "screenscraper:123456" && TitleKey(game("A", "F.nsp", false, "", {})) == "file:f.nsp" &&
               TitleKey(game("A", "F.nsp", false, "0100000000010000", {})) == "title:0100000000010000",
           "a title's key");
}

// The RomM backend on its own.
void RommBackend() {
    Expect(Romm::NormalUrl(" nas.local:3000/ ") == "http://nas.local:3000", "address without a scheme");
    Expect(Romm::NormalUrl("HTTPS://romm.example.com//") == "https://romm.example.com", "https address");
    Expect(Romm::NormalUrl("ftp://nas") == "", "another scheme is refused");
    Expect(Romm::NormalUrl("") == "", "no address");

    // ROMs not on the server's disk are left out; a name falls back to the file's.
    std::size_t listed = 0;
    std::size_t total = 0;
    auto games = Parse(R"({"items":[{"id":4,"name":null,"fs_name_no_ext":"Named","files":[
                                   {"id":9,"file_name":"Named.xci","file_size_bytes":42,"category":"game"}]},
                               {"id":5,"name":"Gone","fs_name":"Gone.nsp","missing_from_fs":true,"files":[
                                   {"id":8,"file_name":"Gone.nsp","file_size_bytes":1,"category":"game"}]},
                               {"id":"x"}],"total":3})",
                       &listed, &total);
    Expect(listed == 3 && total == 3, "a page says its total");
    Expect(games.size() == 1 && games[0].id == "4" && games[0].name == "Named" && games[0].files.size() == 1 &&
               games[0].files[0].id == "9" && games[0].files[0].size == 42,
           "a ROM on the server's disk, its files by id");
    // What tells a game apart: its title ID, its provider ids, whether RomM identified it.
    games = Parse(R"({"items":[{"id":4,"name":"Journey","is_identified":true,"title_id":"0100000000010000",
                                 "ss_id":123456,"igdb_id":null,"moby_id":0,"launchbox_id":77,"libretro_id":"abc",
                                 "files":[{"id":9,"file_name":"O.xci","file_size_bytes":1,"category":"game"}]}],"total":1})");
    Expect(games.size() == 1 && games[0].identified && games[0].title_id == "0100000000010000" &&
               games[0].ids.size() == 3 && games[0].ids["screenscraper"] == "123456" && games[0].ids["launchbox"] == "77" &&
               games[0].ids["libretro"] == "abc",
           "its title ID and its ids at the providers it matched");
    // RomM's categories say what each file is; other files stay on the server.
    games = Parse(R"({"items":[{"id":7,"name":"Many","fs_name":"Many","files":[
                            {"id":1,"file_name":"Many [UPD].nsp","file_size_bytes":10,"category":"update"},
                            {"id":2,"file_name":"Many.nsp","file_size_bytes":900,"category":null,"is_top_level":true},
                            {"id":3,"file_name":"readme.txt","file_size_bytes":1,"category":"manual"},
                            {"id":4,"file_name":"Many [DLC].nsp","file_size_bytes":3,"category":"dlc"},
                            {"id":5,"file_name":"Many Mod.nsp","file_size_bytes":5,"category":"mod"},
                            {"id":6,"file_name":"Loose.nsp","file_size_bytes":5,"category":null,"is_top_level":false}],
                         "path_cover_small":"/assets/romm/resources/roms/1/7/cover/small.png?ts=1"}],
                         "total":9,"limit":1,"offset":0})",
                  &listed, &total);
    Expect(listed == 1 && total == 9, "a page says its total");
    Expect(games.size() == 1 && games[0].files.size() == 3 && games[0].files[0].kind == FileKind::update &&
               games[0].files[1].kind == FileKind::game && games[0].files[2].kind == FileKind::dlc,
           "the game, its update and DLC; manuals, mods and files without a category are left out");
    Expect(games.size() == 1 && games[0].cover == "/assets/romm/resources/roms/1/7/cover/small.png?ts=1",
           "the cover's place on the server");
    bool ok = true;
    Parse("not json", nullptr, nullptr, &ok);
    Expect(!ok, "an answer that is no JSON is no page");
    Parse("{}", nullptr, nullptr, &ok);
    Expect(!ok, "an object without items is no page");
    Parse(R"([{"id":8}])", nullptr, nullptr, &ok);
    Expect(!ok, "a plain list is no page");

    std::string error;
    Expect(MakeSource("romm", nlohmann::json::object(), &error) == nullptr && error.find("url") != std::string::npos,
           "a RomM source without an address is not usable");
    Expect(MakeSource("ftp", {{"url", "x"}}, &error) == nullptr && error.find("Unknown") != std::string::npos,
           "an unknown type is reported");
    Expect(FindBackend("romm") != nullptr && FindBackend("romm")->saves != nullptr,
           "RomM is a backend that keeps save data");
    Expect(MakeSaveStore("romm", {{"url", "nas:3000"}}, "/nowhere", &error) == nullptr && error.find("sign-in") != std::string::npos,
           "a RomM entry in save-sync.json without a sign-in keeps no save data");
    Expect(MakeSaveStore("", {}, "/nowhere", &error) == nullptr && MakeSaveStore("ftp", {}, "/nowhere", &error) == nullptr &&
               error.find("ftp") != std::string::npos,
           "no type, or an unknown one, keeps no save data");
    Expect(FindBackend("romm") != nullptr && FindBackend("romm")->source != nullptr && FindBackend("ftp") == nullptr,
           "RomM is a backend that has games to download");
    // The server's part of an entry, read for any config file: what goes wrong names that file.
    Expect(Romm::Client::Make(nlohmann::json::object(), "save-sync.json", &error) == nullptr &&
               error.find("save-sync.json") != std::string::npos,
           "a RomM entry without an address names its file");
    const auto client = Romm::Client::Make({{"url", "nas:3000/"}, {"username", "me"}, {"password", "secret"}},
                                           "save-sync.json", &error);
    Expect(client && client->url() == "http://nas:3000" && client->authorization() == "Basic bWU6c2VjcmV0" &&
               client->StatusError(401).find("save-sync.json") != std::string::npos,
           "a RomM entry's address and sign-in");
    // A file name comes from the source: a line break in it would be a command to the FTP server.
    FtpUpload upload;
    Expect(!upload.Open(FtpServer{}, "/data/x.nsp\r\nDELE /data/y", 0, &error) && error.find("line break") != std::string::npos,
           "a file name with a line break is not sent to the FTP server");
}

// What a real RomM and ftpsrv do not do on demand (see the top of the file).
void MockSpecials(const std::string& url, const fs::path& root, const std::string& ftp_port) {
    const fs::path config = root / "config" / "remote";
    const fs::path roms = root / "games" / "roms";
    const fs::path updates = root / "games" / "updates";
    const fs::path downloads = root / "games" / ".remote-downloads";
    fs::create_directories(config);
    fs::create_directories(roms);
    const Paths paths{config.string(), (root / "covers").string(), roms.string(), updates.string(), downloads.string(),
                      (root / "catalogs").string()};
    const auto start = [&] { Eden::Remote::Start(paths, CopyCover, ListFolder); };
    const auto enqueue_all = [](const std::string& source, const std::string& id, bool first) {
        QueueItem item;
        item.source = source;
        item.id = id;
        item.pick = Pick::everything;
        item.first = first;
        return Enqueue(item);
    };
    const std::string token = "\"token\":\"rmm_test\"";
    const auto romm = [&](const std::string& name, const std::string& address) {
        return "{\"type\":\"romm\",\"name\":\"" + name + "\",\"url\":\"" + address + "\"," + token + "}";
    };
    std::string other = url;
    other.replace(other.find("127.0.0.1"), 9, "localhost");

    // Two sources (the mock under two addresses; as localhost it names Alpha Quest's file
    // otherwise). It hands out three games a page, whatever was asked for.
    Write(config / "sources.json", "{\"ftp_port\":" + ftp_port + ",\"sources\":[" + romm("Home", url) + "," +
                                       romm("Office", other) + "]}");
    start();
    Expect(WaitFor([] {
               return SourceOf("home").online && !SourceOf("home").refreshing && SourceOf("office").online &&
                      !SourceOf("office").refreshing;
           }),
           "both lists are read");
    Expect(Games().size() == 10, "five of seven ROMs on each source are games (not the .nsz, not the update on its own), "
                                 "read in pages of three");

    // Which game is which: by provider ids, title IDs, else file names; a second copy on one source
    // is a title of its own, and a game of another file name on a second source the same title.
    const std::vector<Title> titles = Titles();
    const auto title_of = [&](const std::string& id) {
        for (const Title& title : titles)
            for (const Game& game : title.games)
                if (game.source == "home" && game.id == id) return title;
        return Title{};
    };
    Expect(titles.size() == 5, "the same games on two sources are five titles");
    Expect(title_of("16").key == "screenscraper:1000#2", "a second copy on one source is a title of its own");
    Expect(title_of("10").key == "screenscraper:1000" && title_of("10").games.size() == 2 &&
               title_of("10").games[1].file == "Alpha Quest (Office).nsp",
           "a game of another file name on the second source is the same title");
    Expect(title_of("11").key == "title:0100000000011000" && title_of("13").key.starts_with("file:"),
           "titles by title ID, and by file name without anything else");
    Expect(Enqueue("office", "10", false) && !Enqueue("home", "10", false), "a game of another name is not queued twice");
    Expect(WaitFor([] { return !Queued("office", "10"); }) &&
               Read(roms / "Alpha Quest (Office).nsp") == Pattern(100, 10000000),
           "it is downloaded under that source's file name");

    // A full drive: the download fails with what the FTP server said, and what it wrote stays in
    // .remote-downloads/, to go on from once there is room.
    Game epsilon;
    Expect(Eden::Remote::Find("home", "14", &epsilon) && epsilon.file == "Epsilon.nsp" && epsilon.parts.size() == 3 &&
               !epsilon.parts[0].update && epsilon.parts[1].update && epsilon.parts[2].update,
           "the game file first, an update larger than it after it; the mod is left out");
    fs::create_directories(downloads / "home" / "14");
    Write(downloads / "home" / "14" / "ftp-full", "");
    Expect(enqueue_all("home", "14", false), "a game is queued for a full drive");
    Expect(WaitFor([] { return Find(Downloads(), "home", "14").state == State::failed; }), "its download fails");
    Expect(Find(Downloads(), "home", "14").error.find("No space left on device") != std::string::npos,
           "and says the drive is full, as the FTP server said");
    const fs::path written = downloads / "home" / "14" / "Epsilon [UPD][v131072].nsp";
    Expect(fs::exists(written) && fs::file_size(written) == 1000 && !fs::exists(updates / "Epsilon [UPD][v131072].nsp") &&
               !fs::exists(roms / "Epsilon.nsp"),
           "what was written stays in .remote-downloads/");
    fs::remove(downloads / "home" / "14" / "ftp-full");

    // Room again: it goes on, and the update larger than its game goes to updates/ (the categories
    // decide, not the sizes); its mod stays on the server.
    start();
    Expect(Enqueue("home", "14", false) && WaitFor([] { return !Queued("home", "14"); }), "it goes on once there is room");
    Expect(Read(roms / "Epsilon.nsp") == Pattern(140, 50000) &&
               Read(updates / "Epsilon [UPD][v131072].nsp") == Pattern(141, 150000) &&
               Read(updates / "Epsilon [DLC].nsp") == Pattern(142, 20000) && !fs::exists(roms / "Epsilon Mod.nsp") &&
               !fs::exists(updates / "Epsilon Mod.nsp"),
           "the game to roms/, its update and DLC to updates/, not its mod");

    // A server that sends a game file whole although part of it is there: it starts again.
    fs::create_directories(downloads / "home" / "11");
    Write(downloads / "home" / "11" / "Beta Racer.xci", std::string(5000000, 'x'));
    Expect(enqueue_all("home", "11", false) && WaitFor([] { return !Queued("home", "11"); }), "a game from such a server");
    Expect(Read(roms / "Beta Racer.xci") == Pattern(110, 6000000) &&
               Read(updates / "Beta Racer [UPD][v65536].nsp") == Pattern(111, 100000),
           "a download that could not resume starts again, and every byte is right");
    Eden::Remote::Stop();
}

// ---- the check of a download's contents ----

void Put(std::string& to, std::size_t at, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) to[at + static_cast<std::size_t>(i)] = static_cast<char>(value >> (8 * i) & 0xFF);
}

// A partition as NSPs (PFS0, entries of 0x18 bytes) and XCIs (HFS0, 0x40) have them: its header,
// then its files.
std::string Partition(const char* magic, std::size_t entry_size, const std::vector<std::pair<std::string, std::string>>& files) {
    std::string names;
    for (const auto& file : files) names += file.first + '\0';
    names.resize((names.size() + 0x1F) & ~std::size_t{0x1F}, '\0');
    std::string out(0x10 + files.size() * entry_size, '\0');
    out.replace(0, 4, magic);
    Put(out, 4, files.size(), 4);
    Put(out, 8, names.size(), 4);
    std::uint64_t offset = 0;
    std::size_t name_at = 0;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const std::size_t entry = 0x10 + i * entry_size;
        Put(out, entry, offset, 8);
        Put(out, entry + 8, files[i].second.size(), 8);
        Put(out, entry + 16, name_at, 4);
        offset += files[i].second.size();
        name_at += files[i].first.size() + 1;
    }
    out += names;
    for (const auto& file : files) out += file.second;
    return out;
}

// An NCA, named after its SHA-256 as a game's are; the contents list's name is not.
std::pair<std::string, std::string> Nca(int id, std::size_t size) {
    const std::string data = Pattern(id, size);
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    EVP_Digest(data.data(), data.size(), digest, &length, EVP_sha256(), nullptr);
    char name[33];
    for (int i = 0; i < 16; ++i) std::snprintf(name + 2 * i, 3, "%02x", digest[i]);
    return {std::string(name) + ".nca", data};
}
std::pair<std::string, std::string> Cnmt() { return {"0123456789abcdef0123456789abcdef.cnmt.nca", Pattern(9, 3000)}; }

std::string Nsp(const std::vector<std::pair<std::string, std::string>>& files) { return Partition("PFS0", 0x18, files); }

// An XCI: its header (the root partition's place at 0x130), the root partition with the secure one
// in it, which has the NCAs.
std::string Xci(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string header(0x200, '\0');
    header.replace(0x100, 4, "HEAD");
    Put(header, 0x130, 0x200, 8);
    return header + Partition("HFS0", 0x40,
                              {{"update", Partition("HFS0", 0x40, {})},
                               {"normal", Partition("HFS0", 0x40, {})},
                               {"secure", Partition("HFS0", 0x40, files)}});
}

// Fed as a download feeds it: in pieces of `piece` bytes from `from` (a download that goes on).
Verified Fed(const std::string& name, const std::string& file, std::size_t piece, std::size_t from = 0,
             std::size_t* contents = nullptr) {
    StreamCheck check(name);
    for (std::size_t at = from; at < file.size(); at += piece)
        check.Feed(at, file.data() + at, std::min(piece, file.size() - at));
    if (contents != nullptr) *contents = check.Contents();
    return check.Result();
}

void StreamChecks() {
    const std::string nsp = Nsp({Nca(1, 3000000), Cnmt(), Nca(2, 70000)});
    std::size_t contents = 0;
    Expect(Fed("Game.nsp", nsp, nsp.size(), 0, &contents) == Verified::intact && contents == 2,
           "an NSP at once: its NCAs as named (the contents list is not checked)");
    Expect(Fed("Game.NSP", nsp, 7) == Verified::intact && Fed("Game.nsp", nsp, 65536) == Verified::intact,
           "in pieces of any size");
    std::string spoilt = nsp;
    spoilt[nsp.size() - 1000] ^= 1;
    Expect(Fed("Game.nsp", spoilt, 4096) == Verified::damaged, "a byte of an NCA other than it should be: damaged");

    const std::string xci = Xci({Nca(3, 2500000), Cnmt(), Nca(4, 1000)});
    Expect(Fed("Game.xci", xci, 4096, 0, &contents) == Verified::intact && contents == 2, "an XCI's secure partition");
    spoilt = xci;
    spoilt[xci.size() - 2000000] ^= 0x40;
    Expect(Fed("Game.xci", spoilt, 1 << 20) == Verified::damaged, "an XCI with a byte spoilt");

    // A download that goes on: what the file had, read from the drive, then the rest from a little
    // before where it was (its last bytes come again).
    {
        StreamCheck check("Game.nsp");
        check.Feed(0, nsp.data(), 2000000);
        check.Feed(1500000, nsp.data() + 1500000, nsp.size() - 1500000);
        Expect(check.Next() == nsp.size() && check.Result() == Verified::intact, "fed again over what it had: intact");
    }
    // The server sends the whole file after all: checked from the start again.
    {
        StreamCheck check("Game.nsp");
        check.Feed(0, spoilt.data(), 1000000);
        check.Restart();
        check.Feed(0, nsp.data(), nsp.size());
        Expect(check.Result() == Verified::intact, "from the start again: what came before does not count");
    }
    // Bytes it never got: unchecked, not damaged.
    {
        StreamCheck check("Game.nsp");
        check.Feed(0, nsp.data(), 1000);
        check.Feed(2000, nsp.data() + 2000, nsp.size() - 2000);
        Expect(check.Result() == Verified::unknown, "a gap leaves it unchecked");
    }
    Expect(Fed("Game.nsp", nsp, 4096, 100) == Verified::unknown, "a file not fed from its start: unchecked");
    Expect(Fed("Game.nsp", nsp.substr(0, nsp.size() - 5), 4096) == Verified::unknown, "a file that ends early: unchecked");
    Expect(Fed("Game.nsz", nsp, 4096) == Verified::unknown && Fed("Game.nsp", Pattern(5, 100000), 4096) == Verified::unknown &&
               Fed("Game.xci", Pattern(5, 100000), 4096) == Verified::unknown && Fed("Game.nsp", "", 1) == Verified::unknown,
           "no NSP or XCI: unchecked");
    Expect(Fed("Game.nsp", Nsp({Cnmt()}), 4096) == Verified::unknown, "an NSP without NCAs named after their contents: unchecked");
    // A header that says more entries than there can be is no header.
    std::string huge = nsp;
    Put(huge, 4, 0xFFFFFFFF, 4);
    Expect(Fed("Game.nsp", huge, 4096) == Verified::unknown, "a header of absurd size: unchecked");
    // An NCA of a size or at a place no file has (the sums would wrap round): unchecked, no crash.
    for (const std::uint64_t value : {~std::uint64_t{0}, ~std::uint64_t{0} - 0x100}) {
        std::string wrapped = nsp;
        Put(wrapped, 0x10 + 8, value, 8); // the first entry's size
        std::string far = nsp;
        Put(far, 0x10, value, 8); // the first entry's place
        Expect(Fed("Game.nsp", wrapped, 4096) == Verified::unknown && Fed("Game.nsp", far, 4096) == Verified::unknown,
               "an entry past any file's end: unchecked");
    }
}

// ---- save data's zips ----

// A folder of save data: name -> contents.
void Fill(const fs::path& folder, const std::map<std::string, std::string>& files) {
    fs::remove_all(folder);
    for (const auto& [name, data] : files) {
        fs::create_directories((folder / name).parent_path());
        Write(folder / name, data);
    }
}

std::map<std::string, std::string> Contents(const fs::path& folder) {
    std::map<std::string, std::string> files;
    std::error_code error;
    for (const auto& entry : fs::recursive_directory_iterator(folder, error))
        if (entry.is_regular_file()) files[fs::relative(entry.path(), folder).string()] = Read(entry.path());
    return files;
}

void SaveArchives(const fs::path& root) {
    std::string error, hash;
    // RomM's content hash: of the files, by their names, whatever the zip is like.
    Expect(SaveArchive::Md5("abc", 3) == "900150983cd24fb0d6963f7d28e17f72", "MD5");
    Fill(root / "a", {{"main.sav", "one"}, {"sub/x.bin", "two"}});
    SaveArchive::Folder files;
    Expect(SaveArchive::List((root / "a").string(), "0100000000011000", ReadFolder, &files, &error) &&
               files.files.size() == 2 && files.files[0].first == "0100000000011000/main.sav" &&
               files.folders == std::vector<std::string>{"0100000000011000/sub/"} && files.bytes == 6,
           "a save folder's files by their names in the zip");
    const std::string lines = "0100000000011000/main.sav:" + SaveArchive::Md5("one", 3) +
                              "\n0100000000011000/sub/x.bin:" + SaveArchive::Md5("two", 3);
    Expect(SaveArchive::Hash(files, &hash, &error) && hash == SaveArchive::Md5(lines.data(), lines.size()),
           "the content hash is RomM's");
    std::string zipped_hash;
    Expect(SaveArchive::Pack(files, (root / "a.zip").string(), &error) &&
               SaveArchive::HashZip((root / "a.zip").string(), &zipped_hash, &error) && zipped_hash == hash,
           "a packed folder has the folder's hash");
    Expect(SaveArchive::Unpack((root / "a.zip").string(), (root / "b").string(), "0100000000011000", &error) &&
               Contents(root / "b") == Contents(root / "a") && fs::is_directory(root / "b" / "sub"),
           "unpacked, the folder's contents without its top folder");
    Expect(!SaveArchive::Unpack((root / "a.zip").string(), (root / "b").string(), "0100000000011000", &error),
           "not over a folder that is there");
    SaveArchive::Folder none;
    Expect(SaveArchive::List((root / "missing").string(), "X", ReadFolder, &none, &error) && none.files.empty(),
           "no folder: no save data");
    // A folder in it that cannot be read: no save data is taken from the rest.
    SaveArchive::Folder partial;
    Expect(!SaveArchive::List((root / "a").string(), "0100000000011000",
                              [](const std::string& folder, std::vector<std::string>* names) {
                                  return !folder.ends_with("sub") && ReadFolder(folder, names);
                              },
                              &partial, &error) &&
               error.find("sub") != std::string::npos,
           "a folder that cannot be read whole fails the listing");

    // JKSV's zips have the files at their top and a file of its own; one with a way out is refused.
    const auto zip = [&](const std::string& path, const std::vector<std::pair<std::string, std::string>>& entries) {
        mz_zip_archive archive{};
        bool ok = mz_zip_writer_init_file(&archive, path.c_str(), 0);
        for (const auto& [name, data] : entries)
            ok = ok && mz_zip_writer_add_mem(&archive, name.c_str(), data.data(), data.size(), MZ_DEFAULT_LEVEL);
        ok = ok && mz_zip_writer_finalize_archive(&archive);
        return mz_zip_writer_end(&archive) && ok;
    };
    Expect(zip((root / "jksv.zip").string(), {{"main.sav", "1"}, {".nx_save_meta.bin", "m"}, {"sub/x", "2"}}) &&
               SaveArchive::Unpack((root / "jksv.zip").string(), (root / "c").string(), "0100000000011000", &error) &&
               Contents(root / "c") == std::map<std::string, std::string>{{"main.sav", "1"}, {"sub/x", "2"}},
           "a JKSV zip, without its .nx_save_meta.bin");
    Expect(zip((root / "evil.zip").string(), {{"0100/main.sav", "1"}, {"0100/../../evil", "2"}}) &&
               !SaveArchive::Unpack((root / "evil.zip").string(), (root / "d").string(), "0100", &error) &&
               error.find("outside") != std::string::npos && !fs::exists(root / "evil"),
           "a zip with a way out of its folder is refused");
    // Save data that is one folder of the game's own, without the title's folder around it: kept.
    Expect(zip((root / "own.zip").string(), {{"save/slot1.bin", "1"}, {"save/system.bin", "2"}}) &&
               SaveArchive::Unpack((root / "own.zip").string(), (root / "e").string(), "0100000000011000", &error) &&
               Contents(root / "e") == std::map<std::string, std::string>{{"save/slot1.bin", "1"}, {"save/system.bin", "2"}},
           "a zip of one folder that is not the title's keeps it");
    // Packed on a Mac: its own files beside the title's folder are left out, the folder taken off.
    Expect(zip((root / "mac.zip").string(), {{"0100000000011000/main.sav", "1"}, {"__MACOSX/0100000000011000/._main.sav", "x"},
                                             {".DS_Store", "x"}, {"0100000000011000/.DS_Store", "x"}}) &&
               SaveArchive::Unpack((root / "mac.zip").string(), (root / "f").string(), "0100000000011000", &error) &&
               Contents(root / "f") == std::map<std::string, std::string>{{"main.sav", "1"}},
           "a Mac's zip: its __MACOSX and .DS_Store left out");

    Expect(Romm::ParseTime("2026-10-08T12:34:56.123456+00:00") == 1791462896 &&
               Romm::ParseTime("2026-10-08T12:34:56Z") == 1791462896 &&
               Romm::ParseTime("2026-10-08T14:34:56+02:00") == 1791462896 && Romm::ParseTime("never") == 0 &&
               Romm::FormatTime(1791462896) == "2026-10-08T12:34:56Z",
           "RomM's times");
    // The oldest version the save sync takes, and around it.
    int major = 0, minor = 0, patch = 0;
    std::sscanf(Romm::kMinimumVersion, "%d.%d.%d", &major, &minor, &patch);
    const auto version = [](int a, int b, int c) { return std::to_string(a) + "." + std::to_string(b) + "." + std::to_string(c); };
    Expect(Romm::CanSync(Romm::kMinimumVersion) && Romm::CanSync(version(major, minor, patch + 1)) &&
               Romm::CanSync(version(major, minor + 1, 0) + "-beta.1") && Romm::CanSync(version(major + 1, 0, 0)) &&
               Romm::CanSync("development") && !Romm::CanSync("3.10.0") &&
               (patch == 0 || !Romm::CanSync(version(major, minor, patch - 1))) &&
               (minor == 0 || !Romm::CanSync(version(major, minor - 1, 9))) && !Romm::CanSync(version(major - 1, 99, 0)),
           "the RomM versions the save sync takes: kMinimumVersion and newer");
}


// ---- catalogs and the file hash check (#161) ----
//
// A fake catalog adapter proves the whole path without a lua adapter (#163): its plans map a
// catalog id and a source's "url" setting to the games it lists and the bytes it fetches.
struct FakeBehavior {
    std::vector<SourceGame> games;
    std::map<std::string, std::string> data; // file id -> bytes
    std::string list_error;
    bool list_echo_password = false;
    bool list_throw = false;
    std::string fetch_error;
    bool fetch_echo_password = false;
    std::size_t fetch_fail_after = 0;
    bool fetch_stall = false;
    std::size_t fetch_stall_after = 0;
    bool fetch_stall_first_only = false;
    bool fetch_ignore_offset = false;
};

std::mutex g_plans_lock;
std::map<std::string, FakeBehavior> g_plans;
std::atomic<int> g_fake_list_success{0};
std::atomic<std::uint64_t> g_fake_last_offset{0};
std::mutex g_fetch_log_lock;
std::vector<std::string> g_fetch_log;

void ClearFetchLog() {
    const std::lock_guard lock(g_fetch_log_lock);
    g_fetch_log.clear();
}
std::vector<std::string> FetchLog() {
    const std::lock_guard lock(g_fetch_log_lock);
    return g_fetch_log;
}

std::string PlanKey(const std::string& id, const std::string& url) { return id + "|" + url; }

void SetPlan(const std::string& id, const std::string& url, FakeBehavior behavior) {
    const std::lock_guard lock(g_plans_lock);
    g_plans[PlanKey(id, url)] = std::move(behavior);
}

void ClearPlans() {
    const std::lock_guard lock(g_plans_lock);
    g_plans.clear();
}

class FakeSource final : public Source {
  public:
    FakeSource(CatalogManifest manifest, FakeBehavior behavior, std::string url, std::string password)
        : manifest_(std::move(manifest)), behavior_(std::move(behavior)), url_(std::move(url)), password_(std::move(password)) {}

    std::string address() const override { return url_.empty() ? manifest_.name : url_; }

    bool list(std::vector<SourceGame>* games, std::string* error, const Stopped& stopped) override {
        (void)stopped;
        if (behavior_.list_throw) throw std::runtime_error("adapter crashed");
        if (behavior_.list_echo_password) {
            *error = "rejected password " + password_;
            return false;
        }
        if (!behavior_.list_error.empty()) {
            *error = behavior_.list_error;
            return false;
        }
        *games = behavior_.games;
        g_fake_list_success.fetch_add(1);
        return true;
    }

    bool cover(const SourceGame&, std::string*, const Stopped&) override { return false; }

    bool fetch(const SourceGame&, const SourceFile& file, std::uint64_t offset, Receiver& receiver,
               std::string* error) override {
        const int call = fetch_calls_.fetch_add(1);
        g_fake_last_offset.store(offset);
        {
            const std::lock_guard lock(g_fetch_log_lock);
            g_fetch_log.push_back(manifest_.id + "|" + url_ + "|" + file.id + "@" + std::to_string(offset));
        }
        const auto found = behavior_.data.find(file.id);
        if (found == behavior_.data.end()) {
            *error = "no fake data for " + file.id;
            return false;
        }
        const std::string& data = found->second;
        const bool from_start = behavior_.fetch_ignore_offset && offset > 0;
        if (!receiver.begin(from_start)) return false;
        const std::size_t at = from_start ? 0 : static_cast<std::size_t>(std::min<std::uint64_t>(offset, data.size()));
        const std::size_t total = data.size() - at;
        const bool stall = behavior_.fetch_stall && (!behavior_.fetch_stall_first_only || call == 0);
        std::size_t sent = 0;
        while (sent < total) {
            if (receiver.stopped()) return false;
            if (stall && sent >= behavior_.fetch_stall_after) {
                while (!receiver.stopped()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                return false;
            }
            if (!behavior_.fetch_error.empty() && sent >= behavior_.fetch_fail_after) {
                *error = behavior_.fetch_echo_password ? "fetch rejected " + password_ : behavior_.fetch_error;
                return false;
            }
            std::size_t n = std::min<std::size_t>(64u * 1024u, total - sent);
            if (stall && sent < behavior_.fetch_stall_after)
                n = std::min(n, behavior_.fetch_stall_after - sent);
            if (!behavior_.fetch_error.empty() && sent < behavior_.fetch_fail_after)
                n = std::min(n, behavior_.fetch_fail_after - sent);
            if (!receiver.take(data.data() + at + sent, n)) return false;
            sent += n;
        }
        return !receiver.stopped();
    }

  private:
    CatalogManifest manifest_;
    FakeBehavior behavior_;
    std::string url_;
    std::string password_;
    std::atomic<int> fetch_calls_{0};
};

class FakeAdapter final : public CatalogAdapter {
  public:
    std::unique_ptr<Source> open(const CatalogManifest& manifest, const nlohmann::json& settings,
                                 std::string* error) override {
        std::string url;
        std::string password;
        if (const auto it = settings.find("url"); it != settings.end() && it->is_string()) url = it->get<std::string>();
        if (const auto it = settings.find("password"); it != settings.end() && it->is_string())
            password = it->get<std::string>();
        FakeBehavior behavior;
        {
            const std::lock_guard lock(g_plans_lock);
            const auto found = g_plans.find(PlanKey(manifest.id, url));
            if (found == g_plans.end()) {
                *error = "no fake plan for " + PlanKey(manifest.id, url);
                return nullptr;
            }
            behavior = found->second;
        }
        return std::make_unique<FakeSource>(manifest, std::move(behavior), std::move(url), std::move(password));
    }
};

FakeAdapter& Fake() {
    static FakeAdapter adapter;
    return adapter;
}

void AddGame(FakeBehavior& behavior, const std::string& id, const std::string& name, const std::string& file_id,
             const std::string& file_name, const std::string& data, const std::string& title_id = "",
             HashAlgorithm hash_algorithm = HashAlgorithm::none, const std::string& hash = "") {
    SourceGame game;
    game.id = id;
    game.name = name;
    game.title_id = title_id;
    game.files.push_back({file_id, file_name, data.size(), FileKind::game, hash_algorithm, hash});
    behavior.games.push_back(std::move(game));
    behavior.data[file_id] = data;
}

std::string Manifest(const std::string& id, const std::string& name, const std::string& settings = "[]",
                     const std::string& entry = "catalog.lua", const std::string& adapter = "lua",
                     const std::string& contract = "1") {
    return "{\"id\":\"" + id + "\",\"name\":\"" + name + "\",\"version\":\"1.0.0\",\"contract\":" + contract +
           ",\"adapter\":\"" + adapter + "\",\"entry\":\"" + entry + "\",\"settings\":" + settings + "}";
}

fs::path AddCatalog(const fs::path& catalogs, const std::string& folder, const std::string& manifest,
                    bool entry = true) {
    const fs::path dir = catalogs / folder;
    fs::create_directories(dir);
    Write(dir / "manifest.json", manifest);
    if (entry) Write(dir / "catalog.lua", "-- fake catalog entry\n");
    return dir;
}

Paths MakePaths(const fs::path& root) {
    const fs::path config = root / "config" / "remote";
    fs::create_directories(config);
    fs::create_directories(root / "games" / "roms");
    fs::create_directories(root / "covers");
    fs::create_directories(root / "catalogs");
    return Paths{config.string(), (root / "covers").string(), (root / "games" / "roms").string(),
                 (root / "games" / "updates").string(), (root / "games" / ".remote-downloads").string(),
                 (root / "catalogs").string()};
}

void WriteSources(const Paths& paths, const std::string& ftp_port, const std::string& sources) {
    Write(fs::path(paths.config) / "sources.json",
          "{\"ftp_port\":" + ftp_port + ",\"sources\":[" + sources + "]}");
}

std::string Sha256Hex(const std::string& data) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    EVP_Digest(data.data(), data.size(), digest, &length, EVP_sha256(), nullptr);
    std::string hex;
    for (unsigned int i = 0; i < length; ++i) {
        char byte[3];
        std::snprintf(byte, sizeof(byte), "%02x", digest[i]);
        hex += byte;
    }
    return hex;
}

void CatalogRegistry(const fs::path& base) {
    const fs::path root = base / "catalog-registry";
    fs::remove_all(root);
    const fs::path valid = root / "valid" / "catalogs";
    fs::create_directories(valid);
    const std::string settings = R"([
        {"key":"url","label":"Folder URL","type":"url","required":true},
        {"key":"user","label":"User","type":"text"},
        {"key":"password","label":"Password","type":"secret"},
        {"key":"port","label":"Port","type":"number"},
        {"key":"tls","label":"TLS","type":"bool"}])";
    AddCatalog(valid, "home", Manifest("home", "Home NAS", settings));
    ReadCatalogs(valid.string(), ListFolder);
    const std::vector<CatalogType>& types = CatalogTypes();
    Expect(types.size() == 1 && types[0].type == "catalog:home" && types[0].id == "home" &&
               types[0].name == "Home NAS" && types[0].version == "1.0.0" && types[0].settings.size() == 5,
           "AC1: a valid manifest gives one source type catalog:<id> with its name and settings");
    if (types.size() == 1 && types[0].settings.size() == 5) {
        const std::vector<CatalogSetting>& fields = types[0].settings;
        Expect(fields[0].key == "url" && fields[0].label == "Folder URL" && fields[0].type == SettingType::url &&
                   fields[0].required,
               "AC1: a required url setting");
        Expect(fields[1].key == "user" && fields[1].type == SettingType::text && !fields[1].required &&
                   fields[2].key == "password" && fields[2].type == SettingType::secret &&
                   fields[3].key == "port" && fields[3].type == SettingType::number &&
                   fields[4].key == "tls" && fields[4].type == SettingType::boolean,
               "AC1: every settings type and required flag");
        Expect(std::string(SettingTypeName(SettingType::text)) == "text" &&
                   std::string(SettingTypeName(SettingType::url)) == "url" &&
                   std::string(SettingTypeName(SettingType::secret)) == "secret" &&
                   std::string(SettingTypeName(SettingType::number)) == "number" &&
                   std::string(SettingTypeName(SettingType::boolean)) == "bool",
               "AC1: setting types as the manifest writes them");
    }
    Expect(RefusedCatalogs().empty(), "AC1: a valid catalog is not refused");

    const fs::path catalogs = root / "refused" / "catalogs";
    fs::create_directories(catalogs);
    AddCatalog(catalogs, "good", Manifest("good", "Good Catalog"));
    AddCatalog(catalogs, "old", Manifest("old", "Old Contract", "[]", "catalog.lua", "lua", "2"));
    AddCatalog(catalogs, "weird", Manifest("weird", "Other Adapter", "[]", "catalog.lua", "sprx"));
    AddCatalog(catalogs, "badjson", "{not valid json");
    AddCatalog(catalogs, "differs", Manifest("other", "Other Id"));
    AddCatalog(catalogs, "bad_id", Manifest("bad_id", "Bad Id"));
    AddCatalog(catalogs, "noentry", Manifest("noentry", "No Entry", "[]", "missing.lua"), false);
    AddCatalog(catalogs, "keytype",
               Manifest("keytype", "Key Type", R"([{"key":"type","label":"Kind","type":"text"}])"));
    AddCatalog(catalogs, "keyname",
               Manifest("keyname", "Key Name", R"([{"key":"name","label":"Name","type":"text"}])"));
    AddCatalog(catalogs, "badtype",
               Manifest("badtype", "Bad Type", R"([{"key":"when","label":"When","type":"date"}])"));
    ReadCatalogs(catalogs.string(), ListFolder);
    const auto reason_of = [](const std::string& id) {
        for (const RefusedCatalog& refused : RefusedCatalogs())
            if (refused.id == id) return refused.reason;
        return std::string{};
    };
    Expect(CatalogTypes().size() == 1 && CatalogTypes()[0].type == "catalog:good",
           "AC5: the valid catalog beside refused ones stays a source type");
    Expect(RefusedCatalogs().size() == 9, "AC5: every refused catalog is listed");
    for (const RefusedCatalog& refused : RefusedCatalogs())
        Expect(!refused.reason.empty(), "AC5: every refused catalog has a reason");
    Expect(reason_of("old") == "contract version not supported",
           "AC2: contract other than 1 is refused with contract version not supported");
    Expect(reason_of("weird") == "adapter not supported in this version",
           "AC3: an unknown adapter is refused with adapter not supported in this version");
    Expect(!reason_of("badjson").empty() && reason_of("badjson").find("JSON") != std::string::npos,
           "AC4: invalid JSON is refused");
    Expect(!reason_of("differs").empty(), "AC4: an id other than the folder name is refused");
    Expect(!reason_of("bad_id").empty(), "AC4: an id with a disallowed character is refused");
    Expect(!reason_of("noentry").empty() && reason_of("noentry").find("entry") != std::string::npos,
           "AC4: a missing entry file is refused");
    Expect(!reason_of("keytype").empty(), "AC4: a settings key type is refused");
    Expect(!reason_of("keyname").empty(), "AC4: a settings key name is refused");
    Expect(!reason_of("badtype").empty(), "AC4: an unknown settings type is refused");

    // No lua adapter registered is the console build until #163: every catalog is refused.
    const fs::path nolua = root / "nolua" / "catalogs";
    fs::create_directories(nolua);
    AddCatalog(nolua, "luacat", Manifest("luacat", "Lua Cat"));
    RegisterCatalogAdapter("lua", nullptr);
    ReadCatalogs(nolua.string(), ListFolder);
    Expect(CatalogTypes().empty() && RefusedCatalogs().size() == 1 && RefusedCatalogs()[0].id == "luacat" &&
               RefusedCatalogs()[0].reason == "adapter not supported in this version",
           "AC3: with no registered lua adapter every catalog is refused as unsupported");
    RegisterCatalogAdapter("lua", &Fake());
}

// AC22: the kept game list of a catalog source loads at the next start without a network call.
void CatalogRestart(const fs::path& root) {
    fs::remove_all(root);
    const Paths paths = MakePaths(root);
    AddCatalog(root / "catalogs", "restart", Manifest("restart", "Kept Catalog",
               R"([{"key":"url","label":"URL","type":"url","required":true}])"));
    WriteSources(paths, "2121", "{\"type\":\"catalog:restart\",\"name\":\"Kept\",\"url\":\"kept\"}");

    const pid_t first = fork();
    if (first == 0) {
        FakeBehavior behavior;
        AddGame(behavior, "g1", "Kept Game", "f1", "Kept Game.nsp", "kept data");
        SetPlan("restart", "kept", behavior);
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        const bool ok = WaitFor([] {
            return SourceOf("kept").online && !SourceOf("kept").refreshing && Games().size() == 1 &&
                   Games()[0].name == "Kept Game";
        }, 5);
        Eden::Remote::Stop();
        _exit(ok ? 0 : 1);
    }
    int status = -1;
    if (first > 0) waitpid(first, &status, 0);
    Expect(first > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "AC22: the first start lists and keeps the catalog source's games");
    Expect(fs::exists(fs::path(paths.config) / "kept" / "catalog.json"),
           "AC22: the catalog source's game list is kept in config/remote/kept/catalog.json");

    const pid_t second = fork();
    if (second == 0) {
        FakeBehavior behavior;
        behavior.list_error = "network is off";
        SetPlan("restart", "kept", behavior);
        g_fake_list_success.store(0);
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        const bool kept = Games().size() == 1 && Games()[0].name == "Kept Game";
        const bool no_call = g_fake_list_success.load() == 0;
        const bool failed = WaitFor([] { return SourceOf("kept").error.find("network is off") != std::string::npos; }, 5);
        const bool still = Games().size() == 1 && Games()[0].name == "Kept Game" && g_fake_list_success.load() == 0;
        Eden::Remote::Stop();
        if (!kept || !no_call || !failed || !still)
            std::fprintf(stderr, "AC22 child: kept=%d no_call=%d failed=%d still=%d\n", kept, no_call, failed, still);
        _exit(kept && no_call && failed && still ? 0 : 1);
    }
    status = -1;
    if (second > 0) waitpid(second, &status, 0);
    Expect(second > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "AC22: the kept game list loads at the next start without a network call");
    ClearPlans();
}

void CatalogSourceChecks(const std::string& url, const fs::path& base, const std::string& ftp_port) {
    const fs::path work = base / "catalog-checks";

    // AC6: a refused or missing catalog is its source's error.
    {
        const fs::path root = work / "source-errors";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "old", Manifest("old", "Old Catalog", "[]", "catalog.lua", "lua", "2"));
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:old\",\"name\":\"Refused\",\"url\":\"x\"},"
                     "{\"type\":\"catalog:gone\",\"name\":\"Missing\",\"url\":\"y\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(SourceOf("refused").error == "contract version not supported",
               "AC6: a source of a refused catalog shows the refusal reason as its error");
        Expect(!SourceOf("missing").error.empty() && SourceOf("missing").error.find("gone") != std::string::npos,
               "AC6: a source of a missing catalog shows the reason as its error");
        Eden::Remote::Stop();
    }

    // AC7: one refused catalog does not stop other sources from listing their games.
    {
        const fs::path root = work / "refused-isolation";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "bad", Manifest("bad", "Bad Catalog", "[]", "catalog.lua", "lua", "2"));
        AddCatalog(root / "catalogs", "good", Manifest("good", "Good Catalog"));
        FakeBehavior behavior;
        AddGame(behavior, "g1", "Good Game", "f1", "Good Game.nsp", "good data");
        SetPlan("good", "", behavior);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:bad\",\"name\":\"RefusedCat\"},"
                     "{\"type\":\"catalog:good\",\"name\":\"GoodCat\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] {
                   return SourceOf("goodcat").online && !SourceOf("goodcat").refreshing && Games().size() == 1;
               }, 5),
               "AC7: one refused catalog does not stop another source from listing its games");
        Expect(SourceOf("refusedcat").error == "contract version not supported",
               "AC7: the refused catalog keeps its reason");
        Expect(Games().size() == 1 && Games()[0].name == "Good Game", "AC7: the other source lists its games");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC8: a required setting without a value gives an error naming the setting.
    {
        const fs::path root = work / "required-setting";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "home", Manifest("home", "Home",
                   R"([{"key":"url","label":"URL","type":"url","required":true}])"));
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:home\",\"name\":\"NoUrl\"},"
                     "{\"type\":\"catalog:home\",\"name\":\"EmptyUrl\",\"url\":\"\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(SourceOf("nourl").error.find("url") != std::string::npos,
               "AC8: a missing required setting gives an error naming the setting");
        Expect(SourceOf("emptyurl").error.find("url") != std::string::npos,
               "AC8: an empty required setting gives an error naming the setting");
        Eden::Remote::Stop();
    }

    // AC9: two sources of one catalog with different settings both list their games.
    {
        const fs::path root = work / "two-sources";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "dual", Manifest("dual", "Dual Catalog",
                   R"([{"key":"url","label":"URL","type":"url","required":true}])"));
        FakeBehavior first;
        AddGame(first, "dual-a", "Dual One", "f1", "Dual One.nsp", "dual one");
        SetPlan("dual", "one", first);
        const std::string second_url = "http://user:pass@nas.local:8080/files";
        FakeBehavior second;
        AddGame(second, "dual-b", "Dual Two", "f2", "Dual Two.nsp", "dual two");
        SetPlan("dual", second_url, second);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:dual\",\"name\":\"First\",\"url\":\"one\"},"
                     "{\"type\":\"catalog:dual\",\"name\":\"Second\",\"url\":\"" + second_url + "\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] {
                   return SourceOf("first").online && !SourceOf("first").refreshing && SourceOf("second").online &&
                          !SourceOf("second").refreshing;
               }, 5),
               "AC9: both sources of one catalog list their games");
        bool has_a = false;
        bool has_b = false;
        for (const Game& game : Games()) {
            if (game.source == "first" && game.id == "dual-a") has_a = true;
            if (game.source == "second" && game.id == "dual-b") has_b = true;
        }
        Expect(SourceOf("first").games == 1 && SourceOf("second").games == 1 && Games().size() == 2 && has_a && has_b,
               "AC9: both sources of one catalog with different settings list their games");
        Expect(SourceOf("second").address == "http://nas.local:8080/files",
               "a catalog source's address hides the URL's user and password");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC10: two catalogs and one RomM source active at the same time; Titles lists all three.
    {
        const fs::path root = work / "titles-three";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "cata", Manifest("cata", "Catalog A"));
        AddCatalog(root / "catalogs", "catb", Manifest("catb", "Catalog B"));
        FakeBehavior behavior_a;
        AddGame(behavior_a, "a1", "Catalog A Game", "fa", "Catalog A.nsp", "catalog a");
        SetPlan("cata", "", behavior_a);
        FakeBehavior behavior_b;
        AddGame(behavior_b, "b1", "Catalog B Game", "fb", "Catalog B.nsp", "catalog b");
        SetPlan("catb", "", behavior_b);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"romm\",\"name\":\"Romm\",\"url\":\"" + url + "\",\"token\":\"rmm_test\"},"
                     "{\"type\":\"catalog:cata\",\"name\":\"CatA\"},"
                     "{\"type\":\"catalog:catb\",\"name\":\"CatB\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] {
                   return SourceOf("romm").online && !SourceOf("romm").refreshing && SourceOf("cata").online &&
                          !SourceOf("cata").refreshing && SourceOf("catb").online && !SourceOf("catb").refreshing;
               }, 8),
               "AC10: two catalogs and one RomM source are active at the same time");
        const std::vector<Title> titles = Titles();
        bool from_romm = false;
        bool from_a = false;
        bool from_b = false;
        for (const Title& title : titles)
            for (const Game& game : title.games) {
                if (game.source == "romm") from_romm = true;
                if (game.source == "cata") from_a = true;
                if (game.source == "catb") from_b = true;
            }
        Expect(Games().size() == 7 && titles.size() == 7, "AC10: all three sources' games are listed");
        Expect(from_romm && from_a && from_b, "AC10: Titles lists games of all three sources");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC13: adapter errors on list become the source error, and the process keeps running.
    {
        const fs::path root = work / "list-error";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "broken", Manifest("broken", "Broken Catalog",
                   R"([{"key":"url","label":"URL","type":"url","required":true}])"));
        FakeBehavior behavior_one;
        behavior_one.list_error = "the server is down";
        SetPlan("broken", "one", behavior_one);
        FakeBehavior behavior_two;
        behavior_two.list_throw = true;
        SetPlan("broken", "two", behavior_two);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:broken\",\"name\":\"BrokenOne\",\"url\":\"one\"},"
                     "{\"type\":\"catalog:broken\",\"name\":\"BrokenTwo\",\"url\":\"two\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] {
                   return SourceOf("brokenone").error == "the server is down" && !SourceOf("brokenone").refreshing &&
                          SourceOf("brokentwo").error.find("adapter crashed") != std::string::npos &&
                          !SourceOf("brokentwo").refreshing;
               }, 5),
               "AC13: adapter errors on list become errors of that source");
        Expect(!SourceOf("brokenone").online && !SourceOf("brokentwo").online && Games().empty() &&
                   Current().sources.size() == 2,
               "AC13: the host check process keeps running");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC15: a secret value in an adapter error is masked in the source error and in the log.
    {
        const fs::path root = work / "secret-mask";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "secretcat",
                   Manifest("secretcat", "Secret Catalog",
                            R"([{"key":"url","label":"URL","type":"url","required":true},
                                {"key":"password","label":"Password","type":"secret"}])"));
        FakeBehavior behavior;
        behavior.list_echo_password = true;
        SetPlan("secretcat", "one", behavior);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:secretcat\",\"name\":\"Secret\",\"url\":\"one\",\"password\":\"hunter2\"}");
        const fs::path log = root / "stderr.log";
        std::fflush(stderr);
        const int saved = dup(STDERR_FILENO);
        const int fd = open(log.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0666);
        const bool captured = saved >= 0 && fd >= 0;
        if (captured) {
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] {
                   return SourceOf("secret").error.find("rejected password") != std::string::npos &&
                          !SourceOf("secret").refreshing;
               }, 5),
               "AC15: the adapter's error becomes the source error");
        if (captured) {
            std::fflush(stderr);
            dup2(saved, STDERR_FILENO);
            close(saved);
        }
        const std::string error = SourceOf("secret").error;
        const std::string logged = Read(log);
        Expect(error.find("***") != std::string::npos && error.find("hunter2") == std::string::npos,
               "AC15: the source error masks the secret as ***");
        Expect(logged.find("rejected password ***") != std::string::npos && logged.find("hunter2") == std::string::npos,
               "AC15: the log masks the secret as ***");
        Eden::Remote::Stop();
        ClearPlans();
    }
}

void CatalogDownloadChecks(const fs::path& base, const std::string& ftp_port) {
    const fs::path work = base / "catalog-checks";

    // AC11 and AC12: one game on two catalogs is one title, downloads from each, and the first
    // source of the title is the first in sources.json order.
    {
        const fs::path root = work / "shared-title";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        const std::string settings = R"([{"key":"url","label":"URL","type":"url","required":true}])";
        AddCatalog(root / "catalogs", "cata", Manifest("cata", "Catalog A", settings));
        AddCatalog(root / "catalogs", "catb", Manifest("catb", "Catalog B", settings));
        FakeBehavior behavior_a;
        AddGame(behavior_a, "shared-a", "Shared Quest", "fa", "Shared One.nsp", Pattern(1, 9000),
                "010000000001AA00");
        SetPlan("cata", "one", behavior_a);
        FakeBehavior behavior_b;
        AddGame(behavior_b, "shared-b", "Shared Quest", "fb", "Shared Two.nsp", Pattern(2, 11000),
                "010000000001AA00");
        SetPlan("catb", "two", behavior_b);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:cata\",\"name\":\"Zeta\",\"url\":\"one\"},"
                     "{\"type\":\"catalog:catb\",\"name\":\"Alpha\",\"url\":\"two\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] {
                   return SourceOf("zeta").online && !SourceOf("zeta").refreshing && SourceOf("alpha").online &&
                          !SourceOf("alpha").refreshing;
               }, 5),
               "AC11: two catalog sources list their games");
        const std::vector<Title> titles = Titles();
        const Title* shared = nullptr;
        for (const Title& title : titles) {
            bool zeta = false;
            bool alpha = false;
            for (const Game& game : title.games) {
                if (game.source == "zeta") zeta = true;
                if (game.source == "alpha") alpha = true;
            }
            if (zeta && alpha) {
                shared = &title;
                break;
            }
        }
        Expect(shared != nullptr && shared->games.size() == 2,
               "AC11: a game that two catalogs have is one title");
        if (shared != nullptr && shared->games.size() == 2)
            Expect(shared->games[0].source == "zeta" && shared->games[1].source == "alpha",
                   "AC12: the first source of a title is the first source in sources.json order that has it");
        else
            Expect(false, "AC12: the first source of a title is the first source in sources.json order that has it");
        Expect(Enqueue("zeta", "shared-a", false) && WaitFor([] { return !Queued("zeta", "shared-a"); }, 10) &&
                   Read(fs::path(paths.roms) / "Shared One.nsp") == Pattern(1, 9000),
               "AC11: the game downloads from the first catalog");
        Expect(Enqueue("alpha", "shared-b", false) && WaitFor([] { return !Queued("alpha", "shared-b"); }, 10) &&
                   Read(fs::path(paths.roms) / "Shared Two.nsp") == Pattern(2, 11000),
               "AC11: the game downloads from the second catalog");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC14: an adapter error on fetch gives a Failed item with its text; the partial file stays.
    {
        const fs::path root = work / "fetch-error";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "fetchfail", Manifest("fetchfail", "Fetch Fail Catalog"));
        FakeBehavior behavior;
        const std::string data = Pattern(7, 10000);
        AddGame(behavior, "g1", "Fetch Fail", "f1", "Partial.nsp", data);
        behavior.fetch_error = "the connection broke";
        behavior.fetch_fail_after = 4000;
        SetPlan("fetchfail", "", behavior);
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:fetchfail\",\"name\":\"FetchFail\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] { return SourceOf("fetchfail").online && !SourceOf("fetchfail").refreshing; }, 5),
               "AC14: the fetch-fail source lists its game");
        Expect(Enqueue("fetchfail", "g1", false) &&
                   WaitFor([] { return Find(Downloads(), "fetchfail", "g1").state == State::failed; }, 10),
               "AC14: an adapter error on fetch gives a Failed item");
        const Download download = Find(Downloads(), "fetchfail", "g1");
        Expect(download.error == "the connection broke",
               "AC14: the Failed item has the adapter's error text");
        const fs::path staged = fs::path(paths.downloads) / "fetchfail" / "g1" / "Partial.nsp";
        Expect(fs::exists(staged) && Read(staged) == data.substr(0, 4000),
               "AC14: the partial file stays in .remote-downloads after a fetch error");
        Expect(!fs::exists(fs::path(paths.roms) / "Partial.nsp"), "AC14: nothing is moved to roms/");
        Cancel("fetchfail", "g1");
        (void)WaitFor([&] { return !fs::exists(staged); }, 3);
        Eden::Remote::Stop();
        ClearPlans();
    }
}

void HashChecks(const fs::path& base, const std::string& ftp_port) {
    const fs::path work = base / "catalog-checks";
    // AC16, AC17, AC19: a matching sha256 or crc32 hash installs the file; a mismatch deletes it,
    // marks the item Failed and names the hash.
    // AC20, AC21: sha1 and md5 are checked by size alone; no hash is checked by size as today.
    const fs::path root = work / "hashes";
    fs::remove_all(root);
    const Paths paths = MakePaths(root);
    AddCatalog(root / "catalogs", "hashcat", Manifest("hashcat", "Hash Catalog"));
    FakeBehavior behavior;
    const std::string sha_abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const std::string bad_sha = "0000000000000000000000000000000000000000000000000000000000000000";
    const std::string bad_crc = "00000000";
    AddGame(behavior, "sha-ok", "SHA Good", "f1", "ShaGood.nsp", "abc", "", HashAlgorithm::sha256, sha_abc);
    AddGame(behavior, "sha-bad", "SHA Bad", "f2", "ShaBad.nsp", "abc", "", HashAlgorithm::sha256, bad_sha);
    AddGame(behavior, "crc-ok", "CRC Good", "f3", "CrcGood.nsp", "123456789", "", HashAlgorithm::crc, "cbf43926");
    AddGame(behavior, "crc-bad", "CRC Bad", "f4", "CrcBad.nsp", "123456789", "", HashAlgorithm::crc, bad_crc);
    AddGame(behavior, "sha1-ok", "SHA1 Good", "f5", "Sha1Good.nsp", "abc", "", HashAlgorithm::sha1,
            std::string(40, '0'));
    AddGame(behavior, "md5-ok", "MD5 Good", "f6", "Md5Good.nsp", "abcdef", "", HashAlgorithm::md5,
            std::string(32, '0'));
    AddGame(behavior, "sha1-size", "SHA1 Size", "f7", "Sha1Size.nsp", "abc", "", HashAlgorithm::sha1,
            std::string(40, '0'));
    behavior.games.back().files[0].size = 5;
    AddGame(behavior, "none-ok", "No Hash Good", "f8", "NoHashGood.nsp", "abcd");
    AddGame(behavior, "none-bad", "No Hash Bad", "f9", "NoHashBad.nsp", "abcd");
    behavior.games.back().files[0].size = 8;
    SetPlan("hashcat", "", behavior);
    WriteSources(paths, ftp_port, "{\"type\":\"catalog:hashcat\",\"name\":\"Hash\"}");
    Eden::Remote::Start(paths, CopyCover, ListFolder);
    Expect(WaitFor([] { return SourceOf("hash").online && !SourceOf("hash").refreshing; }, 5),
           "hash check: the hash catalog source lists its games");

    Expect(Enqueue("hash", "sha-ok", false) && WaitFor([] { return !Queued("hash", "sha-ok"); }, 10) &&
               Read(fs::path(paths.roms) / "ShaGood.nsp") == "abc",
           "AC16: a file whose sha256 hash matches is installed");
    Expect(Enqueue("hash", "sha-bad", false) &&
               WaitFor([] { return Find(Downloads(), "hash", "sha-bad").state == State::failed; }, 10),
           "AC17: a file whose sha256 hash does not match fails the item");
    {
        const Download download = Find(Downloads(), "hash", "sha-bad");
        Expect(download.error.find("sha256") != std::string::npos && download.error.find(bad_sha) != std::string::npos,
               "AC17: the failure reason names the hash");
        Expect(!fs::exists(fs::path(paths.downloads) / "hash" / "sha-bad" / "ShaBad.nsp") &&
                   !fs::exists(fs::path(paths.roms) / "ShaBad.nsp"),
               "AC17: a mismatched file is deleted");
    }
    Cancel("hash", "sha-bad");
    (void)WaitFor([] { return !Queued("hash", "sha-bad"); }, 3);

    Expect(Enqueue("hash", "crc-ok", false) && WaitFor([] { return !Queued("hash", "crc-ok"); }, 10) &&
               Read(fs::path(paths.roms) / "CrcGood.nsp") == "123456789",
           "AC19: a file whose crc32 hash matches is installed");
    Expect(Enqueue("hash", "crc-bad", false) &&
               WaitFor([] { return Find(Downloads(), "hash", "crc-bad").state == State::failed; }, 10),
           "AC19: a file whose crc32 hash does not match fails the item");
    {
        const Download download = Find(Downloads(), "hash", "crc-bad");
        Expect(download.error.find("crc32") != std::string::npos && download.error.find(bad_crc) != std::string::npos,
               "AC19: the crc32 failure reason names the hash");
        Expect(!fs::exists(fs::path(paths.downloads) / "hash" / "crc-bad" / "CrcBad.nsp") &&
                   !fs::exists(fs::path(paths.roms) / "CrcBad.nsp"),
               "AC19: a crc32 mismatch deletes the file");
    }
    Cancel("hash", "crc-bad");
    (void)WaitFor([] { return !Queued("hash", "crc-bad"); }, 3);

    Expect(Enqueue("hash", "sha1-ok", false) && WaitFor([] { return !Queued("hash", "sha1-ok"); }, 10) &&
               Read(fs::path(paths.roms) / "Sha1Good.nsp") == "abc",
           "AC20: a file with only a sha1 hash is checked by size; the hash is ignored");
    Expect(Enqueue("hash", "md5-ok", false) && WaitFor([] { return !Queued("hash", "md5-ok"); }, 10) &&
               Read(fs::path(paths.roms) / "Md5Good.nsp") == "abcdef",
           "AC20: a file with only an md5 hash is checked by size; the hash is ignored");
    Expect(Enqueue("hash", "sha1-size", false) &&
               WaitFor([] { return Find(Downloads(), "hash", "sha1-size").state == State::failed; }, 10) &&
               Find(Downloads(), "hash", "sha1-size").error.find("incomplete") != std::string::npos,
           "AC20: a file with a sha1 hash and another size fails the size check");
    Cancel("hash", "sha1-size");
    (void)WaitFor([] { return !Queued("hash", "sha1-size"); }, 3);

    Expect(Enqueue("hash", "none-ok", false) && WaitFor([] { return !Queued("hash", "none-ok"); }, 10) &&
               Read(fs::path(paths.roms) / "NoHashGood.nsp") == "abcd",
           "AC21: a file without a hash is checked by size, as today");
    Expect(Enqueue("hash", "none-bad", false) &&
               WaitFor([] { return Find(Downloads(), "hash", "none-bad").state == State::failed; }, 10) &&
               Find(Downloads(), "hash", "none-bad").error.find("incomplete") != std::string::npos,
           "AC21: a file without a hash and another size fails the size check");
    Cancel("hash", "none-bad");
    (void)WaitFor([] { return !Queued("hash", "none-bad"); }, 3);
    Eden::Remote::Stop();
    ClearPlans();
}

void HashResumeCheck(const fs::path& base, const std::string& ftp_port) {
    const fs::path root = base / "catalog-checks" / "hash-resume";
    fs::remove_all(root);
    const Paths paths = MakePaths(root);
    AddCatalog(root / "catalogs", "resume", Manifest("resume", "Resume Catalog"));
    const std::string data = Pattern(11, 10000000);
    FakeBehavior behavior;
    AddGame(behavior, "resume", "Resume Game", "f1", "Resume.nsp", data, "", HashAlgorithm::sha256, Sha256Hex(data));
    behavior.fetch_stall = true;
    behavior.fetch_stall_after = 6u * 1024u * 1024u;
    behavior.fetch_stall_first_only = true;
    SetPlan("resume", "", behavior);
    WriteSources(paths, ftp_port, "{\"type\":\"catalog:resume\",\"name\":\"Resume\"}");
    Eden::Remote::Start(paths, CopyCover, ListFolder);
    Expect(WaitFor([] { return SourceOf("resume").online && !SourceOf("resume").refreshing; }, 5),
           "AC18: the resume source lists its game");
    g_fake_last_offset.store(0);
    Expect(Enqueue("resume", "resume", false), "AC18: the resumable game is queued");
    Expect(WaitFor([] {
               const Download download = Find(Downloads(), "resume", "resume");
               return download.state == State::downloading && download.done >= 6u * 1024u * 1024u;
           }, 10),
           "AC18: the download stops in the middle");
    Eden::Remote::Stop();
    Expect(Find(Downloads(), "resume", "resume").state == State::queued,
           "AC18: the stopped download is queued to go on");
    Eden::Remote::Start(paths, CopyCover, ListFolder);
    Expect(WaitFor([] { return !Queued("resume", "resume"); }, 20),
           "AC18: the download resumes and finishes");
    Expect(g_fake_last_offset.load() > 0, "AC18: the resumed download asked its source from an offset");
    Expect(Read(fs::path(paths.roms) / "Resume.nsp") == data,
           "AC18: the hash check passes for a download that stops in the middle and resumes");
    Eden::Remote::Stop();
    ClearPlans();
}
std::uint64_t FreeAt(const fs::path& path) {
    struct statfs info {};
    if (statfs(path.c_str(), &info) != 0) return 0;
    return static_cast<std::uint64_t>(info.f_bavail) * static_cast<std::uint64_t>(info.f_bsize);
}

void QueueChecks(const fs::path& base, const std::string& ftp_port) {
    const fs::path work = base / "queue-checks";
    const std::string settings = R"([{"key":"url","label":"URL","type":"url","required":true}])";
    const auto wait_online = [](const std::string& key) {
        return WaitFor([key] {
            const SourceStatus source = SourceOf(key);
            return source.online && !source.refreshing;
        }, 5);
    };
    const auto reload = [&](const Paths& paths, const fs::path& dummy_root) {
        Eden::Remote::Stop();
        const Paths dummy = MakePaths(dummy_root);
        WriteSources(dummy, ftp_port, "");
        Eden::Remote::Start(dummy, CopyCover, ListFolder);
        Eden::Remote::Stop();
        Eden::Remote::Start(paths, CopyCover, ListFolder);
    };
    const auto enqueue_all = [](const std::string& source, const std::string& id, bool first) {
        QueueItem item;
        item.source = source;
        item.id = id;
        item.pick = Pick::everything;
        item.first = first;
        return Enqueue(item);
    };

    // AC1 and AC2: Download queues the game file alone; Get everything queues every file.
    {
        const fs::path root = work / "picked";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "g", "Picked Game", "fg", "Picked Game.nsp", Pattern(1, 4096));
        behavior.games.back().files.push_back({"fu", "Picked [UPD].nsp", 2048, FileKind::update, HashAlgorithm::none, ""});
        behavior.data["fu"] = Pattern(2, 2048);
        behavior.games.back().files.push_back({"fd", "Picked [DLC].nsp", 1024, FileKind::dlc, HashAlgorithm::none, ""});
        behavior.data["fd"] = Pattern(3, 1024);
        SetPlan("pickcat", "", behavior);
        AddCatalog(root / "catalogs", "pickcat", Manifest("pickcat", "Pick Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:pickcat\",\"name\":\"Pick\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("pick"), "AC1: the picked-files source lists its game");
        Expect(Enqueue("pick", "g", false) && WaitFor([] { return !Queued("pick", "g"); }, 10),
               "AC1: Download queues the game");
        Expect(Read(fs::path(paths.roms) / "Picked Game.nsp") == Pattern(1, 4096) &&
                   !fs::exists(fs::path(paths.updates) / "Picked [UPD].nsp") &&
                   !fs::exists(fs::path(paths.updates) / "Picked [DLC].nsp"),
               "AC1: Download queues only the game file");
        Expect(Enqueue(QueueItem{"", "pick", "g", Pick::everything, "", false}) &&
                   WaitFor([] { return !Queued("pick", "g"); }, 10),
               "AC2: Get everything queues the game");
        Expect(Read(fs::path(paths.roms) / "Picked Game.nsp") == Pattern(1, 4096) &&
                   Read(fs::path(paths.updates) / "Picked [UPD].nsp") == Pattern(2, 2048) &&
                   Read(fs::path(paths.updates) / "Picked [DLC].nsp") == Pattern(3, 1024),
               "AC2: Get everything queues the game plus each update and DLC file");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC3: an update file of an installed game is queued alone by its file name.
    {
        const fs::path root = work / "update-alone";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "g1", "Installed Game", "fg1", "Installed Game.nsp", Pattern(4, 2000));
        AddGame(behavior, "g2", "Other Game", "fg2", "Other Game.nsp", Pattern(5, 2000));
        behavior.games[0].files.push_back({"u1", "Patch [v1].nsp", 500, FileKind::update, HashAlgorithm::none, ""});
        behavior.data["u1"] = Pattern(6, 500);
        behavior.games[1].files.push_back({"u2", "Patch [v2].nsp", 600, FileKind::update, HashAlgorithm::none, ""});
        behavior.data["u2"] = Pattern(7, 600);
        SetPlan("addoncat", "", behavior);
        AddCatalog(root / "catalogs", "addoncat", Manifest("addoncat", "Addon Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:addoncat\",\"name\":\"Addon\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("addon"), "AC3: the update-alone source lists its games");
        Write(fs::path(paths.roms) / "Installed Game.nsp", "installed");
        QueueItem one;
        one.source = "addon";
        one.id = "g1";
        one.pick = Pick::file;
        one.file = "Patch [v1].nsp";
        Expect(Enqueue(one) && WaitFor([] { return !Queued("addon", "g1"); }, 10),
               "AC3: an update file of an installed game is queued alone");
        Expect(Read(fs::path(paths.updates) / "Patch [v1].nsp") == Pattern(6, 500) &&
                   !fs::exists(fs::path(paths.downloads) / "addon" / "g1" / "Installed Game.nsp"),
               "AC3: the update alone downloads, not the game file");
        std::string error;
        Expect(!Enqueue(one, &error) && error.find("updates") != std::string::npos,
               "AC3: an update file whose name is in the updates folder is refused");
        QueueItem other;
        other.source = "addon";
        other.id = "g2";
        other.pick = Pick::file;
        other.file = "Patch [v2].nsp";
        Expect(Enqueue(other, nullptr) && WaitFor([] { return !Queued("addon", "g2"); }, 10) &&
                   Read(fs::path(paths.updates) / "Patch [v2].nsp") == Pattern(7, 600) &&
                   !fs::exists(fs::path(paths.downloads) / "addon" / "g2" / "Other Game.nsp"),
               "AC3: another update file name is compared by name only");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC4: an item with no named source downloads from the first source in sources.json order.
    {
        const fs::path root = work / "default-source";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "cata", Manifest("cata", "Catalog A", settings));
        AddCatalog(root / "catalogs", "catb", Manifest("catb", "Catalog B", settings));
        FakeBehavior first;
        AddGame(first, "ga", "Shared Title", "fa", "First Copy.nsp", Pattern(8, 3000), "010000000001DD00");
        SetPlan("cata", "one", first);
        FakeBehavior second;
        AddGame(second, "gb", "Shared Title", "fb", "Second Copy.nsp", Pattern(9, 4000), "010000000001DD00");
        SetPlan("catb", "two", second);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:cata\",\"name\":\"Zeta\",\"url\":\"one\"},"
                     "{\"type\":\"catalog:catb\",\"name\":\"Alpha\",\"url\":\"two\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("zeta") && wait_online("alpha"), "AC4: both sources list their games");
        QueueItem item;
        item.title = "title:010000000001DD00";
        item.pick = Pick::game;
        Expect(Enqueue(item) && WaitFor([] { return !Queued("zeta", "ga"); }, 10),
               "AC4: an item with no named source uses the first source that has the title");
        Expect(Read(fs::path(paths.roms) / "First Copy.nsp") == Pattern(8, 3000) &&
                   !fs::exists(fs::path(paths.roms) / "Second Copy.nsp") &&
                   Find(Downloads(), "alpha", "gb").id.empty(),
               "AC4: it downloads from the first source in sources.json order");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC5: Download and play puts the item ahead of every waiting item.
    {
        const fs::path root = work / "first-waiting";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "a", "Alpha", "fa", "Alpha.nsp", Pattern(10, 1000));
        AddGame(behavior, "b", "Beta", "fb", "Beta.nsp", Pattern(11, 1000));
        AddGame(behavior, "c", "Gamma", "fc", "Gamma.nsp", Pattern(12, 1000));
        SetPlan("ordercat", "", behavior);
        AddCatalog(root / "catalogs", "ordercat", Manifest("ordercat", "Order Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:ordercat\",\"name\":\"Order\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("order"), "AC5: the order source lists its games");
        Eden::Remote::Stop();
        Expect(Enqueue("order", "a", false) && Enqueue("order", "b", false), "AC5: two items wait");
        QueueItem first;
        first.source = "order";
        first.id = "c";
        first.first = true;
        Expect(Enqueue(first), "AC5: Download and play queues its item");
        const std::vector<Download> waiting = Downloads();
        Expect(waiting.size() == 3 && waiting[0].id == "c" && waiting[1].id == "a" && waiting[2].id == "b",
               "AC5: Download and play puts the item ahead of every waiting item");
        ClearFetchLog();
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] { return !Queued("order", "a") && !Queued("order", "b") && !Queued("order", "c"); }, 10),
               "AC5: the queued items finish");
        const std::vector<std::string> log = FetchLog();
        Expect(log.size() >= 3 && log[0].find("|fc@") != std::string::npos,
               "AC5: the first waiting item downloads first");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC6 to AC9: pause, the next waiting item starts, pause survives restart, resume continues.
    {
        const fs::path root = work / "pause-resume";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        const std::string big = Pattern(21, 12u << 20);
        AddGame(behavior, "big", "Big Game", "fbig", "Big Game.nsp", big);
        AddGame(behavior, "small", "Small Game", "fsmall", "Small Game.nsp", Pattern(22, 1000));
        behavior.fetch_stall = true;
        behavior.fetch_stall_after = 6u << 20;
        behavior.fetch_stall_first_only = true;
        SetPlan("pausecat", "", behavior);
        AddCatalog(root / "catalogs", "pausecat", Manifest("pausecat", "Pause Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:pausecat\",\"name\":\"Pause\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("pause"), "AC6: the pause source lists its games");
        Expect(Enqueue("pause", "big", false), "AC6: the big game is queued");
        Expect(WaitFor([] {
                   const Download d = Find(Downloads(), "pause", "big");
                   return d.state == State::downloading && d.done >= 6u * 1024u * 1024u;
               }, 10),
               "AC6: the big game is downloading");
        Expect(Enqueue("pause", "small", false), "AC6: a second item waits");
        Expect(Pause("pause", "big"), "AC6: Pause takes the active item");
        Expect(WaitFor([] { return Find(Downloads(), "pause", "big").state == State::paused; }, 10),
               "AC6: Pause sets the item to Paused");
        Expect(WaitFor([] { return !Queued("pause", "small"); }, 10) &&
                   Read(fs::path(paths.roms) / "Small Game.nsp") == Pattern(22, 1000),
               "AC6: Pause starts the next waiting item");
        Eden::Remote::Stop();
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(Find(Downloads(), "pause", "big").state == State::paused,
               "AC7: a Paused item stays Paused when the download sources stop and start");
        g_fake_last_offset.store(0);
        Expect(Resume("pause", "big"), "AC8: Resume puts the item back to Queued");
        Expect(WaitFor([] { return !Queued("pause", "big"); }, 20),
               "AC8: the resumed item finishes");
        Expect(g_fake_last_offset.load() > 0, "AC8: Resume continues from the partial file");
        Expect(Read(fs::path(paths.roms) / "Big Game.nsp") == big,
               "AC9: after pause and resume the file equals the server file");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC10: Stop because a game starts puts the active item back to Queued and it continues.
    {
        const fs::path root = work / "stop-resume";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        const std::string data = Pattern(31, 12u << 20);
        AddGame(behavior, "g", "Stop Game", "f1", "Stop Game.nsp", data);
        behavior.fetch_stall = true;
        behavior.fetch_stall_after = 6u << 20;
        behavior.fetch_stall_first_only = true;
        SetPlan("stopcat", "", behavior);
        AddCatalog(root / "catalogs", "stopcat", Manifest("stopcat", "Stop Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:stopcat\",\"name\":\"Stop\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("stop"), "AC10: the stop source lists its game");
        Expect(Enqueue("stop", "g", false), "AC10: the game is queued");
        Expect(WaitFor([] {
                   const Download d = Find(Downloads(), "stop", "g");
                   return d.state == State::downloading && d.done >= 6u * 1024u * 1024u;
               }, 10),
               "AC10: the game is downloading");
        Eden::Remote::Stop();
        Expect(Find(Downloads(), "stop", "g").state == State::queued,
               "AC10: stopping for a game puts the active item back to Queued");
        g_fake_last_offset.store(0);
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] { return !Queued("stop", "g"); }, 20), "AC10: the item continues on the next start");
        Expect(g_fake_last_offset.load() > 0 && Read(fs::path(paths.roms) / "Stop Game.nsp") == data,
               "AC10: it continues from its partial file and finishes");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC11: moving a waiting item changes the download order.
    {
        const fs::path root = work / "reorder";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "a", "Move A", "fa", "Move A.nsp", Pattern(41, 1000));
        AddGame(behavior, "b", "Move B", "fb", "Move B.nsp", Pattern(42, 1000));
        AddGame(behavior, "c", "Move C", "fc", "Move C.nsp", Pattern(43, 1000));
        SetPlan("movecat", "", behavior);
        AddCatalog(root / "catalogs", "movecat", Manifest("movecat", "Move Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:movecat\",\"name\":\"Move\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("move"), "AC11: the move source lists its games");
        Eden::Remote::Stop();
        Expect(Enqueue("move", "a", false) && Enqueue("move", "b", false) && Enqueue("move", "c", false),
               "AC11: three items wait");
        Expect(Move("move", "c", 0), "AC11: Move moves a waiting item");
        const std::vector<Download> order = Downloads();
        Expect(order.size() == 3 && order[0].id == "c" && order[1].id == "a" && order[2].id == "b",
               "AC11: moving a waiting item changes the queue order");
        ClearFetchLog();
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] { return !Queued("move", "a") && !Queued("move", "b") && !Queued("move", "c"); }, 10),
               "AC11: the reordered items finish");
        const std::vector<std::string> log = FetchLog();
        Expect(log.size() >= 3 && log[0].find("|fc@") != std::string::npos,
               "AC11: moving a waiting item changes the download order");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC12: queue order and Paused state survive a restart.
    {
        const fs::path root = work / "queue-restart";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "a", "Keep A", "fa", "Keep A.nsp", Pattern(51, 1000));
        AddGame(behavior, "b", "Keep B", "fb", "Keep B.nsp", Pattern(52, 1000));
        AddGame(behavior, "c", "Keep C", "fc", "Keep C.nsp", Pattern(53, 1000));
        behavior.fetch_stall = true;
        behavior.fetch_stall_after = 0;
        SetPlan("keepcat", "", behavior);
        AddCatalog(root / "catalogs", "keepcat", Manifest("keepcat", "Keep Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:keepcat\",\"name\":\"Persist\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("persist"), "AC12: the restart source lists its games");
        Eden::Remote::Stop();
        Expect(Enqueue("persist", "a", false) && Enqueue("persist", "b", false) && Enqueue("persist", "c", false),
               "AC12: three items enter the queue");
        Expect(Pause("persist", "b") && Move("persist", "c", 0), "AC12: pause and move the queue");
        reload(paths, work / "queue-restart-dummy");
        const std::vector<Download> list = Downloads();
        Expect(list.size() == 3 && list[0].id == "c" && list[1].id == "a" && list[2].id == "b",
               "AC12: the queue order survives a restart");
        Expect(!list.empty() && list.back().state == State::paused, "AC12: each Paused state survives a restart");
        Eden::Remote::Stop();
        Cancel("persist", "a");
        Cancel("persist", "b");
        Cancel("persist", "c");
        (void)WaitFor([] { return Downloads().empty(); }, 5);
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC13: an old queue file loads, and each item keeps all files of its game.
    {
        const fs::path root = work / "old-queue";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "g", "Old Queue Game", "fg", "Old Queue Game.nsp", Pattern(61, 3000));
        behavior.games.back().files.push_back({"fu", "Old Queue [UPD].nsp", 1500, FileKind::update, HashAlgorithm::none, ""});
        behavior.data["fu"] = Pattern(62, 1500);
        SetPlan("oldqcat", "", behavior);
        AddCatalog(root / "catalogs", "oldqcat", Manifest("oldqcat", "Old Queue Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:oldqcat\",\"name\":\"OldQueue\"}");
        Write(fs::path(paths.config) / "queue.json", "[{\"source\":\"oldqueue\",\"id\":\"g\"}]");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] { return !Queued("oldqueue", "g"); }, 10),
               "AC13: an old queue file still loads");
        Expect(Read(fs::path(paths.roms) / "Old Queue Game.nsp") == Pattern(61, 3000) &&
                   Read(fs::path(paths.updates) / "Old Queue [UPD].nsp") == Pattern(62, 1500),
               "AC13: each item from an old queue file keeps all files of its game");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC14: a source change deletes partial files and restarts from byte 0 on the new source.
    {
        const fs::path root = work / "source-change";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "cata", Manifest("cata", "Catalog A", settings));
        AddCatalog(root / "catalogs", "catb", Manifest("catb", "Catalog B", settings));
        FakeBehavior first;
        first.fetch_stall = true;
        first.fetch_stall_after = 2u << 20;
        AddGame(first, "ga", "Changed Title", "fa", "Changed Title.nsp", Pattern(71, 9u << 20), "010000000001EE00");
        SetPlan("cata", "one", first);
        FakeBehavior second;
        const std::string data_b = Pattern(72, 9u << 20);
        AddGame(second, "gb", "Changed Title", "fb", "Changed Title.nsp", data_b, "010000000001EE00");
        SetPlan("catb", "two", second);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:cata\",\"name\":\"Zeta\",\"url\":\"one\"},"
                     "{\"type\":\"catalog:catb\",\"name\":\"Alpha\",\"url\":\"two\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("zeta") && wait_online("alpha"), "AC14: both sources list the title");
        Expect(Enqueue("zeta", "ga", false), "AC14: the item enters from the first source");
        Expect(WaitFor([] {
                   const Download d = Find(Downloads(), "zeta", "ga");
                   return d.state == State::downloading && d.done >= 2u * 1024u * 1024u;
               }, 10),
               "AC14: the item has a partial file");
        const fs::path old_staged = fs::path(paths.downloads) / "zeta" / "ga" / "Changed Title.nsp";
        Expect(fs::exists(old_staged), "AC14: the partial file is in .remote-downloads");
        ClearFetchLog();
        std::string error;
        Expect(ChangeSource("zeta", "ga", "alpha", &error), "AC14: ChangeSource accepts the new source");
        const fs::path final_path = fs::path(paths.roms) / "Changed Title.nsp";
        Expect(WaitFor([&] { return fs::exists(final_path) && fs::file_size(final_path) == data_b.size(); }, 20),
               "AC14: the item downloads from the new source");
        Expect(Read(final_path) == data_b && !fs::exists(old_staged),
               "AC14: the partial files are deleted and the new source is used");
        const std::vector<std::string> log = FetchLog();
        const bool from_zero = std::any_of(log.begin(), log.end(),
                                           [](const std::string& line) { return line.find("catb|two|fb@0") != std::string::npos; });
        Expect(from_zero, "AC14: the download restarts from byte 0 on the new source");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC15: a retry of a Failed item from another source downloads the title from that source.
    {
        const fs::path root = work / "retry-source";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        AddCatalog(root / "catalogs", "cata", Manifest("cata", "Catalog A", settings));
        AddCatalog(root / "catalogs", "catb", Manifest("catb", "Catalog B", settings));
        FakeBehavior first;
        first.fetch_error = "the link is down";
        first.fetch_fail_after = 4000;
        AddGame(first, "ga", "Retry Title", "fa", "Retry Title.nsp", Pattern(81, 10000), "010000000001FF00");
        SetPlan("cata", "one", first);
        FakeBehavior second;
        const std::string data_b = Pattern(82, 12000);
        AddGame(second, "gb", "Retry Title", "fb", "Retry Title.nsp", data_b, "010000000001FF00");
        SetPlan("catb", "two", second);
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:cata\",\"name\":\"Zeta\",\"url\":\"one\"},"
                     "{\"type\":\"catalog:catb\",\"name\":\"Alpha\",\"url\":\"two\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("zeta") && wait_online("alpha"), "AC15: both sources list the title");
        Expect(Enqueue("zeta", "ga", false) &&
                   WaitFor([] { return Find(Downloads(), "zeta", "ga").state == State::failed; }, 10),
               "AC15: the first source fails the item");
        const fs::path old_staged = fs::path(paths.downloads) / "zeta" / "ga" / "Retry Title.nsp";
        Expect(fs::exists(old_staged), "AC15: the failed item has a partial file");
        ClearFetchLog();
        QueueItem retry;
        retry.source = "alpha";
        retry.id = "gb";
        retry.pick = Pick::game;
        std::string error;
        Expect(Enqueue(retry, &error), "AC15: the Failed item retries from another source");
        const fs::path final_path = fs::path(paths.roms) / "Retry Title.nsp";
        Expect(WaitFor([&] { return fs::exists(final_path) && fs::file_size(final_path) == data_b.size(); }, 10) &&
                   Read(final_path) == data_b && !fs::exists(old_staged),
               "AC15: the title downloads from the other source");
        const std::vector<std::string> log = FetchLog();
        Expect(std::any_of(log.begin(), log.end(),
                           [](const std::string& line) { return line.find("catb|two|fb@0") != std::string::npos; }),
               "AC15: the retry downloads from byte 0 of the other source");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC16: Cancel deletes the item's partial files.
    {
        const fs::path root = work / "cancel-partial";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "g", "Cancel Game", "fg", "Cancel Game.nsp", Pattern(91, 6u << 20));
        behavior.fetch_stall = true;
        behavior.fetch_stall_after = 1u << 20;
        SetPlan("cancelcat", "", behavior);
        AddCatalog(root / "catalogs", "cancelcat", Manifest("cancelcat", "Cancel Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:cancelcat\",\"name\":\"Cancel\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("cancel"), "AC16: the cancel source lists its game");
        Expect(Enqueue("cancel", "g", false), "AC16: the game is queued");
        const fs::path staged = fs::path(paths.downloads) / "cancel" / "g" / "Cancel Game.nsp";
        Expect(WaitFor([&] { return fs::exists(staged); }, 10), "AC16: the partial file exists");
        Expect(Cancel("cancel", "g"), "AC16: Cancel takes the item out of the queue");
        Expect(WaitFor([&] { return !fs::exists(staged) && !Queued("cancel", "g"); }, 10),
               "AC16: Cancel deletes the partial files");
        Expect(!fs::exists(fs::path(paths.roms) / "Cancel Game.nsp"), "AC16: nothing is moved to roms/");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC17 and AC18: the Finished list shows name, size and source, keeps the last 50, survives restart.
    {
        const fs::path root = work / "finished";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        for (int i = 0; i <= 50; ++i) {
            char id[8], name[32], file[32];
            std::snprintf(id, sizeof(id), "g%02d", i);
            std::snprintf(name, sizeof(name), "Finish Game %02d", i);
            std::snprintf(file, sizeof(file), "Finish Game %02d.nsp", i);
            AddGame(behavior, id, name, std::string("f") + id, file, std::string(1, static_cast<char>('A' + (i % 26))));
        }
        SetPlan("finishcat", "", behavior);
        AddCatalog(root / "catalogs", "finishcat", Manifest("finishcat", "Finish Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:finishcat\",\"name\":\"Finish\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("finish"), "AC17: the finish source lists its games");
        Expect(Enqueue("finish", "g00", false) &&
                   WaitFor([] { return !Queued("finish", "g00"); }, 10),
               "AC17: an item finishes");
        {
            const std::vector<FinishedItem> list = Finished();
            Expect(list.size() == 1 && list[0].name == "Finish Game 00" && list[0].size == 1 &&
                       list[0].source == "finish",
                   "AC17: the Finished list shows its name, size and source");
        }
        bool all_done = true;
        for (int i = 1; i <= 50; ++i) {
            char id[8];
            std::snprintf(id, sizeof(id), "g%02d", i);
            all_done = Enqueue("finish", id, false) &&
                       WaitFor([&] { return !Queued("finish", id); }, 10) && all_done;
        }
        Expect(all_done, "AC18: 50 more items finish");
        {
            const std::vector<FinishedItem> list = Finished();
            Expect(list.size() == 50 && list.front().name == "Finish Game 01" &&
                       list.back().name == "Finish Game 50",
                   "AC18: the Finished list keeps the last 50 items");
        }
        reload(paths, work / "finished-dummy");
        {
            const std::vector<FinishedItem> list = Finished();
            Expect(list.size() == 50 && list.front().name == "Finish Game 01" &&
                       list.back().name == "Finish Game 50",
                   "AC18: the Finished list survives a restart");
        }
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC19 to AC21: the space check refuses with free and missing space; a size 0 item enters.
    {
        const fs::path root = work / "space-check";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        const std::uint64_t free = FreeAt(fs::path(paths.roms));
        const std::uint64_t mib = 1u << 20;
        FakeBehavior behavior;
        AddGame(behavior, "first", "First Big", "f1", "First Big.nsp", "");
        const std::uint64_t size1 = free > (600 * mib) ? free - (600 * mib) : free / 2;
        behavior.games.back().files[0].size = size1;
        AddGame(behavior, "second", "Second Big", "f2", "Second Big.nsp", "");
        const std::uint64_t size2 = free > (600 * mib) ? (400 * mib) : (free / 2 + mib);
        behavior.games.back().files[0].size = size2;
        AddGame(behavior, "huge", "Huge Game", "f3", "Huge Game.nsp", "");
        behavior.games.back().files[0].size = 1ull << 50;
        AddGame(behavior, "zero", "Zero Size", "f4", "Zero Size.nsp", "abcd");
        behavior.games.back().files[0].size = 0;
        SetPlan("spacecat", "", behavior);
        AddCatalog(root / "catalogs", "spacecat", Manifest("spacecat", "Space Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:spacecat\",\"name\":\"Space\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("space"), "AC19: the space source lists its games");
        Eden::Remote::Stop();
        Expect(Enqueue("space", "first", false), "AC19: the first item enters the queue");
        QueueItem second;
        second.source = "space";
        second.id = "second";
        second.pick = Pick::game;
        std::string error;
        Expect(!Enqueue(second, &error),
               "AC19: the space check refuses an item when free space is below queue needs plus 256 MB");
        Expect(error.find("free") != std::string::npos && error.find("missing") != std::string::npos,
               "AC20: the refusal reports the free space and the missing space");
        QueueItem huge;
        huge.source = "space";
        huge.id = "huge";
        huge.pick = Pick::game;
        std::string huge_error;
        Expect(!Enqueue(huge, &huge_error) && huge_error.find("free") != std::string::npos &&
                   huge_error.find("missing") != std::string::npos,
               "AC20: an item larger than free space is refused with free and missing space");
        Expect(Cancel("space", "first"), "AC19: the first item is cancelled");
        Expect(Enqueue("space", "zero", false), "AC21: an item with size 0 enters the queue");
        {
            const Download download = Find(Downloads(), "space", "zero");
            Expect(download.state == State::queued && download.total == 0,
                   "AC21: the size 0 item has its size marked as unknown (0)");
        }
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(WaitFor([] { return !Queued("space", "zero"); }, 10) &&
                   Read(fs::path(paths.roms) / "Zero Size.nsp") == "abcd",
               "AC21: the size 0 item downloads");
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC22: files move to roms/ and updates/ only after each passes its hash check.
    {
        const fs::path root = work / "hash-before-move";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior behavior;
        AddGame(behavior, "g", "Move Game", "fg", "Move Game.nsp", Pattern(101, 1000), "",
                HashAlgorithm::sha256, std::string(64, '0'));
        const std::string update = Pattern(102, 2000);
        behavior.games.back().files.push_back(
            {"fu", "Move Game [UPD].nsp", 2000, FileKind::update, HashAlgorithm::sha256, Sha256Hex(update)});
        behavior.data["fu"] = update;
        SetPlan("hmcat", "", behavior);
        AddCatalog(root / "catalogs", "hmcat", Manifest("hmcat", "Hash Move Catalog"));
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:hmcat\",\"name\":\"HashMove\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("hashmove"), "AC22: the hash move source lists its game");
        Expect(enqueue_all("hashmove", "g", false) &&
                   WaitFor([] { return Find(Downloads(), "hashmove", "g").state == State::failed; }, 10),
               "AC22: a file with a bad hash fails the item");
        const fs::path staged_update = fs::path(paths.downloads) / "hashmove" / "g" / "Move Game [UPD].nsp";
        Expect(!fs::exists(fs::path(paths.roms) / "Move Game.nsp") &&
                   !fs::exists(fs::path(paths.updates) / "Move Game [UPD].nsp") && fs::exists(staged_update),
               "AC22: no file moves until every file passes its hash check");
        Cancel("hashmove", "g");
        (void)WaitFor([&] { return !fs::exists(staged_update); }, 5);
        Eden::Remote::Stop();
        ClearPlans();
    }

    // AC23: when a source is removed from sources.json its queue items become Failed "source removed".
    {
        const fs::path root = work / "source-removed";
        fs::remove_all(root);
        const Paths paths = MakePaths(root);
        FakeBehavior keep;
        AddGame(keep, "k1", "Keep Game", "fk", "Keep Game.nsp", Pattern(111, 1000));
        SetPlan("keepcat", "", keep);
        FakeBehavior gone;
        AddGame(gone, "g1", "Gone One", "fg1", "Gone One.nsp", Pattern(112, 1000));
        AddGame(gone, "g2", "Gone Two", "fg2", "Gone Two.nsp", Pattern(113, 1000));
        SetPlan("gonecat", "", gone);
        AddCatalog(root / "catalogs", "keepcat", Manifest("keepcat", "Keep Catalog"));
        AddCatalog(root / "catalogs", "gonecat", Manifest("gonecat", "Gone Catalog"));
        WriteSources(paths, ftp_port,
                     "{\"type\":\"catalog:keepcat\",\"name\":\"Keep\"},"
                     "{\"type\":\"catalog:gonecat\",\"name\":\"Gone\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        Expect(wait_online("keep") && wait_online("gone"), "AC23: both sources list their games");
        Eden::Remote::Stop();
        Expect(Enqueue("gone", "g1", false) && Enqueue("gone", "g2", false), "AC23: items of the removed source wait");
        Expect(Pause("gone", "g2"), "AC23: one item is Paused");
        WriteSources(paths, ftp_port, "{\"type\":\"catalog:keepcat\",\"name\":\"Keep\"}");
        Eden::Remote::Start(paths, CopyCover, ListFolder);
        const Download first = Find(Downloads(), "gone", "g1");
        const Download second = Find(Downloads(), "gone", "g2");
        Expect(first.state == State::failed && first.error == "source removed" &&
                   second.state == State::failed && second.error == "source removed",
               "AC23: items of a removed source become Failed with reason source removed");
        Eden::Remote::Stop();
        Cancel("gone", "g1");
        Cancel("gone", "g2");
        (void)WaitFor([] { return Downloads().empty(); }, 5);
        Eden::Remote::Stop();
        ClearPlans();
    }
}

// ---- lua catalog adapter (#163) ----
class CollectReceiver final : public Receiver {
  public:
    bool begin(bool from_start) override {
        ++begin_calls;
        saw_from_start = from_start;
        if (from_start) data.clear();
        return !reject_begin;
    }
    bool take(const void* bytes, std::size_t size) override {
        if (stopped_fn && stopped_fn()) return false;
        if (stop_after != 0) {
            if (data.size() >= stop_after) return false;
            const std::size_t room = stop_after - data.size();
            if (size >= room) {
                data.append(static_cast<const char*>(bytes), room);
                return false;
            }
        }
        data.append(static_cast<const char*>(bytes), size);
        return true;
    }
    bool stopped() override { return stopped_fn ? stopped_fn() : false; }

    std::string data;
    int begin_calls = 0;
    bool saw_from_start = false;
    bool reject_begin = false;
    std::size_t stop_after = 0;
    std::function<bool()> stopped_fn;
};

class DiskReceiver final : public Receiver {
  public:
    explicit DiskReceiver(fs::path path) : path_(std::move(path)) {}
    ~DiskReceiver() override {
        if (file_ != nullptr) std::fclose(file_);
    }
    bool begin(bool from_start) override {
        ++begin_calls;
        saw_from_start = from_start;
        if (file_ != nullptr) std::fclose(file_);
        file_ = std::fopen(path_.string().c_str(), from_start ? "wb" : "ab");
        return file_ != nullptr;
    }
    bool take(const void* bytes, std::size_t size) override {
        return file_ != nullptr && std::fwrite(bytes, 1, size, file_) == size;
    }
    bool stopped() override { return false; }
    void close() {
        if (file_ != nullptr) std::fclose(file_);
        file_ = nullptr;
    }

    int begin_calls = 0;
    bool saw_from_start = false;

  private:
    fs::path path_;
    std::FILE* file_ = nullptr;
};

// A host call that another issue (#168) will add: it sends bytes to the download handle and asks
// the bridge for the call's limits and stop request.
const LuaHostBridge* BridgeOf(lua_State* state) {
    return static_cast<const LuaHostBridge*>(lua_touserdata(state, lua_upvalueindex(1)));
}

int TestHostSend(lua_State* state) {
    const LuaHostBridge* bridge = BridgeOf(state);
    std::size_t size = 0;
    const char* bytes = luaL_checklstring(state, 2, &size);
    std::string error;
    if (!bridge->deliver(bridge->context, 1, false, bytes, size, &error)) {
        lua_pushnil(state);
        lua_pushlstring(state, error.data(), error.size());
        return 2;
    }
    lua_pushboolean(state, 1);
    return 1;
}

int TestHostStall(lua_State* state) {
    const LuaHostBridge* bridge = BridgeOf(state);
    for (int i = 0; i < 10000; ++i) {
        std::string error;
        if (!bridge->tick(bridge->context, &error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    lua_pushboolean(state, 1);
    return 1;
}

void TestHostInstall(lua_State* state, const LuaHostBridge* bridge) {
    lua_newtable(state);
    lua_pushlightuserdata(state, const_cast<LuaHostBridge*>(bridge));
    lua_pushcclosure(state, TestHostSend, 1);
    lua_setfield(state, -2, "send");
    lua_pushlightuserdata(state, const_cast<LuaHostBridge*>(bridge));
    lua_pushcclosure(state, TestHostStall, 1);
    lua_setfield(state, -2, "stall");
    lua_setglobal(state, "testhost");
}

struct LimitsRestore {
    explicit LimitsRestore(LuaCatalogLimits limits) : saved(CurrentLuaCatalogLimits()) { SetLuaCatalogLimits(limits); }
    ~LimitsRestore() { SetLuaCatalogLimits(saved); }
    LuaCatalogLimits saved;
};

struct HostInstallRestore {
    explicit HostInstallRestore(LuaHostInstall install) { SetLuaHostInstall(install); }
    ~HostInstallRestore() { SetLuaHostInstall(nullptr); }
};

const std::string kUrlSetting =
    R"([{"key":"url","label":"URL","type":"url","required":true}])";
const std::string kUrlSecretSetting =
    R"([{"key":"url","label":"URL","type":"url","required":true},
        {"key":"password","label":"Password","type":"secret"}])";

fs::path AddLuaCatalog(const fs::path& catalogs, const std::string& id, const std::string& script,
                       const std::string& settings = kUrlSetting, const std::string& name = "") {
    const fs::path dir = AddCatalog(catalogs, id, Manifest(id, name.empty() ? "Lua " + id : name, settings));
    const std::size_t first = script.find_first_not_of(" \t\r\n");
    const bool returns_table = first != std::string::npos && script.compare(first, 6, "return") == 0;
    std::string entry = script;
    if (!returns_table) entry += "\nreturn { list = list, cover = cover, fetch = fetch }\n";
    Write(dir / "catalog.lua", entry);
    return dir;
}

std::unique_ptr<Source> OpenLua(const fs::path& catalogs, const std::string& id,
                                const nlohmann::json& settings, std::string* error) {
    ReadCatalogs(catalogs.string(), ListFolder);
    return MakeCatalogSource("catalog:" + id, settings, error);
}

const char* kLuaCoverScript = R"lua(
function list(settings)
  local status, body = http.get(settings.url .. "/body")
  if status ~= 200 then return nil, "status " .. tostring(status) end
  local data = json.decode(body)
  if not data then return nil, "bad json" end
  return {
    { id = "g1", name = data.name, title_id = "0100000000010000",
      ids = { igdb = "1234", screenscraper = "5678" }, identified = true, cover = "c-1",
      files = {
        { id = "f1", name = "Game One.nsp", size = data.size, kind = "game",
          hash = { sha256 = data.hash } },
        { id = "f2", name = "Update.nsp", size = 12, kind = "update" },
      } },
    { id = "g2", name = "Minimal Game",
      files = { { id = "f3", name = "Minimal.xci", size = 0, kind = "game" } } },
  }
end
function cover(settings, game)
  local status, body = http.get(settings.url .. "/cover")
  if status ~= 200 then return nil end
  return body
end
function fetch(settings, game, file, offset, out)
  local status, err = http.get(settings.url .. "/file", { offset = offset, to = out })
  if not status then return nil, err end
  if status ~= 200 and status ~= 206 then return nil, "status " .. tostring(status) end
  return true
end
)lua";

const char* kSimpleListTail = R"lua(
function cover() return nil end
function fetch() return true end
)lua";

const char* kFileFetchScript = R"lua(
function list(settings)
  return { { id = "g", name = "Fetch Game",
             files = { { id = "f", name = "Fetch.nsp", size = 7000, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local status, body = http.get(settings.url, { offset = offset, to = out })
  if not status then return nil, body end
  if body ~= nil then return nil, "body is not nil with to" end
  if status ~= 200 and status ~= 206 then return nil, "status " .. tostring(status) end
  return true
end
)lua";

void LuaCatalogChecks(const std::string& server, const fs::path& base, const std::string& ftp_port) {
    RegisterLuaCatalogAdapter();
    const fs::path work = base / "lua-catalog-checks";
    const LuaCatalogLimits defaults = CurrentLuaCatalogLimits();
    Expect(defaults.list == std::chrono::seconds(60) && defaults.cover == std::chrono::seconds(15) &&
               defaults.fetch == std::chrono::seconds(30) && defaults.instructions > 0,
           "lua: the default limits are list 60 s, cover 15 s, fetch 30 s and an instruction limit");

    // AC1 and AC17: list, cover and fetch pass, and optional game and file fields are kept.
    {
        const fs::path root = work / "basic";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "basic", kLuaCoverScript);
        std::string error;
        auto source = OpenLua(catalogs, "basic",
                              {{"type", "catalog:basic"}, {"name", "Lua Basic"}, {"url", server}}, &error);
        Expect(source != nullptr, "AC1: the lua adapter opens a valid script");
        if (source == nullptr) std::fprintf(stderr, "lua basic open error: %s\n", error.c_str());
        if (source != nullptr) {
            std::vector<SourceGame> games;
            std::string list_error;
            const bool listed = source->list(&games, &list_error, [] { return false; });
            Expect(listed && games.size() == 2, "AC1: list returns the script's games");
            if (!listed) std::fprintf(stderr, "lua basic list error: %s\n", list_error.c_str());
            if (listed && games.size() == 2) {
                const SourceGame& game = games[0];
                Expect(game.id == "g1" && game.name == "Test Game" && game.title_id == "0100000000010000" &&
                           game.ids.size() == 2 && game.ids.count("igdb") && game.ids.at("igdb") == "1234" && game.ids.count("screenscraper") && game.ids.at("screenscraper") == "5678" &&
                           game.identified && game.cover == "c-1",
                       "AC17: list keeps title_id, ids, identified and cover");
                Expect(game.files.size() == 2 &&
                           game.files[0].id == "f1" && game.files[0].name == "Game One.nsp" &&
                           game.files[0].size == 7000 && game.files[0].kind == FileKind::game &&
                           game.files[0].hash_algorithm == HashAlgorithm::sha256 &&
                           game.files[0].hash == Sha256Hex(Pattern(3, 7000)),
                       "AC17: list keeps the file hash");
                Expect(game.files.size() == 2 && game.files[1].id == "f2" && game.files[1].kind == FileKind::update &&
                           game.files[1].size == 12 && game.files[1].hash_algorithm == HashAlgorithm::none &&
                           game.files[1].hash.empty(),
                       "AC1: a file without hash and an update kind are kept");
                const SourceGame& minimal = games[1];
                Expect(minimal.id == "g2" && minimal.name == "Minimal Game" && minimal.title_id.empty() &&
                           minimal.ids.empty() && !minimal.identified && minimal.cover.empty() &&
                           minimal.files.size() == 1 && minimal.files[0].name == "Minimal.xci" &&
                           minimal.files[0].size == 0 && minimal.files[0].kind == FileKind::game,
                       "AC1: a game without optional fields uses their defaults");
            }
            std::string picture;
            const bool covered = source->cover(games.empty() ? SourceGame{} : games[0], &picture,
                                               [] { return false; });
            Expect(covered && picture == std::string("\x89PNG\r\n\x1a\ncatalog-test-cover"),
                   "AC1: cover returns the picture bytes");
            CollectReceiver receiver;
            std::string fetch_error;
            const SourceFile file = games.empty() || games[0].files.empty()
                                        ? SourceFile{}
                                        : games[0].files[0];
            const bool fetched = source->fetch(games.empty() ? SourceGame{} : games[0], file, 0, receiver,
                                               &fetch_error);
            Expect(fetched && receiver.data == Pattern(3, 7000) && receiver.begin_calls == 1,
                   "AC1: fetch sends the file bytes to the download handle");
            if (!fetched) std::fprintf(stderr, "lua basic fetch error: %s\n", fetch_error.c_str());
        }
    }

    // AC2: a script that returns no list, cover or fetch function gives an error that names it.
    {
        const fs::path root = work / "missing-functions";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "nolist", R"lua(return { cover = function() return nil end,
                                                    fetch = function() return true end })lua");
        AddLuaCatalog(catalogs, "nocover", R"lua(return { list = function() return {} end,
                                                     fetch = function() return true end })lua");
        AddLuaCatalog(catalogs, "nofetch", R"lua(return { list = function() return {} end,
                                                     cover = function() return nil end })lua");
        const char* ids[] = {"nolist", "nocover", "nofetch"};
        const char* names[] = {"list", "cover", "fetch"};
        for (int i = 0; i < 3; ++i) {
            std::string error;
            auto source = OpenLua(catalogs, ids[i],
                                  {{"type", std::string("catalog:") + ids[i]}, {"name", "Missing"}, {"url", server}},
                                  &error);
            Expect(source == nullptr && error.find(std::string("no ") + names[i] + " function") != std::string::npos,
                   "AC2: a script with no list, cover or fetch function gives a source error naming it");
        }
    }

    // AC3: a syntax error gives a source error with its line number.
    {
        const fs::path root = work / "syntax";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "syntax", "local a = 1\nlocal b = 2\nlocal c = = 3\n");
        std::string error;
        auto source = OpenLua(catalogs, "syntax",
                              {{"type", "catalog:syntax"}, {"name", "Syntax"}, {"url", server}}, &error);
        Expect(source == nullptr && error.find("catalog.lua:3") != std::string::npos,
               "AC3: a script with a syntax error gives a source error with the line number");
        if (source != nullptr || error.find("catalog.lua:3") == std::string::npos)
            std::fprintf(stderr, "lua syntax error text: %s\n", error.c_str());
    }

    // AC4: the sandbox names are nil.
    {
        const fs::path root = work / "nil-globals";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "nilglobals", R"lua(
function list(settings)
  local names = { "io", "os", "package", "debug", "require", "dofile", "loadfile" }
  for _, name in ipairs(names) do
    if _G[name] ~= nil then return nil, name .. " is not nil" end
  end
  return { { id = "ok", name = "Ok", files = { { id = "f", name = "Ok.nsp", size = 1, kind = "game" } } } }
end
function cover() return nil end
function fetch() return true end
)lua");
        std::string error;
        auto source = OpenLua(catalogs, "nilglobals",
                              {{"type", "catalog:nilglobals"}, {"name", "Nil"}, {"url", server}}, &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        Expect(listed && games.size() == 1 && games[0].name == "Ok",
               "AC4: io, os, package, debug, require, dofile and loadfile are nil in a script");
        if (!listed) std::fprintf(stderr, "lua nil-globals error: %s\n", list_error.c_str());
    }

    // AC5: io.open and os.execute fail, and the error shows on the source.
    {
        const fs::path root = work / "host-access";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "iocall", R"lua(
function list(settings)
  local f = io.open("/etc/passwd")
  return {}
end
function cover() return nil end
function fetch() return true end
)lua");
        AddLuaCatalog(catalogs, "oscall", R"lua(
function list(settings)
  os.execute("true")
  return {}
end
function cover() return nil end
function fetch() return true end
)lua");
        for (const auto& [id, word] : std::vector<std::pair<std::string, std::string>>{{"iocall", "io"}, {"oscall", "os"}}) {
            std::string error;
            auto source = OpenLua(catalogs, id, {{"type", "catalog:" + id}, {"name", "Host"}, {"url", server}},
                                  &error);
            std::vector<SourceGame> games;
            std::string list_error;
            const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
            Expect(!listed && list_error.find(word) != std::string::npos,
                   "AC5: a script that calls io.open or os.execute fails, and the error shows on the source");
            if (listed || list_error.find(word) == std::string::npos)
                std::fprintf(stderr, "lua host access error (%s): %s\n", id.c_str(), list_error.c_str());
        }
    }

    // AC6: load refuses a binary chunk, while a text chunk still loads.
    {
        const fs::path root = work / "load-binary";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "loadbinary", R"lua(
function list(settings)
  local binary = string.dump(function() return 1 end)
  local fn, err = load(binary)
  if fn ~= nil then return nil, "binary chunk loaded" end
  local text = load("return 42")
  if type(text) ~= "function" or text() ~= 42 then return nil, "text chunk failed" end
  return {}
end
function cover() return nil end
function fetch() return true end
)lua");
        std::string error;
        auto source = OpenLua(catalogs, "loadbinary",
                              {{"type", "catalog:loadbinary"}, {"name", "Load"}, {"url", server}}, &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        Expect(listed, "AC6: load refuses a binary chunk");
        if (!listed) std::fprintf(stderr, "lua load-binary error: %s\n", list_error.c_str());
    }

    // AC7 to AC13: short limits, so the six checks run together in under 10 s.
    {
        const auto started = std::chrono::steady_clock::now();
        const LimitsRestore short_limits{LuaCatalogLimits{std::chrono::milliseconds(300),
                                                          std::chrono::milliseconds(300),
                                                          std::chrono::milliseconds(800), 1000000000ULL}};
        const fs::path root = work / "limits";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";

        // AC7: an endless loop stops at its operation's time limit; the process keeps running.
        AddLuaCatalog(catalogs, "loop", std::string(R"lua(
function list(settings) while true do end end
)lua") + kSimpleListTail);
        std::string error;
        auto loop_source = OpenLua(catalogs, "loop", {{"type", "catalog:loop"}, {"name", "Loop"}, {"url", server}},
                                   &error);
        {
            std::vector<SourceGame> games;
            std::string list_error;
            const auto limit_start = std::chrono::steady_clock::now();
            const bool listed = loop_source != nullptr &&
                                loop_source->list(&games, &list_error, [] { return false; });
            const auto limit_end = std::chrono::steady_clock::now();
            Expect(!listed && list_error.find("time limit") != std::string::npos &&
                       limit_end - limit_start < std::chrono::seconds(2),
                   "AC7: an endless loop stops at the time limit of its operation, and the process keeps running");
            if (listed || list_error.find("time limit") == std::string::npos)
                std::fprintf(stderr, "lua loop list error: %s\n", list_error.c_str());
        }

        // AC8: a script that catches errors with pcall inside an endless loop also stops.
        AddLuaCatalog(catalogs, "pcallloop", std::string(R"lua(
function list(settings)
  while true do pcall(function() while true do end end) end
end
)lua") + kSimpleListTail);
        auto pcall_source = OpenLua(catalogs, "pcallloop",
                                    {{"type", "catalog:pcallloop"}, {"name", "Pcall"}, {"url", server}}, &error);
        {
            std::vector<SourceGame> games;
            std::string list_error;
            const auto limit_start = std::chrono::steady_clock::now();
            const bool listed = pcall_source != nullptr &&
                                pcall_source->list(&games, &list_error, [] { return false; });
            const auto limit_end = std::chrono::steady_clock::now();
            Expect(!listed && list_error.find("time limit") != std::string::npos &&
                       limit_end - limit_start < std::chrono::seconds(2),
                   "AC8: a script that catches errors with pcall inside an endless loop also stops at the time limit");
            if (listed || list_error.find("time limit") == std::string::npos)
                std::fprintf(stderr, "lua pcall loop error: %s\n", list_error.c_str());
        }

        // AC9: a string larger than 32 MB fails with a memory error; the process keeps running.
        AddLuaCatalog(catalogs, "memory", std::string(R"lua(
function list(settings)
  local big = string.rep("x", 40 * 1024 * 1024)
  return {}
end
)lua") + kSimpleListTail);
        auto memory_source = OpenLua(catalogs, "memory",
                                     {{"type", "catalog:memory"}, {"name", "Memory"}, {"url", server}}, &error);
        {
            std::vector<SourceGame> games;
            std::string list_error;
            const bool listed = memory_source != nullptr &&
                                memory_source->list(&games, &list_error, [] { return false; });
            Expect(!listed && list_error.find("memory") != std::string::npos,
                   "AC9: a string larger than the memory limit fails with a memory error, and the process keeps running");
            if (listed || list_error.find("memory") == std::string::npos)
                std::fprintf(stderr, "lua memory error: %s\n", list_error.c_str());
        }

        // AC10: a list longer than its limit gives the source error "time limit".
        {
            const fs::path list_root = root / "list-limit";
            const fs::path list_catalogs = list_root / "catalogs";
            AddLuaCatalog(list_catalogs, "listlimit",
                          std::string("function list(settings) while true do end end\n") + kSimpleListTail);
            const Paths paths = MakePaths(list_root);
            WriteSources(paths, ftp_port,
                         "{\"type\":\"catalog:listlimit\",\"name\":\"LuaList\",\"url\":\"" + server + "\"}");
            Eden::Remote::Start(paths, CopyCover, ListFolder);
            Expect(WaitFor([] { return SourceOf("lualist").error == "time limit" && !SourceOf("lualist").refreshing; },
                           5),
                   "AC10: a list that runs longer than its limit gives the source error time limit");
            Eden::Remote::Stop();
        }

        // AC11: a cover longer than its limit gives no cover and no crash.
        {
            AddLuaCatalog(catalogs, "covertime", std::string(R"lua(
function list(settings) return {} end
function cover(settings, game) while true do end end
function fetch() return true end
)lua"));
            auto cover_source = OpenLua(catalogs, "covertime",
                                        {{"type", "catalog:covertime"}, {"name", "Cover"}, {"url", server}}, &error);
            std::string picture = "unchanged";
            const auto limit_start = std::chrono::steady_clock::now();
            const bool covered = cover_source != nullptr && cover_source->cover(SourceGame{}, &picture,
                                                                                [] { return false; });
            const auto limit_end = std::chrono::steady_clock::now();
            std::vector<SourceGame> games;
            std::string list_error;
            const bool alive = cover_source != nullptr &&
                               cover_source->list(&games, &list_error, [] { return false; });
            Expect(!covered && limit_end - limit_start < std::chrono::seconds(2) && alive,
                   "AC11: a cover that runs longer than its limit gives no cover and no crash");
        }

        // AC12: a fetch that gets no bytes for its limit gives a Failed item; the partial file stays.
        {
            const fs::path fetch_root = root / "fetch-limit";
            const fs::path fetch_catalogs = fetch_root / "catalogs";
            AddLuaCatalog(fetch_catalogs, "fetchlimit", R"lua(
function list(settings)
  return { { id = "stall", name = "Stall Game",
             files = { { id = "f", name = "Stall.nsp", size = 200000, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local status, err = http.get(settings.url .. "/stall", { offset = offset, to = out })
  if not status then return nil, err end
  if status ~= 200 and status ~= 206 then return nil, "status " .. tostring(status) end
  return true
end
)lua");
            const Paths paths = MakePaths(fetch_root);
            WriteSources(paths, ftp_port,
                         "{\"type\":\"catalog:fetchlimit\",\"name\":\"LuaStall\",\"url\":\"" + server + "\"}");
            Eden::Remote::Start(paths, CopyCover, ListFolder);
            Expect(WaitFor([] { return SourceOf("luastall").online && !SourceOf("luastall").refreshing; }, 5),
                   "AC12: the fetch-limit source lists its game");
            Expect(Enqueue("luastall", "stall", false) &&
                       WaitFor([] { return Find(Downloads(), "luastall", "stall").state == State::failed; }, 6),
                   "AC12: a fetch that gets no bytes for the limit gives a Failed item");
            const Download download = Find(Downloads(), "luastall", "stall");
            const fs::path staged = fs::path(paths.downloads) / "luastall" / "stall" / "Stall.nsp";
            Expect(download.error.find("time limit") != std::string::npos,
                   "AC12: the Failed item carries the time limit error");
            Expect(fs::exists(staged) && fs::file_size(staged) > 0 && fs::file_size(staged) < 200000 &&
                       !fs::exists(fs::path(paths.roms) / "Stall.nsp"),
                   "AC12: the partial file stays after the fetch time limit");
            if (download.error.find("time limit") == std::string::npos)
                std::fprintf(stderr, "lua fetch limit error: %s\n", download.error.c_str());
            Eden::Remote::Stop();
        }

        const auto elapsed = std::chrono::steady_clock::now() - started;
        Expect(elapsed < std::chrono::seconds(10),
               "AC13: criteria 7 to 12 run together in less than 10 s with the short limits");
        if (elapsed >= std::chrono::seconds(10))
            std::fprintf(stderr, "lua criteria 7-12 took %lld ms\n",
                         static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
    }

    // The instruction limit per call ends a script even before its time limit.
    {
        const LimitsRestore instruction_limits{LuaCatalogLimits{std::chrono::seconds(5), std::chrono::seconds(5),
                                                               std::chrono::seconds(5), 100000ULL}};
        const fs::path root = work / "instructions";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "instructions", std::string("function list(settings) while true do end end\n") +
                                                   kSimpleListTail);
        std::string error;
        auto source = OpenLua(catalogs, "instructions",
                              {{"type", "catalog:instructions"}, {"name", "Instructions"}, {"url", server}},
                              &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const auto start = std::chrono::steady_clock::now();
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        const auto elapsed = std::chrono::steady_clock::now() - start;
        Expect(!listed && list_error.find("instruction limit") != std::string::npos &&
                   elapsed < std::chrono::seconds(2),
               "lua sandbox: the instruction limit of a call ends an endless loop");
        if (listed || list_error.find("instruction limit") == std::string::npos)
            std::fprintf(stderr, "lua instruction limit error: %s\n", list_error.c_str());
    }

    // AC14: a stop request ends a running list and a running fetch in less than 2 s.
    {
        const LimitsRestore stop_limits{LuaCatalogLimits{std::chrono::seconds(5), std::chrono::seconds(2),
                                                        std::chrono::seconds(5), 1000000000ULL}};
        const fs::path root = work / "stop";
        fs::remove_all(root);
        {
            const fs::path list_root = root / "list";
            const fs::path catalogs = list_root / "catalogs";
            AddLuaCatalog(catalogs, "stopl", std::string(R"lua(
function list(settings)
  while not stopped() do end
  return {}
end
)lua") + kSimpleListTail);
            const Paths paths = MakePaths(list_root);
            WriteSources(paths, ftp_port,
                         "{\"type\":\"catalog:stopl\",\"name\":\"LuaStopList\",\"url\":\"" + server + "\"}");
            Eden::Remote::Start(paths, CopyCover, ListFolder);
            Expect(WaitFor([] { return SourceOf("luastoplist").refreshing; }, 3),
                   "AC14: the stop-list source starts its list");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            const auto started = std::chrono::steady_clock::now();
            Eden::Remote::Stop();
            const auto elapsed = std::chrono::steady_clock::now() - started;
            Expect(elapsed < std::chrono::seconds(2),
                   "AC14: a stop request ends a running list in less than 2 s");
            if (elapsed >= std::chrono::seconds(2))
                std::fprintf(stderr, "lua list stop took %lld ms\n",
                             static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
        }
        {
            const fs::path fetch_root = root / "fetch";
            const fs::path catalogs = fetch_root / "catalogs";
            AddLuaCatalog(catalogs, "stopf", R"lua(
function list(settings)
  return { { id = "slow", name = "Slow Game",
             files = { { id = "f", name = "Slow.nsp", size = 200000, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local status, err = http.get(settings.url .. "/slow", { offset = offset, to = out })
  if not status then return nil, err end
  if status ~= 200 and status ~= 206 then return nil, "status " .. tostring(status) end
  return true
end
)lua");
            const Paths paths = MakePaths(fetch_root);
            WriteSources(paths, ftp_port,
                         "{\"type\":\"catalog:stopf\",\"name\":\"LuaStopFetch\",\"url\":\"" + server + "\"}");
            Eden::Remote::Start(paths, CopyCover, ListFolder);
            Expect(WaitFor([] { return SourceOf("luastopfetch").online && !SourceOf("luastopfetch").refreshing; }, 5),
                   "AC14: the stop-fetch source lists its game");
            Expect(Enqueue("luastopfetch", "slow", false) &&
                       WaitFor([] {
                           const Download download = Find(Downloads(), "luastopfetch", "slow");
                           return download.state == State::downloading && download.done > 0;
                       }, 5),
                   "AC14: the stopped fetch starts downloading");
            const auto started = std::chrono::steady_clock::now();
            Eden::Remote::Stop();
            const auto elapsed = std::chrono::steady_clock::now() - started;
            Expect(elapsed < std::chrono::seconds(2) &&
                       Find(Downloads(), "luastopfetch", "slow").state == State::queued,
                   "AC14: a stop request ends a running fetch in less than 2 s");
            if (elapsed >= std::chrono::seconds(2))
                std::fprintf(stderr, "lua fetch stop took %lld ms\n",
                             static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
        }
    }

    // AC15: a list and a fetch of one source run at the same time without an error.
    {
        const LimitsRestore concurrent_limits{LuaCatalogLimits{std::chrono::seconds(5), std::chrono::seconds(2),
                                                              std::chrono::seconds(5), 1000000000ULL}};
        const fs::path root = work / "concurrent";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "concurrent", R"lua(
function list(settings)
  local status, body = http.get(settings.url .. "/delay")
  if status ~= 200 then return nil, "status " .. tostring(status) end
  return { { id = "g", name = body,
             files = { { id = "f", name = "Game.nsp", size = 7000, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local status, err = http.get(settings.url .. "/file", { offset = offset, to = out })
  if not status then return nil, err end
  if status ~= 200 and status ~= 206 then return nil, "status " .. tostring(status) end
  return true
end
)lua");
        std::string error;
        auto source = OpenLua(catalogs, "concurrent",
                              {{"type", "catalog:concurrent"}, {"name", "Concurrent"}, {"url", server}}, &error);
        Expect(source != nullptr, "AC15: the concurrent source opens");
        if (source != nullptr) {
            std::vector<SourceGame> games;
            std::string list_error;
            std::string fetch_error;
            CollectReceiver receiver;
            bool listed = false;
            bool fetched = false;
            std::thread list_thread([&] { listed = source->list(&games, &list_error, [] { return false; }); });
            std::thread fetch_thread([&] {
                SourceGame game;
                game.id = "g";
                game.name = "Concurrent";
                const SourceFile file{"f", "Game.nsp", 7000, FileKind::game, HashAlgorithm::none, ""};
                fetched = source->fetch(game, file, 0, receiver, &fetch_error);
            });
            list_thread.join();
            fetch_thread.join();
            Expect(listed && games.size() == 1 && fetched && receiver.data == Pattern(3, 7000),
                   "AC15: a list and a fetch of one source run at the same time without an error");
            if (!listed || !fetched)
                std::fprintf(stderr, "lua concurrent errors: list=%s fetch=%s\n", list_error.c_str(),
                             fetch_error.c_str());
        }
    }

    // AC16: a secret value in a log call or an error text shows as *** in the log and on the source.
    {
        const fs::path root = work / "secret";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "luasecret", R"lua(
function list(settings)
  log("using password " .. settings.password)
  return nil, "rejected password " .. settings.password
end
)lua" + std::string(kSimpleListTail), kUrlSecretSetting);
        std::string error;
        auto source = OpenLua(catalogs, "luasecret",
                              {{"type", "catalog:luasecret"}, {"name", "Lua Secret"}, {"url", server},
                               {"password", "hunter2"}},
                              &error);
        Expect(source != nullptr, "AC16: the secret source opens");
        const fs::path log = root / "stderr.log";
        std::vector<SourceGame> games;
        std::string list_error;
        bool listed = false;
        if (source != nullptr) {
            std::fflush(stderr);
            const int saved = dup(STDERR_FILENO);
            const int fd = open(log.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0666);
            const bool captured = saved >= 0 && fd >= 0;
            if (captured) {
                dup2(fd, STDERR_FILENO);
                close(fd);
            }
            listed = source->list(&games, &list_error, [] { return false; });
            if (captured) {
                std::fflush(stderr);
                dup2(saved, STDERR_FILENO);
                close(saved);
            }
        }
        const std::string logged = Read(log);
        Expect(!listed && list_error.find("***") != std::string::npos &&
                   list_error.find("hunter2") == std::string::npos,
               "AC16: the source error masks a secret value as ***");
        Expect(logged.find("Lua Secret") != std::string::npos &&
                   logged.find("using password ***") != std::string::npos &&
                   logged.find("hunter2") == std::string::npos,
               "AC16: a log line has the source name and masks a secret value as ***");
        if (listed || list_error.find("hunter2") != std::string::npos)
            std::fprintf(stderr, "lua secret error: %s\n", list_error.c_str());
    }

    // AC19: the download handle and the limits work for a test host call that another issue adds.
    {
        const HostInstallRestore install(&TestHostInstall);
        const fs::path root = work / "test-host";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "luahost", R"lua(
function list(settings)
  return { { id = "g", name = "Host Game",
             files = { { id = "f", name = "Host.nsp", size = 16, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  if settings.restart then out:restart() end
  local ok, err = testhost.send(out, "0123456789abcdef")
  if not ok then return nil, err end
  return true
end
)lua", R"([{"key":"restart","label":"Restart","type":"bool"}])");
        std::string error;
        auto source = OpenLua(catalogs, "luahost",
                              {{"type", "catalog:luahost"}, {"name", "Lua Host"}, {"restart", false}}, &error);
        Expect(source != nullptr, "AC19: the test host call source opens");
        if (source != nullptr) {
            SourceGame game;
            game.id = "g";
            game.name = "Host Game";
            const SourceFile file{"f", "Host.nsp", 16, FileKind::game, HashAlgorithm::none, ""};
            CollectReceiver receiver;
            std::string fetch_error;
            const bool fetched = source->fetch(game, file, 0, receiver, &fetch_error);
            Expect(fetched && receiver.data == "0123456789abcdef" && receiver.begin_calls == 1 &&
                       !receiver.saw_from_start,
                   "AC19: a host call sends bytes to the download handle");
            auto restarted = OpenLua(catalogs, "luahost",
                                     {{"type", "catalog:luahost"}, {"name", "Lua Host Restart"}, {"restart", true}},
                                     &error);
            Expect(restarted != nullptr, "AC19: the restarting test host source opens");
            if (restarted != nullptr) {
                CollectReceiver restart_receiver;
                std::string restart_error;
                const bool ok = restarted->fetch(game, file, 500, restart_receiver, &restart_error);
                Expect(ok && restart_receiver.data == "0123456789abcdef" && restart_receiver.begin_calls == 1 &&
                           restart_receiver.saw_from_start,
                       "AC19: out:restart makes the download handle start from byte 0");
                if (!ok) std::fprintf(stderr, "lua restart fetch error: %s\n", restart_error.c_str());
            }
        }
        AddLuaCatalog(catalogs, "luahoststall", R"lua(
function list(settings)
  return { { id = "g", name = "Host Stall",
             files = { { id = "f", name = "HostStall.nsp", size = 16, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local ok, err = testhost.stall(out)
  if not ok then return nil, err end
  return true
end
)lua", "[]");
        auto stall_source = OpenLua(catalogs, "luahoststall",
                                    {{"type", "catalog:luahoststall"}, {"name", "Lua Host Stall"}}, &error);
        SourceGame game;
        game.id = "g";
        game.name = "Host Stall";
        const SourceFile file{"f", "HostStall.nsp", 16, FileKind::game, HashAlgorithm::none, ""};
        {
            const LimitsRestore stall_limits{LuaCatalogLimits{std::chrono::seconds(2), std::chrono::seconds(2),
                                                             std::chrono::milliseconds(300), 1000000000ULL}};
            CollectReceiver receiver;
            std::string fetch_error;
            const auto start = std::chrono::steady_clock::now();
            const bool fetched = stall_source != nullptr && stall_source->fetch(game, file, 0, receiver, &fetch_error);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            Expect(!fetched && fetch_error.find("time limit") != std::string::npos &&
                       elapsed < std::chrono::seconds(2),
                   "AC19: the fetch time limit stops a host call that gets no bytes");
            if (fetched || fetch_error.find("time limit") == std::string::npos)
                std::fprintf(stderr, "lua host stall error: %s\n", fetch_error.c_str());
        }
        {
            const LimitsRestore stop_limits{LuaCatalogLimits{std::chrono::seconds(2), std::chrono::seconds(2),
                                                            std::chrono::seconds(2), 1000000000ULL}};
            CollectReceiver receiver;
            const auto stop_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
            receiver.stopped_fn = [stop_at] { return std::chrono::steady_clock::now() >= stop_at; };
            std::string fetch_error;
            const auto start = std::chrono::steady_clock::now();
            const bool fetched = stall_source != nullptr && stall_source->fetch(game, file, 0, receiver, &fetch_error);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            Expect(!fetched && fetch_error.find("Stopped") != std::string::npos &&
                       elapsed < std::chrono::seconds(2),
                   "AC19: a stop request reaches a host call that asks the bridge");
            if (fetched || fetch_error.find("Stopped") == std::string::npos)
                std::fprintf(stderr, "lua host stop error: %s\n", fetch_error.c_str());
        }
    }

    // AC20: http.get returns the status and the body of a local test server.
    {
        const fs::path root = work / "http-get";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "httpget", std::string(R"lua(
function list(settings)
  local status, body = http.get(settings.url .. "/text")
  return { { id = "g", name = tostring(status) .. ":" .. tostring(body),
             files = { { id = "f", name = "G.nsp", size = 1, kind = "game" } } } }
end
)lua") + kSimpleListTail);
        std::string error;
        auto source = OpenLua(catalogs, "httpget",
                              {{"type", "catalog:httpget"}, {"name", "HTTP"}, {"url", server}}, &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        Expect(listed && games.size() == 1 && games[0].name == "200:hello body",
               "AC20: http.get returns the status and the body of a local test server");
        if (!listed || games.empty() || games[0].name != "200:hello body")
            std::fprintf(stderr, "lua http.get error: %s %s\n", list_error.c_str(),
                         games.empty() ? "" : games[0].name.c_str());
    }

    // AC21: http.get sends each header of the headers option.
    {
        const fs::path root = work / "http-headers";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "httpheaders", std::string(R"lua(
function list(settings)
  local status, body = http.get(settings.url .. "/headers", {
    headers = { ["X-Test"] = "hello", ["X-Second"] = "world", ["Accept"] = "application/x-custom" },
  })
  return { { id = "g", name = tostring(status) .. ":" .. tostring(body),
             files = { { id = "f", name = "G.nsp", size = 1, kind = "game" } } } }
end
)lua") + kSimpleListTail);
        std::string error;
        auto source = OpenLua(catalogs, "httpheaders",
                              {{"type", "catalog:httpheaders"}, {"name", "Headers"}, {"url", server}}, &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        Expect(listed && games.size() == 1 &&
                   games[0].name == "200:accept=application/x-custom;x-test=hello;x-second=world",
               "AC21: http.get sends each header of the headers option");
        if (!listed || games.empty() || games[0].name != "200:accept=application/x-custom;x-test=hello;x-second=world")
            std::fprintf(stderr, "lua headers error: %s %s\n", list_error.c_str(),
                         games.empty() ? "" : games[0].name.c_str());
    }

    // AC22: http.get with an offset and to = out resumes a file; the file on disk equals the server's.
    {
        const fs::path root = work / "http-resume";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "httpresume", kFileFetchScript);
        std::string error;
        auto source = OpenLua(catalogs, "httpresume",
                              {{"type", "catalog:httpresume"}, {"name", "Resume"}, {"url", server + "/file"}},
                              &error);
        const std::string expected = Pattern(3, 7000);
        const fs::path path = root / "resume.nsp";
        Write(path, expected.substr(0, 1000));
        SourceGame game;
        game.id = "g";
        game.name = "Fetch Game";
        const SourceFile file{"f", "Fetch.nsp", 7000, FileKind::game, HashAlgorithm::none, ""};
        DiskReceiver receiver(path);
        std::string fetch_error;
        const bool fetched = source != nullptr && source->fetch(game, file, 1000, receiver, &fetch_error);
        receiver.close();
        Expect(fetched && !receiver.saw_from_start && receiver.begin_calls == 1 &&
                   Read(path) == expected,
               "AC22: http.get with an offset and to = out resumes a file, and the file on disk equals the server's");
        if (!fetched) std::fprintf(stderr, "lua resume error: %s\n", fetch_error.c_str());
    }

    // AC23: a server that ignores the offset restarts the file from byte 0.
    {
        const fs::path root = work / "http-whole";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "httpwhole", kFileFetchScript);
        std::string error;
        auto source = OpenLua(catalogs, "httpwhole",
                              {{"type", "catalog:httpwhole"}, {"name", "Whole"}, {"url", server + "/whole"}},
                              &error);
        const std::string expected = Pattern(4, 7000);
        const fs::path path = root / "whole.nsp";
        Write(path, expected.substr(0, 1000));
        SourceGame game;
        game.id = "g";
        game.name = "Fetch Game";
        const SourceFile file{"f", "Fetch.nsp", 7000, FileKind::game, HashAlgorithm::none, ""};
        DiskReceiver receiver(path);
        std::string fetch_error;
        const bool fetched = source != nullptr && source->fetch(game, file, 1000, receiver, &fetch_error);
        receiver.close();
        Expect(fetched && receiver.saw_from_start && receiver.begin_calls == 1 &&
                   Read(path) == expected,
               "AC23: a server that ignores the offset restarts the file from byte 0 and the file on disk equals the server's");
        if (!fetched) std::fprintf(stderr, "lua whole error: %s\n", fetch_error.c_str());
    }

    // AC24: http.head returns the status and the length.
    {
        const fs::path root = work / "http-head";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "httphead", std::string(R"lua(
function list(settings)
  local status, length = http.head(settings.url .. "/head")
  return { { id = "g", name = tostring(status) .. ":" .. tostring(length),
             files = { { id = "f", name = "G.nsp", size = 1, kind = "game" } } } }
end
)lua") + kSimpleListTail);
        std::string error;
        auto source = OpenLua(catalogs, "httphead",
                              {{"type", "catalog:httphead"}, {"name", "Head"}, {"url", server}}, &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        Expect(listed && games.size() == 1 && games[0].name == "200:12345",
               "AC24: http.head returns the status and the length");
        if (!listed || games.empty() || games[0].name != "200:12345")
            std::fprintf(stderr, "lua head error: %s %s\n", list_error.c_str(),
                         games.empty() ? "" : games[0].name.c_str());
    }

    // AC25: http.get without to fails with an error when the body is larger than the memory limit.
    {
        const fs::path root = work / "http-big";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "httpbig", std::string(R"lua(
function list(settings)
  local status, body = http.get(settings.url .. "/big")
  if not status then return nil, body end
  return {}
end
)lua") + kSimpleListTail);
        std::string error;
        auto source = OpenLua(catalogs, "httpbig",
                              {{"type", "catalog:httpbig"}, {"name", "Big"}, {"url", server}}, &error);
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = source != nullptr && source->list(&games, &list_error, [] { return false; });
        Expect(!listed && list_error.find("memory") != std::string::npos,
               "AC25: http.get without to fails with an error when the body is larger than the memory limit");
        if (listed || list_error.find("memory") == std::string::npos)
            std::fprintf(stderr, "lua big error: %s\n", list_error.c_str());
    }
}

} // namespace

const std::string kFtpSettings =
    R"([{"key":"url","label":"URL","type":"url","required":true},
        {"key":"password","label":"Password","type":"secret"}])";

const char* kFtpListScript = R"lua(
function list(settings)
  local entries, err = ftp.list(settings.url .. "/games", { user = "reader", password = settings.password })
  if not entries then return nil, err end
  local games = {}
  for _, entry in ipairs(entries) do
    local name = entry.dir and (entry.name .. "/") or entry.name
    games[#games + 1] = { id = entry.name, name = name,
      files = { { id = entry.name, name = entry.name, size = entry.size, kind = "game" } } }
  end
  return games
end
function cover() return nil end
function fetch() return true end
)lua";

const char* kFtpWrongLoginScript = R"lua(
function list(settings)
  local entries, err = ftp.list(settings.url .. "/games", { user = "reader", password = "wrong-pass" })
  if not entries then return nil, err end
  return {}
end
function cover() return nil end
function fetch() return true end
)lua";

const char* kFtpReadScript = R"lua(
function list() return {} end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local to = out
  if file.id == "body" then to = nil end
  local result, err = ftp.read(settings.url .. "/" .. file.name,
    { user = "reader", password = settings.password, offset = offset, to = to })
  if not result then return nil, err end
  return true
end
)lua";

nlohmann::json FtpSettings(const std::string& id, const std::string& ftp_url, const std::string& password) {
    return {{"type", "catalog:" + id}, {"name", id}, {"url", ftp_url}, {"password", password}};
}

const char* kFtpHalfStallScript = R"lua(
function list(settings)
  return { { id = "stall-game", name = "Stall Game",
    files = { { id = "half", name = "Half Stall.nsp", size = 200000, kind = "game" } } } }
end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local result, err = ftp.read(settings.url .. "/halfstall.bin",
    { user = "reader", password = settings.password, offset = offset, to = out })
  if not result then return nil, err end
  return true
end
)lua";

// AC1, AC2, AC5, AC6, AC7 and AC8 of #168 for the FTP read calls, against the FTP source mock server.
void FtpSourceChecks(const std::string& ftp_url, const std::string& ftp_port, const fs::path& base) {
    RegisterLuaCatalogAdapter();
    const fs::path work = base / "ftp-source-checks";
    fs::remove_all(work);
    const fs::path catalogs = work / "catalogs";
    AddLuaCatalog(catalogs, "ftp-list", kFtpListScript, kFtpSettings);
    AddLuaCatalog(catalogs, "ftp-wrong", kFtpWrongLoginScript, kFtpSettings);
    AddLuaCatalog(catalogs, "ftp-read", kFtpReadScript, kFtpSettings);
    std::string error;

    auto listing = OpenLua(catalogs, "ftp-list", FtpSettings("ftp-list", ftp_url, "reader-pass"), &error);
    Expect(listing != nullptr, "AC1: the ftp list script opens");
    if (listing != nullptr) {
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = listing->list(&games, &list_error, [] { return false; });
        Expect(listed && games.size() == 3, "AC1: ftp.list returns the three entries of the folder");
        if (!listed) std::fprintf(stderr, "ftp list error: %s\n", list_error.c_str());
        if (listed && games.size() == 3) {
            Expect(games[0].name == "Alpha Game.nsp" && games[0].files[0].size == 7000,
                   "AC1: ftp.list keeps the name and size of a file");
            Expect(games[1].name == "Beta.xci" && games[1].files[0].size == 300,
                   "AC1: ftp.list keeps the name and size of a second file");
            Expect(games[2].name == "Saves/" && games[2].files[0].size == 0, "AC1: ftp.list marks a folder");
        }
    }

    auto wrong = OpenLua(catalogs, "ftp-wrong", FtpSettings("ftp-wrong", ftp_url, "reader-pass"), &error);
    Expect(wrong != nullptr, "AC6: the ftp wrong login script opens");
    if (wrong != nullptr) {
        std::vector<SourceGame> games;
        std::string wrong_error;
        const bool listed = wrong->list(&games, &wrong_error, [] { return false; });
        Expect(!listed && wrong_error.find("login") != std::string::npos,
               "AC6: a wrong password gives an error text on the source");
        Expect(wrong_error.find("wrong-pass") == std::string::npos,
               "AC6: the error text does not show the password");
    }

    auto read = OpenLua(catalogs, "ftp-read", FtpSettings("ftp-read", ftp_url, "reader-pass"), &error);
    Expect(read != nullptr, "AC2: the ftp read script opens");
    if (read != nullptr) {
        SourceFile alpha;
        alpha.id = "alpha";
        alpha.name = "games/Alpha Game.nsp";
        alpha.size = 7000;
        CollectReceiver whole;
        std::string whole_error;
        const bool read_whole = read->fetch(SourceGame{}, alpha, 0, whole, &whole_error);
        Expect(read_whole && whole.data == Pattern(5, 7000), "AC2: ftp.read from byte 0 sends the server's file");
        if (!read_whole) std::fprintf(stderr, "ftp read error: %s\n", whole_error.c_str());
        CollectReceiver resumed;
        std::string resume_error;
        const bool read_resumed = read->fetch(SourceGame{}, alpha, 3000, resumed, &resume_error);
        Expect(read_resumed && resumed.data == Pattern(5, 7000).substr(3000) && resumed.begin_calls == 1 &&
                   !resumed.saw_from_start,
               "AC2: ftp.read with an offset sends the bytes from the offset on");

        SourceFile big;
        big.id = "body";
        big.name = "big.bin";
        big.size = 33 * 1024 * 1024;
        CollectReceiver body;
        std::string body_error;
        const bool read_body = read->fetch(SourceGame{}, big, 0, body, &body_error);
        Expect(!read_body && body_error.find("memory limit") != std::string::npos,
               "AC5: ftp.read without to fails when the file is larger than the memory limit");

        LuaCatalogLimits short_fetch = CurrentLuaCatalogLimits();
        short_fetch.fetch = std::chrono::milliseconds(1000);
        {
            LimitsRestore limits(short_fetch);
            SourceFile stall;
            stall.id = "stall";
            stall.name = "stall.bin";
            stall.size = 200000;
            CollectReceiver stalled;
            std::string stall_error;
            const bool stalled_ok = read->fetch(SourceGame{}, stall, 0, stalled, &stall_error);
            Expect(!stalled_ok && stalled.data.empty() && !stall_error.empty(),
                   "AC7: no bytes for the fetch limit fail the fetch");
        }

        CollectReceiver stopping;
        const auto started = std::chrono::steady_clock::now();
        stopping.stopped_fn = [started] {
            return std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(500);
        };
        SourceFile stop_file;
        stop_file.id = "stall";
        stop_file.name = "stall.bin";
        stop_file.size = 200000;
        std::string stop_error;
        const bool stopped_ok = read->fetch(SourceGame{}, stop_file, 0, stopping, &stop_error);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        Expect(!stopped_ok && elapsed < std::chrono::seconds(2),
               "AC8: a stop request ends a running ftp.read in less than 2 s");
    }

    // AC7: a server that stops sending for the fetch limit gives a Failed item, and the partial
    // file stays in .remote-downloads/.
    {
        const fs::path root = work / "half-stall";
        fs::remove_all(root);
        const fs::path catalogs = root / "catalogs";
        AddLuaCatalog(catalogs, "ftp-stall", kFtpHalfStallScript, kFtpSettings);
        const Paths paths = MakePaths(root);
        nlohmann::json source = FtpSettings("ftp-stall", ftp_url, "reader-pass");
        source["name"] = "Stall";
        WriteSources(paths, ftp_port, source.dump());
        LuaCatalogLimits short_fetch = CurrentLuaCatalogLimits();
        short_fetch.fetch = std::chrono::milliseconds(1000);
        {
            LimitsRestore limits(short_fetch);
            Eden::Remote::Start(paths, CopyCover, ListFolder);
            const bool stall_online = WaitFor([] { return SourceOf("stall").online && !SourceOf("stall").refreshing; }, 5);
            Expect(stall_online, "AC7: the half-stall source lists its game");
            Expect(Enqueue("stall", "stall-game", false) &&
                       WaitFor([] { return Find(Downloads(), "stall", "stall-game").state == State::failed; }, 10),
                   "AC7: a server that sends no bytes for the fetch limit gives a Failed item");
            const Download download = Find(Downloads(), "stall", "stall-game");
            Expect(download.state == State::failed && download.error.find("time limit") != std::string::npos,
                   "AC7: the Failed item has the fetch limit as its error text");
            const fs::path staged = fs::path(paths.downloads) / "stall" / "stall-game" / "Half Stall.nsp";
            const bool partial =
                WaitFor([&] { return fs::exists(staged) && fs::file_size(staged) == 4096; }, 3);
            Expect(partial && Read(staged) == Pattern(9, 200000).substr(0, 4096),
                   "AC7: the partial file stays in .remote-downloads with the bytes received");
            Expect(!fs::exists(fs::path(paths.roms) / "Half Stall.nsp"),
                   "AC7: nothing of the failed file is moved to roms/");
            Cancel("stall", "stall-game");
            (void)WaitFor([&] { return !fs::exists(staged); }, 3);
            Eden::Remote::Stop();
        }
    }
}

const char* kSmbOfferScript = R"lua(
function list()
  return { { id = "offer", name = type(smb.list) .. "/" .. type(smb.read),
    files = { { id = "offer", name = "offer.nsp", size = 0, kind = "game" } } } }
end
function cover() return nil end
function fetch() return true end
)lua";

const char* kSmbListScript = R"lua(
function list(settings)
  local entries, err = smb.list(settings.url, { user = "reader", password = settings.password })
  if not entries then return nil, err end
  local games = {}
  for _, entry in ipairs(entries) do
    local name = entry.dir and (entry.name .. "/") or entry.name
    games[#games + 1] = { id = entry.name, name = name,
      files = { { id = entry.name, name = entry.name, size = entry.size, kind = "game" } } }
  end
  return games
end
function cover() return nil end
function fetch() return true end
)lua";

const char* kSmbWrongLoginScript = R"lua(
function list(settings)
  local entries, err = smb.list(settings.url, { user = "reader", password = "wrong-pass" })
  if not entries then return nil, err end
  return {}
end
function cover() return nil end
function fetch() return true end
)lua";

const char* kSmbReadScript = R"lua(
function list() return {} end
function cover() return nil end
function fetch(settings, game, file, offset, out)
  local to = out
  if file.id == "body" then to = nil end
  local result, err = smb.read(settings.url .. "/" .. file.name,
    { user = "reader", password = settings.password, offset = offset, to = to })
  if not result then return nil, err end
  return true
end
)lua";

const SourceGame* SmbFindGame(const std::vector<SourceGame>& games, const std::string& name) {
    for (const SourceGame& game : games) {
        if (game.name == name) return &game;
    }
    return nullptr;
}

// AC3, AC4, AC5, AC6 and AC8 of #168 for the SMB read calls, against the Samba share at smb_url. Without a
// share (smb_url empty or "-") only the offer of the calls is checked.
void SmbSourceChecks(const std::string& smb_url, const fs::path& base) {
    RegisterLuaCatalogAdapter();
    const fs::path work = base / "smb-source-checks";
    fs::remove_all(work);
    const fs::path catalogs = work / "catalogs";
    AddLuaCatalog(catalogs, "smb-offer", kSmbOfferScript, kFtpSettings);
    std::string error;
    auto offer =
        OpenLua(catalogs, "smb-offer", FtpSettings("smb-offer", "smb://127.0.0.1/games", "reader-pass"), &error);
    if (offer == nullptr) std::fprintf(stderr, "smb offer open error: %s\n", error.c_str());
    Expect(offer != nullptr, "AC3: the smb offer script opens");
    if (offer != nullptr) {
        std::vector<SourceGame> games;
        std::string offer_error;
        const bool listed = offer->list(&games, &offer_error, [] { return false; });
        if (!listed) std::fprintf(stderr, "smb offer error: %s\n", offer_error.c_str());
        Expect(listed && games.size() == 1 && games[0].name == "function/function",
               "AC3: smb.list and smb.read are offered behind EDEN_CATALOG_SMB_READ");
    }
    if (smb_url.empty() || smb_url == "-") return;

    AddLuaCatalog(catalogs, "smb-list", kSmbListScript, kFtpSettings);
    AddLuaCatalog(catalogs, "smb-wrong", kSmbWrongLoginScript, kFtpSettings);
    AddLuaCatalog(catalogs, "smb-read", kSmbReadScript, kFtpSettings);

    auto listing = OpenLua(catalogs, "smb-list", FtpSettings("smb-list", smb_url, "reader-pass"), &error);
    Expect(listing != nullptr, "AC3: the smb list script opens");
    if (listing != nullptr) {
        std::vector<SourceGame> games;
        std::string list_error;
        const bool listed = listing->list(&games, &list_error, [] { return false; });
        if (!listed) std::fprintf(stderr, "smb list error: %s\n", list_error.c_str());
        Expect(listed && games.size() == 4, "AC3: smb.list returns the four entries of the share");
        const SourceGame* alpha = SmbFindGame(games, "Alpha Game.nsp");
        Expect(alpha != nullptr && alpha->files[0].size == 7000, "AC3: smb.list keeps the name and size of a file");
        const SourceGame* saves = SmbFindGame(games, "Saves/");
        Expect(saves != nullptr && saves->files[0].size == 0, "AC3: smb.list marks a folder");
    }

    auto wrong = OpenLua(catalogs, "smb-wrong", FtpSettings("smb-wrong", smb_url, "reader-pass"), &error);
    Expect(wrong != nullptr, "AC6: the smb wrong login script opens");
    if (wrong != nullptr) {
        std::vector<SourceGame> games;
        std::string wrong_error;
        const bool listed = wrong->list(&games, &wrong_error, [] { return false; });
        Expect(!listed && !wrong_error.empty(), "AC6: a wrong SMB password gives an error text on the source");
        Expect(wrong_error.find("wrong-pass") == std::string::npos,
               "AC6: the SMB error text does not show the password");
    }

    auto read = OpenLua(catalogs, "smb-read", FtpSettings("smb-read", smb_url, "reader-pass"), &error);
    Expect(read != nullptr, "AC4: the smb read script opens");
    if (read != nullptr) {
        SourceFile alpha;
        alpha.id = "alpha";
        alpha.name = "Alpha Game.nsp";
        alpha.size = 7000;
        CollectReceiver whole;
        std::string whole_error;
        const bool read_whole = read->fetch(SourceGame{}, alpha, 0, whole, &whole_error);
        Expect(read_whole && whole.data == Pattern(5, 7000), "AC4: smb.read from byte 0 sends the share's file");
        if (!read_whole) std::fprintf(stderr, "smb read error: %s\n", whole_error.c_str());
        CollectReceiver resumed;
        std::string resume_error;
        const bool read_resumed = read->fetch(SourceGame{}, alpha, 3000, resumed, &resume_error);
        Expect(read_resumed && resumed.data == Pattern(5, 7000).substr(3000) && resumed.begin_calls == 1 &&
                   !resumed.saw_from_start,
               "AC4: smb.read with an offset sends the bytes from the offset on");

        SourceFile big;
        big.id = "body";
        big.name = "big.bin";
        big.size = 33 * 1024 * 1024;
        CollectReceiver body;
        std::string body_error;
        const bool read_body = read->fetch(SourceGame{}, big, 0, body, &body_error);
        Expect(!read_body && body_error.find("memory limit") != std::string::npos,
               "AC5: smb.read without to fails when the file is larger than the memory limit");

        SourceFile stream;
        stream.id = "stream";
        stream.name = "big.bin";
        stream.size = big.size;
        CollectReceiver stopping;
        stopping.stopped_fn = [&stopping] { return !stopping.data.empty(); };
        const auto started = std::chrono::steady_clock::now();
        std::string stop_error;
        const bool stopped_ok = read->fetch(SourceGame{}, stream, 0, stopping, &stop_error);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        Expect(!stopped_ok && elapsed < std::chrono::seconds(2) && stopping.data.size() < big.size,
               "AC8: a stop request ends a running smb.read in less than 2 s");
    }
}

// The example HTTP directory catalog (#165) against a temporary folder served as a directory
// listing with Range support. The catalog is copied from tools/catalog-examples/http-directory, so
// the host check uses the same files a player uploads to the console.
void ExampleCatalogCheck(const fs::path& example, const std::string& url, const fs::path& directory,
                         const fs::path& base, const std::string& ftp_port) {
    RegisterLuaCatalogAdapter();
    const fs::path work = base / "example-catalog-check";
    fs::remove_all(work);
    const fs::path catalogs = work / "catalogs";
    fs::create_directories(catalogs);
    std::error_code copy_error;
    fs::copy(example, catalogs / "http-directory", fs::copy_options::recursive, copy_error);
    Expect(!copy_error, "#165: the example catalog folder copies to the test catalogs folder");
    if (copy_error) std::fprintf(stderr, "example catalog copy error: %s\n", copy_error.message().c_str());

    std::string error;
    auto source = OpenLua(catalogs, "http-directory",
                          {{"type", "catalog:http-directory"}, {"name", "HTTP Directory"}, {"url", url}}, &error);
    if (source == nullptr) std::fprintf(stderr, "example catalog open error: %s\n", error.c_str());
    Expect(source != nullptr, "#165: the example lua catalog opens through the registry and adapter");
    if (source == nullptr) return;

    std::vector<SourceGame> games;
    std::string list_error;
    const bool listed = source->list(&games, &list_error, [] { return false; });
    if (!listed) std::fprintf(stderr, "example catalog list error: %s\n", list_error.c_str());
    Expect(listed && games.size() == 1, "#165: the example catalog lists the folder's one game");
    if (!listed || games.size() != 1) return;

    const std::string game_name = "Example Game [0100000000010000][v0].nsp";
    const std::string update_name = "Example Game [0100000000010800][v65536].nsp";
    const SourceGame& game = games[0];
    const SourceFile* game_file = nullptr;
    const SourceFile* update_file = nullptr;
    for (const SourceFile& file : game.files) {
        if (file.name == game_name && file.kind == FileKind::game) game_file = &file;
        if (file.name == update_name && file.kind == FileKind::update) update_file = &file;
    }
    Expect(game.id == "0100000000010000" && game.name == "Example Game" &&
               game.title_id == "0100000000010000" && !game.identified && game.ids.empty() &&
               game.cover.empty(),
           "#165: the example catalog uses the file's name and title ID and sets no cover or identified field");
    const std::size_t game_size = 10u * 1024u * 1024u;
    Expect(game.files.size() == 2 && game_file != nullptr && game_file->size == game_size &&
               game_file->hash_algorithm == HashAlgorithm::none && game_file->hash.empty() &&
               update_file != nullptr && update_file->size == 4567 &&
               update_file->hash_algorithm == HashAlgorithm::none && update_file->hash.empty(),
           "#165: the example catalog lists the game and its update with HEAD sizes and no hashes or DLC");
    if (game_file == nullptr || update_file == nullptr || game.files.size() != 2) return;

    std::string picture;
    const bool covered = source->cover(game, &picture, [] { return false; });
    Expect(!covered, "#165: the example catalog has no covers");

    const std::string expected = Read(directory / game_name);
    Expect(!expected.empty(), "#165: the served folder holds the game file's bytes");
    if (expected.empty()) return;

    const fs::path downloads = work / "downloads";
    fs::create_directories(downloads);
    const fs::path full_path = downloads / "full.nsp";
    DiskReceiver full_receiver(full_path);
    std::string fetch_error;
    const bool fetched = source->fetch(game, *game_file, 0, full_receiver, &fetch_error);
    full_receiver.close();
    if (!fetched) std::fprintf(stderr, "example catalog fetch error: %s\n", fetch_error.c_str());
    Expect(fetched && !full_receiver.saw_from_start && full_receiver.begin_calls == 1 &&
               Read(full_path) == expected,
           "#165 AC10: the example catalog's full download equals the file in the folder");

    const std::size_t cutoff = expected.size() / 2;
    CollectReceiver stop_receiver;
    stop_receiver.stop_after = cutoff;
    std::string stop_error;
    const bool stopped = source->fetch(game, *game_file, 0, stop_receiver, &stop_error);
    Expect(!stopped && stop_receiver.data.size() == cutoff &&
               stop_receiver.data == expected.substr(0, cutoff),
           "#165 AC10: the example catalog download stops in the middle");

    const fs::path resume_path = downloads / "resume.nsp";
    Write(resume_path, stop_receiver.data);
    DiskReceiver resume_receiver(resume_path);
    std::string resume_error;
    const bool resumed = source->fetch(game, *game_file, cutoff, resume_receiver, &resume_error);
    resume_receiver.close();
    if (!resumed) std::fprintf(stderr, "example catalog resume error: %s\n", resume_error.c_str());
    Expect(resumed && !resume_receiver.saw_from_start && resume_receiver.begin_calls == 1 &&
               Read(resume_path) == expected,
           "#165 AC10: resuming from an offset gives a file on disk equal to the file in the folder");

    // Seam 1: the download sources facade queues the example catalog's game, stops it in the
    // middle, resumes it, and writes the whole file to the game files folder.
    const Paths paths = MakePaths(work);
    WriteSources(paths, ftp_port, nlohmann::json{{"type", "catalog:http-directory"}, {"name", "HTTP"}, {"url", url}}.dump());
    Eden::Remote::Start(paths, CopyCover, ListFolder);
    const bool online = WaitFor([] { return SourceOf("http").online && !SourceOf("http").refreshing; }, 5);
    Expect(online, "#165: the remote facade lists the example catalog's games");
    if (online) {
        Game remote_game;
        Expect(Find("http", game.id, &remote_game) && remote_game.name == "Example Game" &&
                   remote_game.file == game_name,
               "#165: the remote facade has the example catalog's game");
        Expect(Enqueue("http", game.id, false), "#165: the example catalog's game is queued");
        const std::uint64_t stop_at = 6u * 1024u * 1024u;
        Expect(WaitFor([&] {
                   const Download download = Find(Downloads(), "http", game.id);
                   return download.state == State::downloading && download.done >= stop_at;
               }, 10),
               "#165: the example catalog's download starts");
        Expect(Pause("http", game.id) &&
                   WaitFor([&] { return Find(Downloads(), "http", game.id).state == State::paused; }, 10),
               "#165 AC10: the example catalog's download stops in the middle");
        Expect(Resume("http", game.id) && WaitFor([&] { return !Queued("http", game.id); }, 20),
               "#165 AC10: the example catalog's download resumes and finishes");
        Expect(Read(fs::path(paths.roms) / game_name) == expected,
               "#165 AC10: the resumed file on disk equals the file in the folder");
    }
    Eden::Remote::Stop();
}

// The http catalog adapter (#162) against tools/catalog-http-test-server.py.
fs::path AddHttpCatalog(const fs::path& catalogs, const std::string& id, const std::string& entry,
                        const std::string& settings = "[]") {
    return AddCatalog(catalogs, id, Manifest(id, "HTTP " + id, settings, entry, "http"), false);
}

std::unique_ptr<Source> OpenHttp(const fs::path& catalogs, const std::string& id, const nlohmann::json& settings,
                                 std::string* error) {
    ReadCatalogs(catalogs.string(), ListFolder);
    return MakeCatalogSource("catalog:" + id, settings, error);
}

void HttpCatalogChecks(const std::string& base, const fs::path& work) {
    RegisterHttpCatalogAdapter();
    const fs::path catalogs = work / "http-catalogs";
    const std::string password = "s3cret-pw";
    const Stopped never = [] { return false; };
    AddHttpCatalog(catalogs, "ok", base + "/ok");
    AddHttpCatalog(catalogs, "whole", base + "/whole");
    AddHttpCatalog(catalogs, "slow", base + "/slow");
    AddHttpCatalog(catalogs, "stall", base + "/stall");
    AddHttpCatalog(catalogs, "auth", base + "/auth",
                   R"([{"key":"user","label":"User","type":"text"},{"key":"password","label":"Password","type":"secret"}])");
    AddHttpCatalog(catalogs, "bad-entry", "catalog.lua");

    std::string error;
    auto ok = OpenHttp(catalogs, "ok", nlohmann::json::object(), &error);
    Expect(ok != nullptr, "AC1: the http catalog opens");
    std::vector<SourceGame> games;
    Expect(ok && ok->list(&games, &error, never) && games.size() == 1 && games[0].id == "g1" &&
               games[0].name == "HTTP Game" && games[0].files.size() == 1 && games[0].files[0].id == "f1" &&
               games[0].files[0].size == 7000 && games[0].files[0].hash_algorithm == HashAlgorithm::sha256 &&
               games[0].files[0].hash.size() == 64,
           "AC1: list returns the game with its file and sha256 hash");

    SourceGame game;
    game.id = "g1";
    SourceFile file;
    file.id = "f1";
    file.size = 7000;

    std::string picture;
    Expect(ok && ok->cover(game, &picture, never) && picture == std::string("\x89PNG\r\n\x1a\ncatalog-test-cover", 26),
           "AC1: cover returns the picture bytes");

    CollectReceiver resumed;
    Expect(ok && ok->fetch(game, file, 3000, resumed, &error) && !resumed.saw_from_start && resumed.begin_calls == 1 &&
               resumed.data == Pattern(3, 7000).substr(3000),
           "AC1, AC2: fetch from an offset sends a range request and resumes the file");

    auto whole = OpenHttp(catalogs, "whole", nlohmann::json::object(), &error);
    CollectReceiver restarted;
    Expect(whole && whole->fetch(game, file, 3000, restarted, &error) && restarted.saw_from_start &&
               restarted.begin_calls == 1 && restarted.data == Pattern(3, 7000),
           "AC3: a whole-file answer to a range request restarts the file from byte 0");

    LuaCatalogLimits fast;
    fast.list = std::chrono::milliseconds(500);
    fast.fetch = std::chrono::milliseconds(500);
    {
        LimitsRestore limits(fast);
        auto slow = OpenHttp(catalogs, "slow", nlohmann::json::object(), &error);
        std::vector<SourceGame> none;
        std::string slow_error;
        Expect(slow && !slow->list(&none, &slow_error, never) && slow_error == "time limit",
               "AC4: a list past its time limit fails with time limit");

        auto stalled = OpenHttp(catalogs, "stall", nlohmann::json::object(), &error);
        CollectReceiver waiting;
        std::string stall_error;
        Expect(stalled && !stalled->fetch(game, file, 0, waiting, &stall_error) && stall_error == "time limit",
               "AC4: a fetch without bytes past its time limit fails with time limit");
    }

    const nlohmann::json login = {{"user", "dev"}, {"password", password}};
    auto auth = OpenHttp(catalogs, "auth", login, &error);
    std::vector<SourceGame> refused;
    std::string auth_error;
    Expect(auth && !auth->list(&refused, &auth_error, never) &&
               auth_error == "the service answered status 401: rejected password ***",
           "AC5: the password setting is sent as basic auth and masked in the error text");

    ReadCatalogs(catalogs.string(), ListFolder);
    bool entry_refused = false;
    for (const RefusedCatalog& item : RefusedCatalogs())
        if (item.id == "bad-entry" && item.reason == "entry is not a URL") entry_refused = true;
    Expect(entry_refused, "http: an entry that is not a URL is refused with entry is not a URL");
}

int main(int argc, char** argv) {
    Identity();
    RommBackend();
    StreamChecks();
    RegisterCatalogAdapter("lua", &Fake());
    if (argc >= 3) SaveArchives(fs::path(argv[2]) / "archives");
    if (argc >= 3) CatalogRegistry(fs::path(argv[2]));
    if (argc >= 3) CatalogRestart(fs::path(argv[2]) / "catalog-restart");
    if (argc >= 3) CatalogSourceChecks(argc >= 4 ? argv[1] : "", fs::path(argv[2]), argc >= 4 ? argv[3] : "2121");
    if (argc >= 4) CatalogDownloadChecks(fs::path(argv[2]), argv[3]);
    if (argc >= 4) HashChecks(fs::path(argv[2]), argv[3]);
    if (argc >= 4) HashResumeCheck(fs::path(argv[2]), argv[3]);
    if (argc >= 4) QueueChecks(fs::path(argv[2]), argv[3]);
    if (argc >= 5) LuaCatalogChecks(argv[4], fs::path(argv[2]), argv[3]);
    if (argc >= 6) FtpSourceChecks(argv[5], argv[3], fs::path(argv[2]));
    if (argc >= 6) SmbSourceChecks(argc >= 7 ? argv[6] : "", fs::path(argv[2]));
    if (argc >= 10)
        ExampleCatalogCheck(fs::path(argv[7]), argv[8], fs::path(argv[9]), fs::path(argv[2]), argv[3]);
    if (argc >= 11) HttpCatalogChecks(argv[10], fs::path(argv[2]));
    if (argc >= 4) MockSpecials(argv[1], argv[2], argv[3]);
    if (failures == 0) std::printf("remote check: PASS\n");
    return failures == 0 ? 0 : 1;
}
