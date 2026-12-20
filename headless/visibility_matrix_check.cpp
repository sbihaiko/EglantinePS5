// SPDX-License-Identifier: GPL-3.0-or-later
// Host check of the Google Sheet visibility matrix parser and whole-document validator
// (visibility_matrix.h, spec #195, issue #206). No console is needed: every accept and reject
// case runs on the CSV text here.
#include "visibility_matrix.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Eden::VisibilityMatrix;

namespace {

const std::string kHeader =
    "schema_version,revision,game_key,system_or_core,rom_locator,user:alice,user:bob";

std::string Slurp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void ExpectOk(const std::string& csv, const char* what, const Limits& limits = {}) {
    const Result result = Parse(csv, limits);
    if (!result.ok) {
        std::fprintf(stderr, "%s: expected ok, got %s at record %zu: %s\n", what,
                     ErrorName(result.error), result.record, result.detail.c_str());
        assert(result.ok);
    }
}

void ExpectError(const std::string& csv, Error expected, const char* what, const Limits& limits = {}) {
    const Result result = Parse(csv, limits);
    if (result.ok || result.error != expected) {
        std::fprintf(stderr, "%s: expected %s, got %s at record %zu: %s\n", what,
                     ErrorName(expected), ErrorName(result.error), result.record,
                     result.detail.c_str());
        assert(!result.ok && result.error == expected);
    }
    // A rejected document never yields a partial matrix.
    assert(!result.ok);
    assert(result.matrix.users.empty());
    assert(result.matrix.games.empty());
}

std::string Doc(const std::string& header, const std::vector<std::string>& rows,
                const std::string& ending = "\n") {
    std::string csv = header + ending;
    for (const std::string& row : rows)
        csv += row + ending;
    return csv;
}

void CheckBasicAccept() {
    const std::string csv = Doc(kHeader, {
        "1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0",
        "1,1,atari-centipede,atari2600,alias:atari-centipede,0,1",
        "1,1,genesis-mesen,mesen,alias:genesis-mesen,1,1",
    });
    const Result result = Parse(csv);
    assert(result.ok);
    assert(result.error == Error::none);
    assert(result.record == 0);
    assert(result.matrix.revision == 1);
    assert(result.matrix.users.size() == 2);
    assert(result.matrix.users[0].id == "alice");
    assert(result.matrix.users[0].label.empty());
    assert(result.matrix.users[1].id == "bob");
    assert(result.matrix.games.size() == 3);
    assert(result.matrix.games[0].game_key == "atari-centipede");
    assert(result.matrix.games[0].system_or_core == "atari2600");
    assert(result.matrix.games[0].rom_locator == "alias:atari-centipede");
    assert(result.matrix.games[0].visible.size() == 2);
    assert(Visible(result.matrix, "genesis-sonic", "alice") == std::optional<bool>(true));
    assert(Visible(result.matrix, "genesis-sonic", "bob") == std::optional<bool>(false));
    assert(Visible(result.matrix, "atari-centipede", "alice") == std::optional<bool>(false));
    assert(Visible(result.matrix, "atari-centipede", "bob") == std::optional<bool>(true));
    assert(Visible(result.matrix, "genesis-mesen", "alice") == std::optional<bool>(true));
    assert(Visible(result.matrix, "genesis-mesen", "bob") == std::optional<bool>(true));
    assert(Visible(result.matrix, "missing", "alice") == std::nullopt);
    assert(Visible(result.matrix, "genesis-sonic", "carol") == std::nullopt);
}

void CheckUtf8Bom() {
    const std::string plain = Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"});
    const std::string with_bom = "\xEF\xBB\xBF" + plain;
    const Result a = Parse(plain);
    const Result b = Parse(with_bom);
    assert(a.ok && b.ok);
    assert(a.matrix == b.matrix);
    ExpectError("\xEF\xBB\xBF", Error::empty_document, "BOM only is empty");
}

void CheckQuotedFields() {
    // Quoted commas, escaped quotes and an embedded newline in display-name labels, which are
    // labels only; the cells themselves are 1 and 0.
    const std::string header =
        "schema_version,revision,game_key,system_or_core,rom_locator,"
        "\"user:alice (Alice, A)\",\"user:bob (\"\"Bob\"\" B)\",\"user:carol (Carol\nC)\"";
    const std::string csv = Doc(header, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0,1"});
    const Result result = Parse(csv);
    assert(result.ok);
    assert(result.matrix.users.size() == 3);
    assert(result.matrix.users[0].id == "alice");
    assert(result.matrix.users[0].label == "Alice, A");
    assert(result.matrix.users[1].id == "bob");
    assert(result.matrix.users[1].label == "\"Bob\" B");
    assert(result.matrix.users[2].id == "carol");
    assert(result.matrix.users[2].label == "Carol\nC");
    assert(Visible(result.matrix, "genesis-sonic", "carol") == std::optional<bool>(true));

    // Quoted cell values are the same values after CSV decoding.
    const Result quoted = Parse(
        "schema_version,revision,game_key,system_or_core,rom_locator,\"user:alice\"\n"
        "1,1,genesis-sonic,genesis,alias:genesis-sonic,\"1\"\n");
    assert(quoted.ok);
    assert(Visible(quoted.matrix, "genesis-sonic", "alice") == std::optional<bool>(true));
}

void CheckCrlf() {
    const std::string header =
        "schema_version,revision,game_key,system_or_core,rom_locator,\"user:alice (Alice\r\nA)\"";
    const std::string crlf =
        "\xEF\xBB\xBF" + Doc(header, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}, "\r\n");
    const Result result = Parse(crlf);
    assert(result.ok);
    assert(result.matrix.users.size() == 1);
    assert(result.matrix.users[0].id == "alice");
    assert(result.matrix.users[0].label == "Alice\r\nA");
    assert(Visible(result.matrix, "genesis-sonic", "alice") == std::optional<bool>(true));

    const std::string lf = Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"});
    const std::string crlf_plain = Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"}, "\r\n");
    const Result a = Parse(lf);
    const Result b = Parse(crlf_plain);
    assert(a.ok && b.ok);
    assert(a.matrix == b.matrix);
}

void CheckColumnReorder() {
    const std::string standard = Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"});
    // User columns swapped.
    const std::string swapped_users = Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:bob,user:alice",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,0,1"});
    // Metadata columns reordered inside the metadata block, and users swapped.
    const std::string reordered_metadata = Doc(
        "revision,rom_locator,schema_version,game_key,system_or_core,user:bob,user:alice",
        {"1,alias:genesis-sonic,1,genesis-sonic,genesis,0,1"});
    const Result a = Parse(standard);
    const Result b = Parse(swapped_users);
    const Result c = Parse(reordered_metadata);
    assert(a.ok && b.ok && c.ok);
    assert(a.matrix == b.matrix);
    assert(a.matrix == c.matrix);
    assert(Visible(b.matrix, "genesis-sonic", "alice") == std::optional<bool>(true));
    assert(Visible(c.matrix, "genesis-sonic", "bob") == std::optional<bool>(false));
}

void CheckDisplayNameLabelOnly() {
    const std::string before = Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:atari-1 (Atari-1)",
        {"1,7,genesis-sonic,genesis,alias:genesis-sonic,1"});
    const std::string after = Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:atari-1 (Renamed User)",
        {"1,7,genesis-sonic,genesis,alias:genesis-sonic,1"});
    const Result a = Parse(before);
    const Result b = Parse(after);
    assert(a.ok && b.ok);
    assert(a.matrix.users.size() == 1 && b.matrix.users.size() == 1);
    assert(a.matrix.users[0].id == "atari-1");
    assert(b.matrix.users[0].id == "atari-1");
    assert(a.matrix.users[0].label == "Atari-1");
    assert(b.matrix.users[0].label == "Renamed User");
    // The matrix identity ignores the label: a renamed user keeps its matrix.
    assert(a.matrix == b.matrix);
    assert(Visible(b.matrix, "genesis-sonic", "atari-1") == std::optional<bool>(true));
}

void CheckRowShape() {
    // Both a system name and a core name are accepted in system_or_core; every row carries a game
    // key, that field and an alias ROM locator.
    const Result result = Parse(Doc(kHeader, {
        "1,1,g1,atari2600,alias:pitfall,1,1",
        "1,1,g2,genesis_plus_gx,alias:sonic-1,0,1",
        "1,1,g3,mesen-s,alias:smb-3,1,0",
    }));
    assert(result.ok);
    assert(result.matrix.games.size() == 3);
    for (const Game& game : result.matrix.games) {
        assert(!game.game_key.empty());
        assert(!game.system_or_core.empty());
        assert(game.rom_locator.rfind("alias:", 0) == 0);
        assert(game.visible.size() == result.matrix.users.size());
    }
}

void CheckRevisionMechanism() {
    const std::string rev_before =
        Doc(kHeader, {"1,2,genesis-sonic,genesis,alias:genesis-sonic,1,0"});
    const std::string rev_after =
        Doc(kHeader, {"1,3,genesis-sonic,genesis,alias:genesis-sonic,0,1"});
    const Result first = Parse(rev_before);
    assert(first.ok);

    // A new document is applied as one matrix.
    const Activation initial = Activate(rev_before, nullptr);
    assert(initial.ok);
    assert(initial.changed);
    assert(initial.matrix == first.matrix);

    // A higher revision with changed cells activates all of its cells together.
    const Activation raised = Activate(rev_after, &initial.matrix);
    assert(raised.ok);
    assert(raised.changed);
    assert(raised.matrix.revision == 3);
    assert(Visible(raised.matrix, "genesis-sonic", "alice") == std::optional<bool>(false));
    assert(Visible(raised.matrix, "genesis-sonic", "bob") == std::optional<bool>(true));

    // A stale revision is rejected as a whole, even when its cells differ.
    const Activation stale = Activate(rev_before, &raised.matrix);
    assert(!stale.ok);
    assert(stale.error == Error::stale_revision);
    assert(stale.matrix.users.empty());
    assert(stale.matrix.games.empty());

    // The same revision with identical cells is an idempotent poll: no change.
    const Activation same = Activate(rev_after, &raised.matrix);
    assert(same.ok);
    assert(!same.changed);
    assert(same.matrix == raised.matrix);

    // The same revision with changed cells is rejected: multi-cell edits must bump the revision.
    const std::string sneaky = Doc(kHeader, {"1,3,genesis-sonic,genesis,alias:genesis-sonic,1,1"});
    const Activation unrevisioned = Activate(sneaky, &raised.matrix);
    assert(!unrevisioned.ok);
    assert(unrevisioned.error == Error::revision_not_incremented);
    assert(unrevisioned.matrix.users.empty());
    assert(unrevisioned.matrix.games.empty());

    // A label rename alone is not a matrix change: it needs no revision bump and is no-op.
    const std::string renamed = Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:alice (Alice New),user:bob",
        {"1,3,genesis-sonic,genesis,alias:genesis-sonic,0,1"});
    const Activation label_only = Activate(renamed, &raised.matrix);
    assert(label_only.ok);
    assert(!label_only.changed);
    assert(label_only.matrix == raised.matrix);

    // A higher revision with the same cells still advances the generation.
    const std::string rev_four =
        Doc(kHeader, {"1,4,genesis-sonic,genesis,alias:genesis-sonic,0,1"});
    const Activation advanced = Activate(rev_four, &raised.matrix);
    assert(advanced.ok);
    assert(advanced.changed);
    assert(advanced.matrix.revision == 4);

    // A malformed document never activates and returns no matrix.
    const std::string bad =
        Doc(kHeader, {"1,5,genesis-sonic,genesis,alias:genesis-sonic,0,1", "1,5,atari,atari2600,alias:atari,2,1"});
    const Activation rejected = Activate(bad, &advanced.matrix);
    assert(!rejected.ok);
    assert(rejected.error == Error::invalid_cell_value);
    assert(rejected.matrix.users.empty());
    assert(rejected.matrix.games.empty());
}

void CheckAtomicRejection() {
    // A valid first row does not survive a bad later row.
    const std::string bad_cell = Doc(kHeader, {
        "1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0",
        "1,1,atari-centipede,atari2600,alias:atari-centipede,0,1",
        "1,1,genesis-mesen,mesen,alias:genesis-mesen,2,1",
    });
    const Result result = Parse(bad_cell);
    assert(!result.ok);
    assert(result.error == Error::invalid_cell_value);
    assert(result.record == 4);
    assert(result.matrix.users.empty());
    assert(result.matrix.games.empty());

    const std::string duplicate = Doc(kHeader, {
        "1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0",
        "1,1,genesis-sonic,genesis,alias:genesis-sonic-2,0,1",
    });
    const Result dup = Parse(duplicate);
    assert(!dup.ok);
    assert(dup.error == Error::duplicate_game_key);
    assert(dup.record == 3);
    assert(dup.matrix.games.empty());
}

void CheckRejectEmptyAndVersion() {
    ExpectError("", Error::empty_document, "empty");
    ExpectError(kHeader + "\n", Error::empty_document, "header only");
    ExpectError(Doc(kHeader, {"2,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::unsupported_version, "version 2");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0",
                              "2,1,atari-centipede,atari2600,alias:atari-centipede,0,1"}),
                Error::unsupported_version, "mixed version");
    ExpectError(Doc(kHeader, {"v1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::unsupported_version, "non-numeric version");
}

void CheckRejectBlanks() {
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,,0"}),
                Error::blank_cell, "blank user cell");
    ExpectError(Doc(kHeader, {"1,1,,genesis,alias:genesis-sonic,1,0"}),
                Error::blank_cell, "blank game key");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,"}),
                Error::blank_cell, "blank final cell");
    ExpectError(Doc("schema_version,revision,game_key,system_or_core,rom_locator,user:alice,",
                    {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
                Error::blank_cell, "blank header");
    ExpectError(Doc(kHeader, {"1,,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::blank_cell, "blank revision");
    ExpectError(Doc(kHeader, {",1,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::blank_cell, "blank schema version");
}

void CheckRejectDuplicateColumns() {
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:alice,user:alice",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,1"}),
        Error::duplicate_column, "duplicate user column");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:alice (A),user:alice (B)",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,1"}),
        Error::duplicate_column, "duplicate user id with different labels");
    ExpectError(Doc(
        "schema_version,revision,game_key,game_key,system_or_core,rom_locator,user:alice",
        {"1,1,genesis-sonic,genesis-sonic,genesis,alias:genesis-sonic,1"}),
        Error::duplicate_column, "duplicate metadata column");
}

void CheckRejectMalformedRowsAndHeader() {
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
                Error::malformed_row, "too few cells");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0,1"}),
                Error::malformed_row, "too many cells");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0", ""}),
                Error::malformed_row, "blank line");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,notes,user:alice",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,x,1"}),
        Error::malformed_header, "unknown header column");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:alice",
        {"1,1,genesis-sonic,genesis,1"}),
        Error::malformed_header, "missing metadata column");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:alice,rom_locator",
        {"1,1,genesis-sonic,genesis,1,alias:genesis-sonic"}),
        Error::malformed_header, "metadata after user column");
    ExpectError(Doc(
        "user:alice,schema_version,revision,game_key,system_or_core,rom_locator",
        {"1,1,1,genesis-sonic,genesis,alias:genesis-sonic"}),
        Error::malformed_header, "user column before metadata");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
        Error::malformed_header, "user column without id");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:alice(no space)",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
        Error::malformed_header, "malformed user label");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:alice ()",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
        Error::malformed_header, "empty user label");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic"}),
        Error::malformed_header, "no user columns");
    ExpectError(Doc(kHeader, {"1,1,gen\"esis,genesis,alias:genesis-sonic,1,0"}),
                Error::malformed_csv, "quote in unquoted field");
    ExpectError(
        "schema_version,revision,game_key,system_or_core,rom_locator,\"user:alice\"x\n"
        "1,1,genesis-sonic,genesis,alias:genesis-sonic,1\n",
        Error::malformed_csv, "characters after closing quote");
}

void CheckRejectFieldValues() {
    ExpectError(Doc(kHeader, {"1,1,Genesis Sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::invalid_game_key, "invalid game key");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis plus,alias:genesis-sonic,1,0"}),
                Error::invalid_system_or_core, "invalid system or core");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,/data/homebrew/roms/sonic.z64,1,0"}),
                Error::invalid_rom_locator, "console path as locator");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,PPSA99200,1,0"}),
                Error::invalid_rom_locator, "console title id as locator");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:,1,0"}),
                Error::invalid_rom_locator, "empty alias");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:Bad Slug,1,0"}),
                Error::invalid_rom_locator, "invalid alias slug");
    ExpectError(Doc(kHeader, {"1,abc,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::invalid_revision, "non-numeric revision");
    ExpectError(Doc(kHeader, {"1,01,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::invalid_revision, "leading zero revision");
    ExpectError(Doc(kHeader, {"1,0,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::invalid_revision, "zero revision");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0",
                              "1,2,atari-centipede,atari2600,alias:atari-centipede,0,1"}),
                Error::revision_mismatch, "revision differs between rows");
}

void CheckRejectCellValuesAndFormulaErrors() {
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,2,0"}),
                Error::invalid_cell_value, "cell 2");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,true,0"}),
                Error::invalid_cell_value, "cell true");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic, 1,0"}),
                Error::invalid_cell_value, "cell with leading space");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,01,0"}),
                Error::invalid_cell_value, "cell 01");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,#REF!,0"}),
                Error::formula_error, "formula REF error");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,#N/A,0"}),
                Error::formula_error, "formula N/A error");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,=1,0"}),
                Error::formula_error, "formula cell");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,Err:502,0"}),
                Error::formula_error, "formula Err error");
    ExpectError(Doc(kHeader, {"1,1,#REF!,genesis,alias:genesis-sonic,1,0"}),
                Error::formula_error, "formula error in metadata");
}

void CheckRejectHtmlAndTruncated() {
    const std::string html =
        "<!DOCTYPE html>\r\n<html><head><title>Sign in</title></head><body>login</body></html>\r\n";
    ExpectError(html, Error::html_response, "html page");
    ExpectError("\xEF\xBB\xBF<html><body>login</body></html>", Error::html_response,
                "html after BOM");
    ExpectError("  \r\n<HTML><BODY>login</BODY></HTML>\n", Error::html_response,
                "leading whitespace before html");

    const std::string valid = Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"});
    ExpectError(valid.substr(0, valid.size() - 1), Error::truncated, "missing final newline");
    ExpectError(valid.substr(0, valid.size() / 2), Error::truncated, "cut mid document");
    ExpectError(
        "schema_version,revision,game_key,system_or_core,rom_locator,\"user:alice\n",
        Error::truncated, "unterminated quoted field");
    ExpectError(valid.substr(0, valid.size() - 2) + "\r", Error::truncated, "lone final CR");
}

void CheckRejectInvalidUtf8() {
    const std::string header = "schema_version,revision,game_key,system_or_core,rom_locator,user:alice (\xFF)";
    ExpectError(Doc(header, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
                Error::invalid_utf8, "invalid byte");
    const std::string cut = "schema_version,revision,game_key,system_or_core,rom_locator,user:alice (A\xC3";
    ExpectError(Doc(cut, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
                Error::invalid_utf8, "truncated UTF-8 sequence");
}

void CheckLimits() {
    // Default response size limit.
    ExpectError(std::string(kMaxResponseBytes + 1, 'a'), Error::response_too_large,
                "default response size");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0"}),
                Error::response_too_large, "custom response size",
                Limits{.max_response_bytes = 16});

    // Default row limit: kMaxRows game rows accepted, one more rejected.
    {
        std::string header = "schema_version,revision,game_key,system_or_core,rom_locator,user:alice";
        std::string accepted = header + "\n";
        std::string rejected = header + "\n";
        for (std::size_t i = 0; i <= kMaxRows; ++i) {
            const std::string row = "1,1,g" + std::to_string(i) + ",genesis,alias:g" +
                                    std::to_string(i) + ",1\n";
            if (i < kMaxRows) accepted += row;
            rejected += row;
        }
        ExpectOk(accepted, "default row limit boundary");
        ExpectError(rejected, Error::too_many_rows, "default row limit plus one");
    }
    {
        const std::string two_rows = Doc(kHeader, {
            "1,1,genesis-sonic,genesis,alias:genesis-sonic,1,0",
            "1,1,atari-centipede,atari2600,alias:atari-centipede,0,1",
        });
        ExpectOk(two_rows, "custom row limit boundary", Limits{.max_rows = 2});
        ExpectError(two_rows, Error::too_many_rows, "custom row limit exceeded",
                    Limits{.max_rows = 1});
    }

    // Default column limit: 64 columns accepted, 65 rejected.
    {
        std::string header = "schema_version,revision,game_key,system_or_core,rom_locator";
        std::string row = "1,1,genesis-sonic,genesis,alias:genesis-sonic";
        for (std::size_t i = 0; i < kMaxColumns - 5; ++i) {
            header += ",user:u" + std::to_string(i);
            row += ",1";
        }
        ExpectOk(Doc(header, {row}), "default column limit boundary");
        ExpectError(Doc(header + ",user:extra", {row + ",1"}), Error::too_many_columns,
                    "default column limit plus one");
    }
    {
        const std::string one_user = Doc(
            "schema_version,revision,game_key,system_or_core,rom_locator,user:alice",
            {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"});
        ExpectOk(one_user, "custom column limit boundary", Limits{.max_columns = 6});
        ExpectError(one_user, Error::too_many_columns, "custom column limit exceeded",
                    Limits{.max_columns = 5});
    }

    // Default field length limit: 256 bytes accepted, 257 rejected.
    {
        const std::string key(kMaxFieldLength, 'a');
        ExpectOk(Doc(kHeader, {"1,1," + key + ",genesis,alias:g,1,0"}),
                 "default field length boundary");
        ExpectError(Doc(kHeader, {"1,1," + key + "a,genesis,alias:g,1,0"}),
                    Error::field_too_long, "default field length plus one");
    }
    {
        const std::string key(20, 'a');
        ExpectOk(Doc(kHeader, {"1,1," + key + ",genesis,alias:g,1,0"}),
                 "custom field length boundary", Limits{.max_field_length = 20});
        ExpectError(Doc(kHeader, {"1,1," + key + "a,genesis,alias:g,1,0"}),
                    Error::field_too_long, "custom field length exceeded",
                    Limits{.max_field_length = 20});
        // A quoted field over the limit is rejected too.
        ExpectError(Doc(
            "schema_version,revision,game_key,system_or_core,rom_locator,"
            "\"user:alice (A very long display name)\"",
            {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
            Error::field_too_long, "quoted field length", Limits{.max_field_length = 20});
    }
}

void CheckRecordNumbersIgnoreEmbeddedNewlines() {
    const std::string header =
        "schema_version,revision,game_key,system_or_core,rom_locator,\"user:alice (Alice\nA)\"";
    const Result result = Parse(Doc(header, {"1,1,genesis-sonic,genesis,alias:genesis-sonic,2"}));
    assert(!result.ok);
    assert(result.error == Error::invalid_cell_value);
    assert(result.record == 2);
}

void CheckTemplate() {
    const std::filesystem::path path =
        std::filesystem::path(__FILE__).parent_path() / "visibility_matrix_template.csv";
    const std::string text = Slurp(path);
    assert(!text.empty());
    const Result result = Parse(text);
    if (!result.ok) {
        std::fprintf(stderr, "template: %s at record %zu: %s\n", ErrorName(result.error),
                     result.record, result.detail.c_str());
    }
    assert(result.ok);
    assert(result.matrix.revision >= 1);
    assert(!result.matrix.users.empty());
    assert(!result.matrix.games.empty());
    for (const Game& game : result.matrix.games) {
        assert(game.rom_locator.rfind("alias:", 0) == 0);
        assert(game.rom_locator.find('/') == std::string::npos);
        assert(game.rom_locator.find('\\') == std::string::npos);
    }
    // The public template carries game aliases only, and no console paths or title IDs.
    assert(text.find('/') == std::string::npos);
    assert(text.find('\\') == std::string::npos);
    assert(text.find("PPSA") == std::string::npos);
    assert(text.find("/data") == std::string::npos);
}

void CheckSwitch() {
    // The runtime switch is off unless set to a non-zero value, and is read once.
    assert(!SwitchEnabled(nullptr));
    assert(!SwitchEnabled(""));
    assert(!SwitchEnabled("0"));
    assert(SwitchEnabled("1"));
    assert(SwitchEnabled("on"));
    setenv(kSwitch, "1", 1);
    assert(EnabledFromEnv());
    setenv(kSwitch, "0", 1);
    // Read once at start: changing the environment later does not change the gate.
    assert(EnabledFromEnv());
    unsetenv(kSwitch);
}

} // namespace

int main() {
    CheckSwitch();
    CheckBasicAccept();
    CheckUtf8Bom();
    CheckQuotedFields();
    CheckCrlf();
    CheckColumnReorder();
    CheckDisplayNameLabelOnly();
    CheckRowShape();
    CheckRevisionMechanism();
    CheckAtomicRejection();
    CheckRejectEmptyAndVersion();
    CheckRejectBlanks();
    CheckRejectDuplicateColumns();
    CheckRejectMalformedRowsAndHeader();
    CheckRejectFieldValues();
    CheckRejectCellValuesAndFormulaErrors();
    CheckRejectHtmlAndTruncated();
    CheckRejectInvalidUtf8();
    CheckLimits();
    CheckRecordNumbersIgnoreEmbeddedNewlines();
    CheckTemplate();
    assert(std::string(ErrorName(Error::unsupported_version)) == "unsupported_version");
    assert(std::string(ErrorName(Error::revision_not_incremented)) == "revision_not_incremented");
    std::puts("Visibility matrix: CSV parser, whole-document validator, revision and template PASS");
    return 0;
}
