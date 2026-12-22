// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the game-to-tile resolver and the protection policy (visibility_plan.h, spec #195,
// issue #207). No console is needed: every case runs on the fixtures here.
#include "visibility_plan.h"
#include "visibility_matrix.h"
#include "visibility_scan.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Eden::VisibilityPlan;
namespace VM = Eden::VisibilityMatrix;
namespace VS = Eden::VisibilityScan;

namespace {

int failures = 0;

void Expect(bool condition, const char* label) {
    std::printf("%s %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++failures;
}

const GameRow* FindGame(const Mapping& mapping, std::string_view game_key) {
    for (const GameRow& row : mapping.games)
        if (row.game_key == game_key) return &row;
    return nullptr;
}

const TileRow* FindTile(const Mapping& mapping, std::string_view title_id) {
    for (const TileRow& row : mapping.tiles)
        if (row.title_id == title_id) return &row;
    return nullptr;
}

const PlanRow* FindRow(const UserPlan& plan, std::string_view title_id) {
    for (const PlanRow& row : plan.rows)
        if (row.title_id == title_id) return &row;
    return nullptr;
}

const UserPlan* FindUser(const std::vector<UserPlan>& plans, std::string_view user_id) {
    for (const UserPlan& plan : plans)
        if (plan.user_id == user_id) return &plan;
    return nullptr;
}

bool HasHidden(const UserPlan& plan) {
    for (const PlanRow& row : plan.rows)
        if (row.action == Action::hidden) return true;
    return false;
}

const std::vector<StorageRoot> kRoots = {
    {"usb-games", "/mnt/usb0/eden/roms"},
    {"game-files", "/data/eglantineps5/roms"},
};

TileRecord Tile(std::string title, std::string rom, std::string system = "switch",
                std::string target = "PPSA98515") {
    return TileRecord{std::move(title), std::move(target), std::move(rom), std::move(system)};
}

CatalogGame Game(std::string key, std::string rom, std::string system = "switch") {
    return CatalogGame{std::move(key), std::move(system), std::move(rom)};
}

void CheckRomIdentity() {
    Expect(RomIdentity("/mnt/usb0/eden/roms/Zelda.nsp", kRoots) == "usb-games:Zelda.nsp",
           "absolute ROM under a storage root uses the root alias");
    Expect(RomIdentity("rpg/Game.xci", kRoots) == "game-files:rpg/Game.xci",
           "relative ROM uses the game-files alias");
    Expect(RomIdentity("/mnt/usb0/eden/roms//rpg/./Game.xci", kRoots) == "usb-games:rpg/Game.xci",
           "repeated slashes and dot segments normalise to one identity");
    Expect(RomIdentity("/mnt/usb0/eden/roms2/Zelda.nsp", kRoots).empty(),
           "a root prefix must end on a path segment");
    Expect(RomIdentity("/mnt/usb9/eden/roms/Zelda.nsp", kRoots).empty(),
           "an absolute ROM outside every root is unresolved");
    Expect(RomIdentity("../Zelda.nsp", kRoots).empty(), "a relative ROM with .. is unresolved");
    Expect(RomIdentity("Zelda.nsp", {}).empty(),
           "a basename without a declared root is unresolved");
    Expect(RomIdentity("/mnt/usb0/eden/roms/Zelda.nsp", {{"usb-a", "/mnt/usb0/eden/roms"}}) !=
               RomIdentity("/mnt/usb1/eden/roms/Zelda.nsp", {{"usb-b", "/mnt/usb1/eden/roms"}}),
           "the same basename under two storage roots is two games");
    Expect(RomIdentity("/mnt/usb0/eden/roms/Zelda.nsp", {{"usb-games", "/mnt/usb1/eden/roms"}}).empty(),
           "a storage root alias is bound to the path declared for it");
}

void CheckOneToOne() {
    const Mapping mapping = Resolve({Tile("PPSA99201", "/mnt/usb0/eden/roms/Zelda.nsp")},
                                    {Game("zelda-botw", "/mnt/usb0/eden/roms/Zelda.nsp")}, kRoots);
    const GameRow* game = FindGame(mapping, "zelda-botw");
    Expect(game != nullptr && game->status == Status::mapped && game->title_id == "PPSA99201",
           "one forwarder with the same ROM and system maps to one game");
    const TileRow* tile = FindTile(mapping, "PPSA99201");
    Expect(tile != nullptr && tile->status == Status::mapped && tile->game_key == "zelda-botw",
           "the tile maps back to the same game");
}

void CheckTitleIdReuse() {
    const Mapping mapping = Resolve({Tile("PPSA99202", "/mnt/usb0/eden/roms/A.nsp"),
                                     Tile("PPSA99202", "/mnt/usb0/eden/roms/B.nsp")},
                                    {Game("game-a", "/mnt/usb0/eden/roms/A.nsp"),
                                     Game("game-b", "/mnt/usb0/eden/roms/B.nsp")},
                                    kRoots);
    const TileRow* tile = FindTile(mapping, "PPSA99202");
    Expect(tile != nullptr && tile->status == Status::reused, "a title ID used twice is reused");
    const GameRow* game = FindGame(mapping, "game-a");
    Expect(game != nullptr && game->status == Status::unknown && game->title_id.empty(),
           "a game whose tile reuses a title ID is not mapped");
}

void CheckAmbiguousGame() {
    const Mapping mapping = Resolve({Tile("PPSA99203", "/mnt/usb0/eden/roms/Dup.nsp"),
                                     Tile("PPSA99204", "/mnt/usb0/eden/roms/Dup.nsp")},
                                    {Game("dup-game", "/mnt/usb0/eden/roms/Dup.nsp")}, kRoots);
    const GameRow* game = FindGame(mapping, "dup-game");
    Expect(game != nullptr && game->status == Status::ambiguous && game->title_id.empty(),
           "a game with two candidate tiles is rejected as ambiguous");
    const TileRow* tile = FindTile(mapping, "PPSA99203");
    Expect(tile != nullptr && tile->status == Status::ambiguous,
           "each candidate tile of an ambiguous game is reported as ambiguous");
}

void CheckAmbiguousTile() {
    const Mapping mapping = Resolve({Tile("PPSA99205", "/mnt/usb0/eden/roms/Same.nsp")},
                                    {Game("same-one", "/mnt/usb0/eden/roms/Same.nsp"),
                                     Game("same-two", "/mnt/usb0/eden/roms/Same.nsp")},
                                    kRoots);
    const TileRow* tile = FindTile(mapping, "PPSA99205");
    Expect(tile != nullptr && tile->status == Status::ambiguous && tile->game_key.empty(),
           "a tile with two candidate games is rejected as ambiguous");
    const GameRow* game = FindGame(mapping, "same-one");
    Expect(game != nullptr && game->status == Status::ambiguous,
           "a game sharing an ambiguous tile is not mapped");
}

void CheckInvalidMetadata() {
    const Mapping mapping = Resolve(
        {Tile("PPSA99206", "/mnt/usb0/eden/roms/Wrong.nsp", "switch", "PPSA00001"),
         Tile("PPSA99207", "/mnt/usb0/eden/roms/NoSystem.nsp", ""),
         Tile("PPSA9920", "/mnt/usb0/eden/roms/Short.nsp"),
         Tile("PPSA99208", "/mnt/usb9/eden/roms/Gone.nsp")},
        {Game("wrong-target", "/mnt/usb0/eden/roms/Wrong.nsp"),
         Game("no-system", "/mnt/usb0/eden/roms/NoSystem.nsp"),
         Game("short-title", "/mnt/usb0/eden/roms/Short.nsp"),
         Game("gone", "/mnt/usb9/eden/roms/Gone.nsp")},
        kRoots);
    Expect(FindTile(mapping, "PPSA99206")->status == Status::unknown,
           "a forwarder with another target is unknown");
    Expect(FindTile(mapping, "PPSA99207")->status == Status::unknown,
           "a forwarder without a system or core is unknown");
    Expect(FindTile(mapping, "PPSA9920")->status == Status::unknown,
           "a malformed title ID is unknown");
    Expect(FindTile(mapping, "PPSA99208")->status == Status::unknown,
           "a forwarder with an unresolved ROM is unknown");
    Expect(FindGame(mapping, "wrong-target")->status == Status::unknown,
           "a game without a valid candidate tile is unknown");
}

void CheckProtectedApp() {
    const Mapping mapping = Resolve({Tile("PPSA98515", "/mnt/usb0/eden/roms/Emu.nsp")},
                                    {Game("emu-game", "/mnt/usb0/eden/roms/Emu.nsp")}, kRoots);
    const TileRow* tile = FindTile(mapping, "PPSA98515");
    Expect(tile != nullptr && tile->protected_app, "the emulator app is listed as protected");
    Expect(IsProtected("PPSA98515") && !IsProtected("PPSA99201"),
           "only the listed title IDs are protected");
    const Mapping empty = Resolve({}, {}, kRoots);
    const TileRow* absent = FindTile(empty, "PPSA98515");
    Expect(absent != nullptr && absent->protected_app && absent->status == Status::unknown,
           "a protected app with no tile record is still listed in the plan");
}

VM::Matrix Fixture() {
    const std::string csv =
        "schema_version,revision,game_key,system_or_core,user:alice,user:bob\n"
        "1,3,zelda-botw,switch,1,0\n"
        "1,3,dup-game,switch,1,1\n"
        "1,3,emu-game,switch,0,0\n"
        "1,3,same-one,switch,1,0\n"
        "1,3,wrong-target,switch,1,0\n";
    const VM::Result result = VM::Parse(csv);
    if (!result.ok) std::printf("fixture matrix rejected: %s\n", VM::ErrorName(result.error));
    return result.matrix;
}

void CheckPlan() {
    const Mapping mapping = Resolve(
        {Tile("PPSA99201", "/mnt/usb0/eden/roms/Zelda.nsp"),
         Tile("PPSA99203", "/mnt/usb0/eden/roms/Dup.nsp"),
         Tile("PPSA99204", "/mnt/usb0/eden/roms/Dup.nsp"),
         Tile("PPSA99202", "/mnt/usb0/eden/roms/Reused.nsp"),
         Tile("PPSA99202", "/mnt/usb0/eden/roms/Reused2.nsp"),
         Tile("PPSA98515", "/mnt/usb0/eden/roms/Emu.nsp")},
        {Game("zelda-botw", "/mnt/usb0/eden/roms/Zelda.nsp"),
         Game("dup-game", "/mnt/usb0/eden/roms/Dup.nsp"),
         Game("emu-game", "/mnt/usb0/eden/roms/Emu.nsp")},
        kRoots);
    const std::vector<UserPlan> plans = Plan(mapping, Fixture(), {"alice", "bob", "carol"});

    const UserPlan* alice = FindUser(plans, "alice");
    const UserPlan* bob = FindUser(plans, "bob");
    const UserPlan* carol = FindUser(plans, "carol");
    Expect(alice != nullptr && !alice->baseline, "a managed user gets a filtered plan");
    Expect(alice && FindRow(*alice, "PPSA99201")->action == Action::visible,
           "a mapped tile the user sees stays visible");
    Expect(bob && FindRow(*bob, "PPSA99201")->action == Action::hidden,
           "a mapped tile the user does not see is hidden");
    Expect(bob && FindRow(*bob, "PPSA99203")->action == Action::untouched,
           "an ambiguous tile stays untouched in the plan");
    Expect(bob && FindRow(*bob, "PPSA99202")->action == Action::untouched,
           "a reused title ID stays untouched in the plan");
    Expect(bob && FindRow(*bob, "PPSA99208") == nullptr,
           "a tile absent from the mapping is not in the plan");
    Expect(bob && FindRow(*bob, "PPSA98515")->action == Action::visible,
           "a protected app never appears as hidden for a user who cannot see its game");
    Expect(alice && FindRow(*alice, "PPSA98515")->action == Action::visible,
           "a protected app stays visible for a user who sees its game");
    Expect(bob && HasHidden(*bob), "bob has at least one hidden tile");
    Expect(carol != nullptr && carol->baseline && !HasHidden(*carol),
           "an unknown user receives the unfiltered baseline");
    Expect(carol && FindRow(*carol, "PPSA99201")->action == Action::visible,
           "the baseline shows a mapped tile");
}

bool HasLine(const std::vector<std::string>& lines, std::string_view wanted) {
    for (const std::string& line : lines)
        if (line == wanted) return true;
    return false;
}

void CheckSwitch() {
    Expect(!VS::SwitchEnabled(nullptr), "the plan switch is off when unset");
    Expect(!VS::SwitchEnabled(""), "the plan switch is off when empty");
    Expect(!VS::SwitchEnabled("0"), "the plan switch is off when 0");
    Expect(VS::SwitchEnabled("1"), "the plan switch is on for 1");
}

void CheckCatalog() {
    const std::string text =
        "# owner catalog, local to the console\n"
        "root usb-games /mnt/usb0/eden/roms/\n"
        "root game-files /data/eglantineps5/roms\n"
        "user alice\n"
        "user bob\n"
        "game zelda-botw switch /mnt/usb0/eden/roms/Zelda.nsp\n";
    VS::Catalog catalog;
    Expect(VS::ParseCatalog(text, catalog), "a well-formed catalog parses");
    Expect(catalog.roots.size() == 2 && catalog.roots[0].path == "/mnt/usb0/eden/roms",
           "a trailing slash on a storage root is dropped");
    Expect(catalog.users.size() == 2 && catalog.users[1] == "bob",
           "console users are read in order");
    Expect(catalog.games.size() == 1 && catalog.games[0].system_or_core == "switch" &&
               catalog.games[0].rom == "/mnt/usb0/eden/roms/Zelda.nsp",
           "a game line keeps its system and ROM path");
    VS::Catalog bad;
    Expect(!VS::ParseCatalog("root usb-games\n", bad), "a root line without a path is rejected");
    Expect(!VS::ParseCatalog("game zelda-botw switch\n", bad),
           "a game line without a ROM is rejected");
}

void CheckForwarderParse() {
    const std::string forwarder =
        "{\"format\":\"ps5-forwarder/1\",\"target\":\"PPSA98515\","
        "\"args\":[\"--rom\",\"/mnt/usb0/eden/roms/Zelda.nsp\"],"
        "\"creator\":\"EglantinePS5\",\"system_or_core\":\"switch\"}";
    const std::string param =
        "{\n  \"conceptId\": \"99201\",\n"
        "  \"contentId\": \"UP9000-PPSA99201_00-PS5FORWARDER0000\",\n  \"contentVersion\": \"01.000.000\"\n}";
    const TileRecord tile = VS::ParseForwarder(forwarder, param);
    Expect(tile.title_id == "PPSA99201", "the title ID comes from the param contentId");
    Expect(tile.target == "PPSA98515", "the target comes from the forwarder metadata");
    Expect(tile.rom == "/mnt/usb0/eden/roms/Zelda.nsp", "the ROM comes from the --rom argument");
    Expect(tile.system_or_core == "switch", "the system or core comes from the forwarder metadata");
    const TileRecord bare =
        VS::ParseForwarder("{\"target\":\"PPSA98515\",\"args\":[\"--rom\",\"Zelda.nsp\"]}", "{}");
    Expect(bare.title_id.empty() && bare.system_or_core.empty(),
           "a forwarder without a contentId or a system keeps those fields empty");
    Expect(bare.rom == "Zelda.nsp", "a relative --rom is read as written");
}

void CheckReport() {
    const std::vector<CatalogGame> games = {
        Game("zelda-botw", "/mnt/usb0/eden/roms/Zelda.nsp")};
    const std::vector<TileRecord> tiles = {Tile("PPSA99201", "/mnt/usb0/eden/roms/Zelda.nsp")};
    const Mapping mapping = Resolve(tiles, games, kRoots);
    const std::vector<std::string> lines = VS::Report(mapping, Fixture(), {"carol"});

    Expect(HasLine(lines, "TILE_FILTER plan game=zelda-botw status=mapped title=PPSA99201"),
           "the report prints the game to tile mapping");
    Expect(HasLine(lines, "TILE_FILTER plan tile=PPSA99201 status=mapped game=zelda-botw protected=no"),
           "the report prints the tile to game mapping");
    Expect(HasLine(lines, "TILE_FILTER plan user=bob tile=PPSA99201 action=hidden reason=user does not see game"),
           "the report prints a hidden change for a managed user");
    Expect(HasLine(lines, "TILE_FILTER plan user=bob changes hidden=1 visible=1 untouched=0"),
           "the report counts the planned changes per managed user");
    Expect(HasLine(lines, "TILE_FILTER plan user=carol baseline=yes"),
           "the report marks an unknown user as the baseline");
    Expect(HasLine(lines, "TILE_FILTER plan user=carol tile=PPSA99201 action=visible reason=baseline"),
           "the baseline plan shows the tile visible");
    bool leaks_path = false;
    for (const std::string& line : lines)
        if (line.find("/mnt/") != std::string::npos) leaks_path = true;
    Expect(!leaks_path, "the report prints no ROM path");
}

void CheckMatrixMissingGame() {
    const Mapping mapping = Resolve({Tile("PPSA99209", "/mnt/usb0/eden/roms/Absent.nsp")},
                                    {Game("absent-game", "/mnt/usb0/eden/roms/Absent.nsp")}, kRoots);
    const std::vector<UserPlan> plans = Plan(mapping, Fixture(), {"bob"});
    const UserPlan* bob = FindUser(plans, "bob");
    Expect(bob && FindRow(*bob, "PPSA99209")->action == Action::untouched,
           "a mapped game missing from the matrix stays untouched");
}

VM::Matrix NativeMatrix() {
    const std::string csv =
        "schema_version,revision,game_key,system_or_core,user:alice,user:bob\n"
        "1,4,native-game,switch,1,0\n"
        "1,4,emu-game,switch,0,0\n"
        "1,4,no-catalog,switch,1,1\n";
    return VM::Parse(csv).matrix;
}

void CheckNativeMapping() {
    const Mapping mapping = Resolve({}, {CatalogGame{"native-game", "switch", ""}}, kRoots,
                                    {NativeGame{"native-game", "PPSA99210"}});
    const GameRow* game = FindGame(mapping, "native-game");
    Expect(game != nullptr && game->status == Status::mapped && game->title_id == "PPSA99210",
           "a native title ID maps a game key to its tile");
    const TileRow* tile = FindTile(mapping, "PPSA99210");
    Expect(tile != nullptr && tile->status == Status::mapped && tile->native &&
               tile->game_key == "native-game",
           "the native tile maps back to the game and is marked native");

    const Mapping dual = Resolve({Tile("PPSA99211", "/mnt/usb0/eden/roms/Dual.nsp")},
                                 {Game("dual-game", "/mnt/usb0/eden/roms/Dual.nsp")}, kRoots,
                                 {NativeGame{"dual-game", "PPSA99212"}});
    const GameRow* both = FindGame(dual, "dual-game");
    Expect(both != nullptr && both->status == Status::ambiguous && both->title_id.empty(),
           "a game with a forwarder tile and a native title ID is ambiguous");

    const Mapping shared = Resolve({Tile("PPSA99213", "/mnt/usb0/eden/roms/Reuse.nsp")},
                                   {CatalogGame{"native-reuse", "switch", ""}}, kRoots,
                                   {NativeGame{"native-reuse", "PPSA99213"}});
    const GameRow* reused = FindGame(shared, "native-reuse");
    Expect(reused != nullptr && reused->status == Status::reused && reused->title_id.empty(),
           "a native title ID that a forwarder tile also uses is reused");
}

void CheckNativeMissingMapping() {
    const Mapping mapping = Resolve({}, {CatalogGame{"no-catalog", "switch", ""}}, kRoots, {});
    const GameRow* game = FindGame(mapping, "no-catalog");
    Expect(game != nullptr && game->status == Status::unknown && game->title_id.empty(),
           "a game key with no catalog entry is unknown");
    Expect(mapping.tiles.size() == 1 && mapping.tiles[0].protected_app &&
               !mapping.tiles[0].native,
           "a game key with no catalog entry adds no tile but the protected app");
    const std::vector<UserPlan> plans = Plan(mapping, NativeMatrix(), {});
    bool applied = false;
    for (const UserPlan& plan : plans)
        for (const PlanRow& row : plan.rows)
            if (row.reason != "protected app") applied = true;
    Expect(plans.size() == 2 && !applied,
           "a game key with no catalog entry is applied to no user");
    const std::vector<std::string> lines = VS::Report(mapping, NativeMatrix(), {});
    Expect(HasLine(lines, "TILE_FILTER plan game=no-catalog status=unknown title=-"),
           "the report prints the game key with no catalog entry");
}

void CheckNativePlan() {
    const Mapping mapping = Resolve({}, {CatalogGame{"native-game", "switch", ""}}, kRoots,
                                    {NativeGame{"native-game", "PPSA99210"}});
    const std::vector<UserPlan> plans = Plan(mapping, NativeMatrix(), {"carol"});
    const UserPlan* alice = FindUser(plans, "alice");
    const UserPlan* bob = FindUser(plans, "bob");
    const UserPlan* carol = FindUser(plans, "carol");
    Expect(alice && FindRow(*alice, "PPSA99210") &&
               FindRow(*alice, "PPSA99210")->action == Action::visible,
           "a native game the user sees stays visible");
    Expect(bob && FindRow(*bob, "PPSA99210") && FindRow(*bob, "PPSA99210")->action == Action::hidden,
           "a native game the user does not see is hidden");
    Expect(carol && carol->baseline && FindRow(*carol, "PPSA99210") &&
               FindRow(*carol, "PPSA99210")->action == Action::visible,
           "the baseline shows a native game");
}

void CheckNativeProtected() {
    const Mapping mapping = Resolve({}, {CatalogGame{"emu-game", "switch", ""}}, kRoots,
                                    {NativeGame{"emu-game", "PPSA98515"}});
    const std::vector<UserPlan> plans = Plan(mapping, NativeMatrix(), {});
    const UserPlan* bob = FindUser(plans, "bob");
    Expect(bob && FindRow(*bob, "PPSA98515") &&
               FindRow(*bob, "PPSA98515")->action == Action::visible,
           "a protected native title stays visible for a user who does not see its game");
    Expect(bob && !HasHidden(*bob), "a protected native title is never hidden");
}

void CheckNativeCatalog() {
    VS::Catalog catalog;
    Expect(VS::ParseCatalog("native zelda-botw PPSA99201\nnative pad-game CUSA01234\n", catalog) &&
               catalog.natives.size() == 2 && catalog.natives[1].game_key == "pad-game" &&
               catalog.natives[1].title_id == "CUSA01234",
           "a native line maps a game key to a PS5 or PS4 title ID");
    VS::Catalog bad;
    Expect(!VS::ParseCatalog("native zelda-botw\n", bad),
           "a native line without a title ID is rejected");
    Expect(!VS::ParseCatalog("native zelda-botw PPSA9\n", bad),
           "a native line with a short title ID is rejected");
    Expect(!VS::ParseCatalog("native zelda-botw XXXX01234\n", bad),
           "a native line with another title ID prefix is rejected");
}

void CheckNativeReport() {
    const Mapping mapping = Resolve({}, {CatalogGame{"native-game", "switch", ""}}, kRoots,
                                    {NativeGame{"native-game", "PPSA99210"}});
    const std::vector<std::string> lines = VS::Report(mapping, NativeMatrix(), {});
    Expect(HasLine(lines, "TILE_FILTER plan game=native-game status=mapped title=PPSA99210"),
           "the report prints the native game with its title ID");
    Expect(HasLine(lines, "TILE_FILTER plan user=bob native game=native-game title=PPSA99210 action=hidden reason=user does not see game"),
           "the report prints the native game's value for each user");
}

// Issue #245: the sheet names a user "Name | 278477928"; the catalog names the same user
// "user 0278477928", the suffix of its table tbl_iconinfo_0278477928.
void CheckUserIdPadding() {
    VS::Catalog catalog;
    Expect(VS::ParseCatalog("user 278477928\nuser 0278477916\nuser alice\n", catalog) &&
               catalog.users.size() == 3 && catalog.users[0] == "0278477928" &&
               catalog.users[1] == "0278477916" && catalog.users[2] == "alice",
           "a catalog user of 9 digits is zero-padded to 10, other IDs keep their value");

    const VM::Result sheet = VM::Parse(
        "schema_version,revision,game_key,system_or_core,Name | 278477928\n"
        "1,1,zelda-botw,switch,0\n");
    Expect(sheet.ok, "the sheet with a 9-digit user ID parses");
    const Mapping mapping = Resolve({Tile("PPSA99201", "/mnt/usb0/eden/roms/Zelda.nsp")},
                                    {Game("zelda-botw", "/mnt/usb0/eden/roms/Zelda.nsp")}, kRoots);
    const std::vector<UserPlan> plans = Plan(mapping, sheet.matrix, {"0278477928"});
    const UserPlan* user = FindUser(plans, "0278477928");
    Expect(plans.size() == 1 && user != nullptr && !user->baseline,
           "the sheet ID 278477928 and the catalog ID 0278477928 plan one managed user");
    Expect(user && FindRow(*user, "PPSA99201") && FindRow(*user, "PPSA99201")->action == Action::hidden,
           "the padded user gets the sheet value for its tile");
    const std::vector<UserPlan> raw = Plan(mapping, sheet.matrix, {"278477928"});
    Expect(raw.size() == 1 && raw[0].user_id == "0278477928" && !raw[0].baseline,
           "a 9-digit console user ID also matches the padded sheet user");
}

// Issue #246: the forwarder writer writes no system_or_core, so a forwarder tile reaches a matrix
// row only through an explicit "tile <key> <title ID>" catalog line.
const char* const kForwarderNoSystem =
    "{\"format\":\"ps5-forwarder/1\",\"target\":\"PPSA98515\","
    "\"args\":[\"--rom\",\"/mnt/usb0/eden/roms/%s\"],\"creator\":\"EglantinePS5\"}";

TileRecord ForwarderTile(const std::string& title, const std::string& rom) {
    char forwarder[512];
    std::snprintf(forwarder, sizeof(forwarder), kForwarderNoSystem, rom.c_str());
    const std::string param = "{\"contentId\": \"UP9000-" + title + "_00-PS5FORWARDER0000\"}";
    return VS::ParseForwarder(forwarder, param);
}

void CheckTileLinkCatalog() {
    VS::Catalog catalog;
    Expect(VS::ParseCatalog("tile star-fox PPSA99204\ntile pad-game CUSA01234\n", catalog) &&
               catalog.tiles.size() == 2 && catalog.tiles[0].game_key == "star-fox" &&
               catalog.tiles[0].title_id == "PPSA99204" && catalog.tiles[1].title_id == "CUSA01234",
           "a tile line maps a game key to a title ID");
    VS::Catalog bad;
    Expect(!VS::ParseCatalog("tile star-fox\n", bad), "a tile line without a title ID is rejected");
    Expect(!VS::ParseCatalog("tile star-fox PPSA9920\n", bad),
           "a tile line with a short title ID is rejected");
    Expect(!VS::ParseCatalog("tile star-fox ppsa99204\n", bad),
           "a tile line with a lowercase title ID prefix is rejected");
    Expect(!VS::ParseCatalog("tile star-fox PPSA9920X\n", bad),
           "a tile line with a non-digit title ID suffix is rejected");
}

void CheckTileLinkForwarder() {
    const Mapping mapping =
        Resolve({ForwarderTile("PPSA99204", "StarFox.z64")},
                {CatalogGame{"star-fox", "n64", ""}}, kRoots, {}, {TileLink{"star-fox", "PPSA99204"}});
    const GameRow* game = FindGame(mapping, "star-fox");
    Expect(game != nullptr && game->status == Status::mapped && game->title_id == "PPSA99204",
           "a tile line maps a game to a forwarder tile without system_or_core");
    const TileRow* tile = FindTile(mapping, "PPSA99204");
    Expect(tile != nullptr && tile->status == Status::mapped && tile->game_key == "star-fox" &&
               !tile->native,
           "the forwarder tile named by a tile line maps back to the game");
}

void CheckTileLinkWinsOverRom() {
    const Mapping mapping = Resolve({Tile("PPSA99214", "/mnt/usb0/eden/roms/Rom.nsp"),
                                     Tile("PPSA99215", "/mnt/usb0/eden/roms/Other.nsp")},
                                    {Game("rom-game", "/mnt/usb0/eden/roms/Rom.nsp")}, kRoots, {},
                                    {TileLink{"rom-game", "PPSA99215"}});
    const GameRow* game = FindGame(mapping, "rom-game");
    Expect(game != nullptr && game->status == Status::mapped && game->title_id == "PPSA99215",
           "a tile line wins over the ROM path match");
    const TileRow* rom_tile = FindTile(mapping, "PPSA99214");
    Expect(rom_tile != nullptr && rom_tile->status == Status::unknown,
           "the ROM path tile of a game with a tile line is not mapped");
}

void CheckTileLinkNative() {
    const Mapping mapping = Resolve({}, {CatalogGame{"native-game", "switch", ""}}, kRoots, {},
                                    {TileLink{"native-game", "PPSA99210"}});
    const GameRow* game = FindGame(mapping, "native-game");
    Expect(game != nullptr && game->status == Status::mapped && game->title_id == "PPSA99210",
           "a tile line maps a game to a native tile");
    const TileRow* tile = FindTile(mapping, "PPSA99210");
    Expect(tile != nullptr && tile->status == Status::mapped && tile->native &&
               tile->game_key == "native-game",
           "a tile line without a forwarder folder adds a native tile");

    const Mapping both = Resolve({ForwarderTile("PPSA99204", "StarFox.z64")},
                                 {CatalogGame{"star-fox", "n64", ""}}, kRoots,
                                 {NativeGame{"star-fox", "PPSA99204"}},
                                 {TileLink{"star-fox", "PPSA99204"}});
    const TileRow* forwarder = FindTile(both, "PPSA99204");
    Expect(FindGame(both, "star-fox")->status == Status::mapped && forwarder != nullptr &&
               forwarder->status == Status::mapped,
           "a tile line is never a reuse, also next to a native line of the same game");
}

void CheckTileLinkAmbiguous() {
    const Mapping title = Resolve({ForwarderTile("PPSA99216", "Shared.z64")},
                                  {CatalogGame{"key-one", "n64", ""}, CatalogGame{"key-two", "n64", ""}},
                                  kRoots, {},
                                  {TileLink{"key-one", "PPSA99216"}, TileLink{"key-two", "PPSA99216"}});
    Expect(FindGame(title, "key-one")->status == Status::ambiguous &&
               FindGame(title, "key-two")->status == Status::ambiguous &&
               FindGame(title, "key-one")->title_id.empty(),
           "two keys naming one title ID are both ambiguous");
    Expect(FindTile(title, "PPSA99216")->status == Status::ambiguous,
           "a title ID named by two keys is ambiguous");

    const Mapping key = Resolve({ForwarderTile("PPSA99217", "A.z64"), ForwarderTile("PPSA99218", "B.z64")},
                                {CatalogGame{"two-tiles", "n64", ""}}, kRoots, {},
                                {TileLink{"two-tiles", "PPSA99217"}, TileLink{"two-tiles", "PPSA99218"}});
    Expect(FindGame(key, "two-tiles")->status == Status::ambiguous &&
               FindTile(key, "PPSA99217")->status == Status::ambiguous &&
               FindTile(key, "PPSA99218")->status == Status::ambiguous,
           "one key with two tile lines leaves the game and both tiles ambiguous");

    const std::string csv = "schema_version,revision,game_key,system_or_core,user:alice\n"
                            "1,5,key-one,n64,0\n1,5,key-two,n64,0\n";
    const std::vector<UserPlan> plans = Plan(title, VM::Parse(csv).matrix, {});
    const UserPlan* alice = FindUser(plans, "alice");
    Expect(alice && FindRow(*alice, "PPSA99216")->action == Action::untouched,
           "an ambiguous tile line leaves the tile untouched");
}

// The console case of issue #246: two users, star-fox hidden for one, the forwarder tile PPSA99204.
void CheckTileLinkConsoleCase() {
    VS::Catalog catalog;
    const bool parsed = VS::ParseCatalog("user 0278477937\n"
                                         "user 0278477928\n"
                                         "native star-fox PPSA99204\n"
                                         "tile star-fox PPSA99204\n",
                                         catalog);
    Expect(parsed, "the console catalog with a tile line parses");
    const std::string csv =
        "schema_version,revision,game_key,system_or_core,user:0278477937,user:0278477928\n"
        "1,1,star-fox,n64,0,1\n";
    const VM::Result matrix = VM::Parse(csv);
    Expect(matrix.ok, "the console matrix parses");
    std::vector<CatalogGame> games;
    for (const VM::Game& row : matrix.matrix.games)
        games.push_back({row.game_key, row.system_or_core, {}});
    const Mapping mapping = Resolve({ForwarderTile("PPSA99204", "StarFox.z64"),
                                     ForwarderTile("PPSA99205", "Other.z64")},
                                    games, catalog.roots, catalog.natives, catalog.tiles);
    const std::vector<std::string> lines = VS::Report(mapping, matrix.matrix, catalog.users);
    Expect(HasLine(lines, "TILE_FILTER plan game=star-fox status=mapped title=PPSA99204"),
           "the console case maps star-fox to PPSA99204");
    Expect(HasLine(lines, "TILE_FILTER plan tile=PPSA99204 status=mapped game=star-fox protected=no"),
           "the console case maps PPSA99204 back to star-fox");
    const std::vector<UserPlan> plans = Plan(mapping, matrix.matrix, catalog.users);
    std::size_t changes = 0;
    for (const UserPlan& plan : plans)
        for (const PlanRow& row : plan.rows)
            if (row.action == Action::hidden) ++changes;
    const UserPlan* hidden_user = FindUser(plans, "0278477937");
    Expect(changes == 1 && hidden_user && FindRow(*hidden_user, "PPSA99204") &&
               FindRow(*hidden_user, "PPSA99204")->action == Action::hidden,
           "the console case plans one change for the user who does not see star-fox");
}

// Issue #256: EDEN_VISIBILITY_UNLISTED_HIDDEN hides, for each listed user, every game tile of the user's
// table that no sheet row maps.
void CheckUnlistedSwitch() {
    std::vector<std::string> users;
    Expect(ParseUnlistedUsers(nullptr, users) && users.empty(), "an unset unlisted switch lists no user");
    Expect(ParseUnlistedUsers("", users) && users.empty(), "an empty unlisted switch lists no user");
    Expect(ParseUnlistedUsers("278477937, 0278477928", users) && users.size() == 2 &&
               users[0] == "0278477937" && users[1] == "0278477928",
           "the unlisted switch pads each 9-digit user ID to the table suffix");
    Expect(!ParseUnlistedUsers("27847793", users) && users.empty(),
           "an 8-digit user ID rejects the unlisted switch");
    Expect(!ParseUnlistedUsers("0278477937,abc", users) && users.empty(),
           "a user ID with a letter rejects the unlisted switch");
    Expect(!ParseUnlistedUsers("0278477937,", users) && users.empty(),
           "an empty entry rejects the unlisted switch");
    Expect(std::string_view{kUnlistedSwitch} == "EDEN_VISIBILITY_UNLISTED_HIDDEN",
           "the unlisted switch has its documented name");
}

void CheckUnlistedHidden() {
    const Mapping mapping = Resolve(
        {Tile("PPSA99201", "/mnt/usb0/eden/roms/Zelda.nsp"),
         Tile("PPSA99203", "/mnt/usb0/eden/roms/Dup.nsp"),
         Tile("PPSA99204", "/mnt/usb0/eden/roms/Dup.nsp"),
         Tile("PPSA99205", "/mnt/usb0/eden/roms/NotInSheet.nsp")},
        {Game("zelda-botw", "/mnt/usb0/eden/roms/Zelda.nsp"),
         Game("dup-game", "/mnt/usb0/eden/roms/Dup.nsp")},
        kRoots);
    std::vector<UserPlan> plans = Plan(mapping, Fixture(), {"alice", "bob", "carol"});
    UnlistedTitles titles;
    titles["alice"] = {"PPSA99201", "PPSA11111", "CUSA22222", "NPXS40075", "NPXS20001", "ORBT00001",
                       "PPSA98515", "PPSA99203", "PPSA99205", "PPSA33333", "PPSA33333"};
    titles["carol"] = {"PPSA11111"};
    HideUnlisted(plans, mapping, titles);

    const UserPlan* alice = FindUser(plans, "alice");
    const UserPlan* bob = FindUser(plans, "bob");
    const UserPlan* carol = FindUser(plans, "carol");
    const auto action = [](const UserPlan* plan, std::string_view title, Action want,
                           std::string_view reason) {
        const PlanRow* row = plan ? FindRow(*plan, title) : nullptr;
        return row != nullptr && row->action == want && row->reason == reason;
    };
    Expect(action(alice, "PPSA11111", Action::hidden, "unlisted"),
           "a listed user hides a PPSA game tile with no sheet row");
    Expect(action(alice, "CUSA22222", Action::hidden, "unlisted"),
           "a listed user hides a CUSA game tile with no sheet row");
    Expect(action(alice, "PPSA99205", Action::hidden, "unlisted"),
           "a listed user hides a forwarder tile that no sheet row maps");
    Expect(action(alice, "PPSA99201", Action::visible, "user sees game"),
           "a mapped tile follows the sheet for a listed user");
    Expect(action(alice, "PPSA99203", Action::untouched, "ambiguous tile"),
           "an ambiguous tile stays untouched for a listed user");
    Expect(alice && FindRow(*alice, "NPXS40075") == nullptr && FindRow(*alice, "NPXS20001") == nullptr,
           "a system title stays out of the plan of a listed user");
    Expect(alice && FindRow(*alice, "ORBT00001") == nullptr,
           "an allowlisted title stays out of the plan of a listed user");
    Expect(action(alice, "PPSA98515", Action::visible, "protected app"),
           "a protected app stays visible for a listed user");
    Expect(alice && FindRow(*alice, "PPSA33333") == nullptr,
           "a title with two rows in the user table stays untouched");
    std::size_t rows = 0;
    for (const PlanRow& row : alice ? alice->rows : std::vector<PlanRow>{})
        if (row.title_id == "PPSA11111") ++rows;
    Expect(rows == 1, "an unlisted title enters the plan once");
    Expect(bob && FindRow(*bob, "PPSA11111") == nullptr && action(bob, "PPSA99205", Action::untouched, "unknown tile"),
           "a user that is not listed keeps today's plan");
    Expect(carol && carol->baseline && FindRow(*carol, "PPSA11111") == nullptr,
           "a baseline user is never filtered by the unlisted switch");

    const std::vector<std::string> lines = VS::Report(mapping, Fixture(), {}, titles);
    Expect(HasLine(lines, "TILE_FILTER plan user=alice tile=PPSA11111 action=hidden reason=unlisted"),
           "the plan log names the reason unlisted");
    Expect(!HasLine(lines, "TILE_FILTER plan user=bob tile=PPSA11111 action=hidden reason=unlisted"),
           "the plan log hides nothing unlisted for a user that is not listed");
}

} // namespace

// Issue #255: with EDEN_VISIBILITY_PROTECTED_FOLLOW on, a mapped protected app follows the matrix.
void CheckProtectedFollow() {
    const Mapping mapping = Resolve({Tile("PPSA99201", "/mnt/usb0/eden/roms/Zelda.nsp")},
                                    {Game("zelda-botw", "/mnt/usb0/eden/roms/Zelda.nsp"),
                                     Game("emu-game", "/mnt/usb0/eden/roms/Emu.nsp")},
                                    kRoots, {},
                                    {TileLink{"emu-game", "PPSA98515"}});
    const TileRow* tile = FindTile(mapping, "PPSA98515");
    Expect(tile != nullptr && tile->protected_app && tile->status == Status::mapped,
           "a tile link maps the protected app to its game key");
    Expect(std::string(kProtectedFollowSwitch) == "EDEN_VISIBILITY_PROTECTED_FOLLOW",
           "the follow switch has its documented name");

    const std::vector<UserPlan> off = Plan(mapping, Fixture(), {});
    const UserPlan* bob_off = FindUser(off, "bob");
    Expect(bob_off && FindRow(*bob_off, "PPSA98515")->action == Action::visible &&
               FindRow(*bob_off, "PPSA98515")->reason == "protected app",
           "with the follow switch off the protected app stays visible");

    const std::vector<UserPlan> on = Plan(mapping, Fixture(), {"carol"}, true);
    const UserPlan* alice = FindUser(on, "alice");
    const UserPlan* bob = FindUser(on, "bob");
    const UserPlan* carol = FindUser(on, "carol");
    Expect(bob && FindRow(*bob, "PPSA98515")->action == Action::hidden,
           "with the follow switch on a user who does not see the game gets the protected app hidden");
    Expect(alice && FindRow(*alice, "PPSA98515")->action == Action::hidden,
           "with the follow switch on the matrix cell decides for every managed user");
    Expect(carol && carol->baseline && FindRow(*carol, "PPSA98515")->action == Action::visible,
           "an unknown user keeps the protected app in the baseline");

    const Mapping unmapped = Resolve({}, {}, kRoots);
    const std::vector<UserPlan> plain = Plan(unmapped, Fixture(), {}, true);
    const UserPlan* bob_plain = FindUser(plain, "bob");
    Expect(bob_plain && FindRow(*bob_plain, "PPSA98515")->action == Action::visible &&
               FindRow(*bob_plain, "PPSA98515")->reason == "protected app",
           "a protected app with no mapped game stays visible with the follow switch on");
}

int main() {
    CheckUnlistedSwitch();
    CheckUnlistedHidden();
    CheckTileLinkCatalog();
    CheckTileLinkForwarder();
    CheckTileLinkWinsOverRom();
    CheckTileLinkNative();
    CheckTileLinkAmbiguous();
    CheckTileLinkConsoleCase();
    CheckRomIdentity();
    CheckOneToOne();
    CheckTitleIdReuse();
    CheckAmbiguousGame();
    CheckAmbiguousTile();
    CheckInvalidMetadata();
    CheckProtectedApp();
    CheckPlan();
    CheckMatrixMissingGame();
    CheckNativeMapping();
    CheckNativeMissingMapping();
    CheckNativePlan();
    CheckNativeProtected();
    CheckNativeCatalog();
    CheckNativeReport();
    CheckSwitch();
    CheckCatalog();
    CheckUserIdPadding();
    CheckForwarderParse();
    CheckReport();
    CheckProtectedFollow();
    std::printf("visibility plan check: %s (%d failures)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
