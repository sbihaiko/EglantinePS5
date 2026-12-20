// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the game-to-tile resolver and the protection policy (visibility_plan.h, spec #195,
// issue #207). No console is needed: every case runs on the fixtures here.
#include "visibility_plan.h"
#include "visibility_matrix.h"

#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Eden::VisibilityPlan;
namespace VM = Eden::VisibilityMatrix;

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

void CheckMatrixMissingGame() {
    const Mapping mapping = Resolve({Tile("PPSA99209", "/mnt/usb0/eden/roms/Absent.nsp")},
                                    {Game("absent-game", "/mnt/usb0/eden/roms/Absent.nsp")}, kRoots);
    const std::vector<UserPlan> plans = Plan(mapping, Fixture(), {"bob"});
    const UserPlan* bob = FindUser(plans, "bob");
    Expect(bob && FindRow(*bob, "PPSA99209")->action == Action::untouched,
           "a mapped game missing from the matrix stays untouched");
}

} // namespace

int main() {
    CheckRomIdentity();
    CheckOneToOne();
    CheckTitleIdReuse();
    CheckAmbiguousGame();
    CheckAmbiguousTile();
    CheckInvalidMetadata();
    CheckProtectedApp();
    CheckPlan();
    CheckMatrixMissingGame();
    std::printf("visibility plan check: %s (%d failures)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
