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
    "schema_version,revision,game_key,system_or_core,user:alice,user:bob";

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
        "1,1,genesis-sonic,genesis,1,0",
        "1,1,atari-centipede,atari2600,0,1",
        "1,1,genesis-mesen,mesen,1,1",
    });
    const Result result = Parse(csv);
    assert(result.ok);
    assert(result.error == Error::none);
    assert(result.record == 0);
    assert(result.matrix.sheet_revision == 1);
    assert(result.matrix.users.size() == 2);
    assert(result.matrix.users[0].id == "alice");
    assert(result.matrix.users[0].label.empty());
    assert(result.matrix.users[1].id == "bob");
    assert(result.matrix.games.size() == 3);
    assert(result.matrix.games[0].game_key == "atari-centipede");
    assert(result.matrix.games[0].system_or_core == "atari2600");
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
    const std::string plain = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"});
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
        "schema_version,revision,game_key,system_or_core,"
        "\"user:alice (Alice, A)\",\"user:bob (\"\"Bob\"\" B)\",\"user:carol (Carol\nC)\"";
    const std::string csv = Doc(header, {"1,1,genesis-sonic,genesis,1,0,1"});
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
        "schema_version,revision,game_key,system_or_core,\"user:alice\"\n"
        "1,1,genesis-sonic,genesis,\"1\"\n");
    assert(quoted.ok);
    assert(Visible(quoted.matrix, "genesis-sonic", "alice") == std::optional<bool>(true));
}

void CheckCrlf() {
    const std::string header =
        "schema_version,revision,game_key,system_or_core,\"user:alice (Alice\r\nA)\"";
    const std::string crlf =
        "\xEF\xBB\xBF" + Doc(header, {"1,1,genesis-sonic,genesis,1"}, "\r\n");
    const Result result = Parse(crlf);
    assert(result.ok);
    assert(result.matrix.users.size() == 1);
    assert(result.matrix.users[0].id == "alice");
    assert(result.matrix.users[0].label == "Alice\r\nA");
    assert(Visible(result.matrix, "genesis-sonic", "alice") == std::optional<bool>(true));

    const std::string lf = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"});
    const std::string crlf_plain = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"}, "\r\n");
    const Result a = Parse(lf);
    const Result b = Parse(crlf_plain);
    assert(a.ok && b.ok);
    assert(a.matrix == b.matrix);
}

void CheckColumnReorder() {
    const std::string standard = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"});
    // User columns swapped.
    const std::string swapped_users = Doc(
        "schema_version,revision,game_key,system_or_core,user:bob,user:alice",
        {"1,1,genesis-sonic,genesis,0,1"});
    // Metadata columns reordered inside the metadata block, and users swapped.
    const std::string reordered_metadata = Doc(
        "revision,schema_version,game_key,system_or_core,user:bob,user:alice",
        {"1,1,genesis-sonic,genesis,0,1"});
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
        "schema_version,revision,game_key,system_or_core,user:atari-1 (Atari-1)",
        {"1,7,genesis-sonic,genesis,1"});
    const std::string after = Doc(
        "schema_version,revision,game_key,system_or_core,user:atari-1 (Renamed User)",
        {"1,7,genesis-sonic,genesis,1"});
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
    // key and that field.
    const Result result = Parse(Doc(kHeader, {
        "1,1,g1,atari2600,1,1",
        "1,1,g2,genesis_plus_gx,0,1",
        "1,1,g3,mesen-s,1,0",
    }));
    assert(result.ok);
    assert(result.matrix.games.size() == 3);
    for (const Game& game : result.matrix.games) {
        assert(!game.game_key.empty());
        assert(!game.system_or_core.empty());
        assert(game.visible.size() == result.matrix.users.size());
    }
}

void CheckRevisionMechanism() {
    // The matrix revision comes from the document content (#247). The revision column is
    // informative: the owner edits the sheet by hand and does not raise it.
    const std::string original = Doc(kHeader, {
        "1,3,genesis-sonic,genesis,1,0",
        "1,3,atari-pitfall,atari2600,0,1",
    });
    const Result first = Parse(original);
    assert(first.ok);

    // A new document is applied as one matrix.
    const Activation initial = Activate(original, nullptr);
    assert(initial.ok);
    assert(initial.changed);
    assert(initial.matrix == first.matrix);

    // A changed document with the same revision column is accepted, with a new revision.
    const std::string edited = Doc(kHeader, {
        "1,3,genesis-sonic,genesis,0,1",
        "1,3,atari-pitfall,atari2600,0,1",
    });
    const Activation changed = Activate(edited, &initial.matrix);
    assert(changed.ok);
    assert(changed.error == Error::none);
    assert(changed.changed);
    assert(changed.matrix.revision != initial.matrix.revision);
    assert(changed.matrix.sheet_revision == 3);
    assert(Visible(changed.matrix, "genesis-sonic", "alice") == std::optional<bool>(false));
    assert(Visible(changed.matrix, "genesis-sonic", "bob") == std::optional<bool>(true));

    // An unchanged document is an idempotent poll: no change, the same revision.
    const Activation same = Activate(edited, &changed.matrix);
    assert(same.ok);
    assert(!same.changed);
    assert(same.matrix == changed.matrix);
    assert(same.matrix.revision == changed.matrix.revision);

    // Column order, row order and a user label do not change the revision.
    const std::string reordered = Doc(
        "revision,game_key,schema_version,system_or_core,user:bob,user:alice (Alice New)",
        {"3,atari-pitfall,1,atari2600,1,0", "3,genesis-sonic,1,genesis,1,0"});
    const Activation moved = Activate(reordered, &changed.matrix);
    assert(moved.ok);
    assert(!moved.changed);
    assert(moved.matrix == changed.matrix);
    assert(moved.matrix.revision == changed.matrix.revision);

    // Only the revision column moved: the content is the same, so it is a no-op.
    const std::string bumped = Doc(kHeader, {
        "1,9,genesis-sonic,genesis,0,1",
        "1,9,atari-pitfall,atari2600,0,1",
    });
    const Activation bump_only = Activate(bumped, &changed.matrix);
    assert(bump_only.ok);
    assert(!bump_only.changed);
    assert(bump_only.matrix.revision == changed.matrix.revision);

    // A lower revision column with changed cells is an edit too, and is accepted.
    const Activation lower = Activate(original, &changed.matrix);
    assert(lower.ok);
    assert(lower.changed);
    assert(lower.matrix.revision == initial.matrix.revision);

    // A malformed document never activates and returns no matrix.
    const std::string bad =
        Doc(kHeader, {"1,5,genesis-sonic,genesis,0,1", "1,5,atari,atari2600,2,1"});
    const Activation rejected = Activate(bad, &changed.matrix);
    assert(!rejected.ok);
    assert(rejected.error == Error::invalid_cell_value);
    assert(rejected.matrix.users.empty());
    assert(rejected.matrix.games.empty());
}

void CheckAtomicRejection() {
    // A valid first row does not survive a bad later row.
    const std::string bad_cell = Doc(kHeader, {
        "1,1,genesis-sonic,genesis,1,0",
        "1,1,atari-centipede,atari2600,0,1",
        "1,1,genesis-mesen,mesen,2,1",
    });
    const Result result = Parse(bad_cell);
    assert(!result.ok);
    assert(result.error == Error::invalid_cell_value);
    assert(result.record == 4);
    assert(result.matrix.users.empty());
    assert(result.matrix.games.empty());

    const std::string duplicate = Doc(kHeader, {
        "1,1,genesis-sonic,genesis,1,0",
        "1,1,genesis-sonic,genesis,0,1",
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
    ExpectError(Doc(kHeader, {"2,1,genesis-sonic,genesis,1,0"}),
                Error::unsupported_version, "version 2");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0",
                              "2,1,atari-centipede,atari2600,0,1"}),
                Error::unsupported_version, "mixed version");
    ExpectError(Doc(kHeader, {"v1,1,genesis-sonic,genesis,1,0"}),
                Error::unsupported_version, "non-numeric version");
}

void CheckRejectBlanks() {
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,,0"}),
                Error::blank_cell, "blank user cell");
    ExpectError(Doc(kHeader, {"1,1,,genesis,1,0"}),
                Error::blank_cell, "blank game key");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1,"}),
                Error::blank_cell, "blank final cell");
    ExpectError(Doc("schema_version,revision,game_key,system_or_core,user:alice,",
                    {"1,1,genesis-sonic,genesis,1"}),
                Error::blank_cell, "blank header");
    ExpectError(Doc(kHeader, {"1,,genesis-sonic,genesis,1,0"}),
                Error::blank_cell, "blank revision");
    ExpectError(Doc(kHeader, {",1,genesis-sonic,genesis,1,0"}),
                Error::blank_cell, "blank schema version");
}

void CheckRejectDuplicateColumns() {
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:alice,user:alice",
        {"1,1,genesis-sonic,genesis,1,1"}),
        Error::duplicate_column, "duplicate user column");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:alice (A),user:alice (B)",
        {"1,1,genesis-sonic,genesis,1,1"}),
        Error::duplicate_column, "duplicate user id with different labels");
    ExpectError(Doc(
        "schema_version,revision,game_key,game_key,system_or_core,user:alice",
        {"1,1,genesis-sonic,genesis-sonic,genesis,1"}),
        Error::duplicate_column, "duplicate metadata column");
}

void CheckRejectMalformedRowsAndHeader() {
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1"}),
                Error::malformed_row, "too few cells");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0,1"}),
                Error::malformed_row, "too many cells");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0", ""}),
                Error::malformed_row, "blank line");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,notes,user:alice",
        {"1,1,genesis-sonic,genesis,x,1"}),
        Error::malformed_header, "unknown header column");
    ExpectError(Doc(
        "schema_version,revision,game_key,user:alice",
        {"1,1,genesis-sonic,1"}),
        Error::malformed_header, "missing metadata column");
    ExpectError(Doc(
        "schema_version,revision,game_key,user:alice,system_or_core",
        {"1,1,genesis-sonic,1,genesis"}),
        Error::malformed_header, "metadata after user column");
    // The rom_locator column was removed: it only repeated game_key.
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,rom_locator,user:alice",
        {"1,1,genesis-sonic,genesis,alias:genesis-sonic,1"}),
        Error::malformed_header, "removed rom_locator column");
    ExpectError(Doc(
        "schema_version,revision,game_key,rom_locator,system_or_core,user:alice",
        {"1,1,genesis-sonic,alias:genesis-sonic,genesis,1"}),
        Error::malformed_header, "removed rom_locator column inside the metadata block");
    ExpectError(Doc(
        "user:alice,schema_version,revision,game_key,system_or_core",
        {"1,1,1,genesis-sonic,genesis"}),
        Error::malformed_header, "user column before metadata");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:",
        {"1,1,genesis-sonic,genesis,1"}),
        Error::malformed_header, "user column without id");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:alice(no space)",
        {"1,1,genesis-sonic,genesis,1"}),
        Error::malformed_header, "malformed user label");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core,user:alice ()",
        {"1,1,genesis-sonic,genesis,1"}),
        Error::malformed_header, "empty user label");
    ExpectError(Doc(
        "schema_version,revision,game_key,system_or_core",
        {"1,1,genesis-sonic,genesis"}),
        Error::malformed_header, "no user columns");
    ExpectError(Doc(kHeader, {"1,1,gen\"esis,genesis,1,0"}),
                Error::malformed_csv, "quote in unquoted field");
    ExpectError(
        "schema_version,revision,game_key,system_or_core,\"user:alice\"x\n"
        "1,1,genesis-sonic,genesis,1\n",
        Error::malformed_csv, "characters after closing quote");
}

void CheckRejectFieldValues() {
    ExpectError(Doc(kHeader, {"1,1,Genesis Sonic,genesis,1,0"}),
                Error::invalid_game_key, "invalid game key");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis plus,1,0"}),
                Error::invalid_system_or_core, "invalid system or core");
    ExpectError(Doc(kHeader, {"1,1,/data/homebrew/roms/sonic.z64,genesis,1,0"}),
                Error::invalid_game_key, "console path as game key");
    ExpectError(Doc(kHeader, {"1,1,PPSA99200,genesis,1,0"}),
                Error::invalid_game_key, "console title id as game key");
    ExpectError(Doc(kHeader, {"1,abc,genesis-sonic,genesis,1,0"}),
                Error::invalid_revision, "non-numeric revision");
    ExpectError(Doc(kHeader, {"1,01,genesis-sonic,genesis,1,0"}),
                Error::invalid_revision, "leading zero revision");
    ExpectError(Doc(kHeader, {"1,0,genesis-sonic,genesis,1,0"}),
                Error::invalid_revision, "zero revision");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0",
                              "1,2,atari-centipede,atari2600,0,1"}),
                Error::revision_mismatch, "revision differs between rows");
}

void CheckRejectCellValuesAndFormulaErrors() {
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,2,0"}),
                Error::invalid_cell_value, "cell 2");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,true,0"}),
                Error::invalid_cell_value, "cell true");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis, 1,0"}),
                Error::invalid_cell_value, "cell with leading space");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,01,0"}),
                Error::invalid_cell_value, "cell 01");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,#REF!,0"}),
                Error::formula_error, "formula REF error");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,#N/A,0"}),
                Error::formula_error, "formula N/A error");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,=1,0"}),
                Error::formula_error, "formula cell");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,Err:502,0"}),
                Error::formula_error, "formula Err error");
    ExpectError(Doc(kHeader, {"1,1,#REF!,genesis,1,0"}),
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

    // An unclosed quoted field is a cut response. A short last row is a malformed row. A
    // missing final terminator alone is not a cut: see CheckNoFinalTerminator.
    const std::string valid = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"});
    ExpectError(valid.substr(0, valid.size() - 3), Error::malformed_row, "cut mid last row");
    ExpectError(
        "schema_version,revision,game_key,system_or_core,\"user:alice\n",
        Error::truncated, "unterminated quoted field");
    ExpectError(valid + "1,1,atari-pitfall,atari2600,\"1", Error::truncated,
                "unterminated quoted field in the last row");
    ExpectError(valid.substr(0, valid.size() - 1) + "\r", Error::malformed_csv, "lone final CR");
}

// Issue #232: Google Sheets exports CSV with no final line break.
void CheckNoFinalTerminator() {
    const std::string lf = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0",
                                         "1,1,atari-pitfall,atari2600,0,1"});
    const std::string bare = lf.substr(0, lf.size() - 1);
    assert(bare.back() == '1');
    const Result a = Parse(lf);
    const Result b = Parse(bare);
    if (!b.ok)
        std::fprintf(stderr, "no final terminator: %s at record %zu: %s\n", ErrorName(b.error),
                     b.record, b.detail.c_str());
    assert(a.ok && b.ok);
    assert(a.matrix == b.matrix);
    assert(Visible(b.matrix, "atari-pitfall", "bob") == std::optional<bool>(true));

    // CRLF records with no final CRLF.
    const std::string crlf = Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"}, "\r\n");
    const Result c = Parse(crlf.substr(0, crlf.size() - 2));
    assert(c.ok);
    assert(c.matrix == Parse(crlf).matrix);

    // A quoted last field closed at the end of the text.
    const Result d = Parse(kHeader + "\n1,1,genesis-sonic,genesis,1,\"0\"");
    assert(d.ok);
    assert(Visible(d.matrix, "genesis-sonic", "bob") == std::optional<bool>(false));

    // A short last row with no terminator is still a malformed row.
    ExpectError(kHeader + "\n1,1,genesis-sonic,genesis,1", Error::malformed_row,
                "short last row with no terminator");
    // A header with no terminator and no rows has no game rows.
    ExpectError(kHeader, Error::empty_document, "header only with no terminator");
}

// Issue #245: the console names a user table tbl_iconinfo_<10-digit ID>, with leading zeros. A
// decimal user ID shorter than 10 digits maps to the zero-padded form; any other ID keeps its value.
void CheckUserIdPadding() {
    const Result nine = Parse(Doc("schema_version,revision,game_key,system_or_core,Name | 278477928",
                                  {"1,1,genesis-sonic,genesis,1"}));
    assert(nine.ok);
    assert(nine.matrix.users[0].id == "0278477928");
    assert(Visible(nine.matrix, "genesis-sonic", "278477928") == std::optional<bool>(true));
    assert(Visible(nine.matrix, "genesis-sonic", "0278477928") == std::optional<bool>(true));

    const Result ten = Parse(Doc("schema_version,revision,game_key,system_or_core,Name | 0278477928",
                                 {"1,1,genesis-sonic,genesis,1"}));
    assert(ten.ok);
    assert(ten.matrix.users[0].id == "0278477928");
    assert(ten.matrix == nine.matrix);

    const Result prefixed = Parse(Doc("schema_version,revision,game_key,system_or_core,user:278477928",
                                      {"1,1,genesis-sonic,genesis,1"}));
    assert(prefixed.ok);
    assert(prefixed.matrix.users[0].id == "0278477928");

    const Result word = Parse(Doc("schema_version,revision,game_key,system_or_core,Name | atari-1",
                                  {"1,1,genesis-sonic,genesis,1"}));
    assert(word.ok);
    assert(word.matrix.users[0].id == "atari-1");
    const Result mixed = Parse(Doc("schema_version,revision,game_key,system_or_core,Name | 27847a",
                                   {"1,1,genesis-sonic,genesis,1"}));
    assert(mixed.ok);
    assert(mixed.matrix.users[0].id == "27847a");
    const Result long_id = Parse(Doc("schema_version,revision,game_key,system_or_core,Name | 12345678901",
                                     {"1,1,genesis-sonic,genesis,1"}));
    assert(long_id.ok);
    assert(long_id.matrix.users[0].id == "12345678901");

    // The 9-digit and the 10-digit form name the same user, so both columns are duplicates.
    ExpectError(Doc("schema_version,revision,game_key,system_or_core,A | 278477928,B | 0278477928",
                    {"1,1,genesis-sonic,genesis,1,0"}),
                Error::duplicate_column, "9-digit and 10-digit forms of one user id");
}

// Issue #231: a user column may be "<display name> | <local user ID>".
void CheckPipeUserHeader() {
    const Result pipe = Parse(Doc(
        "schema_version,revision,game_key,system_or_core,Atari-1 | 278477916,User B|278477928",
        {"1,1,genesis-sonic,genesis,1,0"}));
    if (!pipe.ok)
        std::fprintf(stderr, "pipe header: %s at record %zu: %s\n", ErrorName(pipe.error),
                     pipe.record, pipe.detail.c_str());
    assert(pipe.ok);
    assert(pipe.matrix.users.size() == 2);
    assert(pipe.matrix.users[0].id == "0278477916");
    assert(pipe.matrix.users[0].label == "Atari-1");
    assert(pipe.matrix.users[1].id == "0278477928");
    assert(pipe.matrix.users[1].label == "User B");
    assert(Visible(pipe.matrix, "genesis-sonic", "278477916") == std::optional<bool>(true));
    assert(Visible(pipe.matrix, "genesis-sonic", "278477928") == std::optional<bool>(false));

    // The ID is after the last "|"; the label may itself carry a "|".
    const Result last_pipe = Parse(Doc(
        "schema_version,revision,game_key,system_or_core,A | B | 278477916",
        {"1,1,genesis-sonic,genesis,1"}));
    assert(last_pipe.ok);
    assert(last_pipe.matrix.users[0].id == "0278477916");
    assert(last_pipe.matrix.users[0].label == "A | B");

    // Both header forms in one document, and the same matrix as the user: form.
    const Result mixed = Parse(Doc(
        "schema_version,revision,game_key,system_or_core,Atari-1 | 278477916,user:278477928 (User B)",
        {"1,1,genesis-sonic,genesis,1,0"}));
    assert(mixed.ok);
    assert(mixed.matrix == pipe.matrix);
    const Result legacy = Parse(Doc(
        "schema_version,revision,game_key,system_or_core,user:278477928,user:278477916",
        {"1,1,genesis-sonic,genesis,0,1"}));
    assert(legacy.ok);
    assert(legacy.matrix == pipe.matrix);

    // A label-only change keeps the same matrix and is an idempotent poll.
    const Result renamed = Parse(Doc(
        "schema_version,revision,game_key,system_or_core,Renamed | 278477916,Other  |  278477928",
        {"1,1,genesis-sonic,genesis,1,0"}));
    assert(renamed.ok);
    assert(renamed.matrix.users[0].label == "Renamed");
    assert(renamed.matrix.users[1].label == "Other");
    assert(renamed.matrix == pipe.matrix);
    const Activation poll = Activate(Doc(
        "schema_version,revision,game_key,system_or_core,Renamed | 278477916,Other | 278477928",
        {"1,1,genesis-sonic,genesis,1,0"}), &pipe.matrix);
    assert(poll.ok && !poll.changed);

    // A duplicate ID across either form is a duplicate column.
    ExpectError(Doc("schema_version,revision,game_key,system_or_core,A | 278477916,B | 278477916",
                    {"1,1,genesis-sonic,genesis,1,0"}),
                Error::duplicate_column, "duplicate pipe user id");
    ExpectError(Doc("schema_version,revision,game_key,system_or_core,A | 278477916,user:278477916 (B)",
                    {"1,1,genesis-sonic,genesis,1,0"}),
                Error::duplicate_column, "duplicate user id across header forms");

    // Malformed pipe headers.
    const char* const bad[] = {
        "Atari-1 |",           // empty ID
        "Atari-1 |   ",        // blank ID
        "| 278477916",         // empty label
        "   | 278477916",      // blank label
        "|",                   // both empty
        "Atari-1 | 2784 77916",  // space inside the ID
        "Atari-1 | 278477916!",  // character outside [A-Za-z0-9._-]
        "Atari-1 | user/1",      // slash in the ID
    };
    for (const char* cell : bad) {
        ExpectError(Doc(std::string("schema_version,revision,game_key,system_or_core,") + cell,
                        {"1,1,genesis-sonic,genesis,1"}),
                    Error::malformed_header, cell);
    }
    // A cell with no "user:" prefix and no "|" stays an unknown header column.
    const Result unknown = Parse(Doc("schema_version,revision,game_key,system_or_core,Atari-1 278477916",
                                     {"1,1,genesis-sonic,genesis,1"}));
    assert(!unknown.ok);
    assert(unknown.error == Error::malformed_header);
    assert(unknown.detail == "unknown header column");
}

// A fixture shaped like the owner's real export: metadata in a custom order, "label | ID" user
// columns, and no final line break. Labels here are made up.
void CheckRealisticExport() {
    const std::string csv =
        "game_key,system_or_core,revision,schema_version,Atari-1 | 278477916,User A | 278477928,"
        "User B | 278477940,User C | 278477952\r\n"
        "stray,ps5,1,1,0,1,1,0\r\n"
        "atari-pitfall,atari2600,1,1,1,0,0,0\r\n"
        "genesis-sonic-1,genesis,1,1,0,1,0,1\r\n"
        "nes-zelda,nes,1,1,1,1,1,1";
    const Result result = Parse(csv);
    if (!result.ok)
        std::fprintf(stderr, "realistic export: %s at record %zu: %s\n", ErrorName(result.error),
                     result.record, result.detail.c_str());
    assert(result.ok);
    assert(result.matrix.sheet_revision == 1);
    assert(result.matrix.users.size() == 4);
    assert(result.matrix.users[0].id == "0278477916");
    assert(result.matrix.users[0].label == "Atari-1");
    assert(result.matrix.games.size() == 4);
    assert(result.matrix.games[0].game_key == "atari-pitfall");
    assert(Visible(result.matrix, "stray", "278477916") == std::optional<bool>(false));
    assert(Visible(result.matrix, "stray", "278477928") == std::optional<bool>(true));
    assert(Visible(result.matrix, "stray", "278477940") == std::optional<bool>(true));
    assert(Visible(result.matrix, "stray", "278477952") == std::optional<bool>(false));
    assert(Visible(result.matrix, "nes-zelda", "278477952") == std::optional<bool>(true));
    assert(Visible(result.matrix, "genesis-sonic-1", "278477940") == std::optional<bool>(false));
    // LF form, same matrix.
    const Result lf = Parse(
        "game_key,system_or_core,revision,schema_version,Atari-1 | 278477916,User A | 278477928,"
        "User B | 278477940,User C | 278477952\n"
        "stray,ps5,1,1,0,1,1,0\n"
        "atari-pitfall,atari2600,1,1,1,0,0,0\n"
        "genesis-sonic-1,genesis,1,1,0,1,0,1\n"
        "nes-zelda,nes,1,1,1,1,1,1");
    assert(lf.ok);
    assert(lf.matrix == result.matrix);
}

void CheckRejectInvalidUtf8() {
    const std::string header = "schema_version,revision,game_key,system_or_core,user:alice (\xFF)";
    ExpectError(Doc(header, {"1,1,genesis-sonic,genesis,1"}),
                Error::invalid_utf8, "invalid byte");
    const std::string cut = "schema_version,revision,game_key,system_or_core,user:alice (A\xC3";
    ExpectError(Doc(cut, {"1,1,genesis-sonic,genesis,1"}),
                Error::invalid_utf8, "truncated UTF-8 sequence");
}

void CheckLimits() {
    // Default response size limit.
    ExpectError(std::string(kMaxResponseBytes + 1, 'a'), Error::response_too_large,
                "default response size");
    ExpectError(Doc(kHeader, {"1,1,genesis-sonic,genesis,1,0"}),
                Error::response_too_large, "custom response size",
                Limits{.max_response_bytes = 16});

    // Default row limit: kMaxRows game rows accepted, one more rejected.
    {
        std::string header = "schema_version,revision,game_key,system_or_core,user:alice";
        std::string accepted = header + "\n";
        std::string rejected = header + "\n";
        for (std::size_t i = 0; i <= kMaxRows; ++i) {
            const std::string row = "1,1,g" + std::to_string(i) + ",genesis,1\n";
            if (i < kMaxRows) accepted += row;
            rejected += row;
        }
        ExpectOk(accepted, "default row limit boundary");
        ExpectError(rejected, Error::too_many_rows, "default row limit plus one");
    }
    {
        const std::string two_rows = Doc(kHeader, {
            "1,1,genesis-sonic,genesis,1,0",
            "1,1,atari-centipede,atari2600,0,1",
        });
        ExpectOk(two_rows, "custom row limit boundary", Limits{.max_rows = 2});
        ExpectError(two_rows, Error::too_many_rows, "custom row limit exceeded",
                    Limits{.max_rows = 1});
    }

    // Default column limit: 64 columns accepted, 65 rejected.
    {
        std::string header = "schema_version,revision,game_key,system_or_core";
        std::string row = "1,1,genesis-sonic,genesis";
        for (std::size_t i = 0; i < kMaxColumns - 4; ++i) {
            header += ",user:u" + std::to_string(i);
            row += ",1";
        }
        ExpectOk(Doc(header, {row}), "default column limit boundary");
        ExpectError(Doc(header + ",user:extra", {row + ",1"}), Error::too_many_columns,
                    "default column limit plus one");
    }
    {
        const std::string one_user = Doc(
            "schema_version,revision,game_key,system_or_core,user:alice",
            {"1,1,genesis-sonic,genesis,1"});
        ExpectOk(one_user, "custom column limit boundary", Limits{.max_columns = 5});
        ExpectError(one_user, Error::too_many_columns, "custom column limit exceeded",
                    Limits{.max_columns = 4});
    }

    // Default field length limit: 256 bytes accepted, 257 rejected.
    {
        const std::string key(kMaxFieldLength, 'a');
        ExpectOk(Doc(kHeader, {"1,1," + key + ",genesis,1,0"}),
                 "default field length boundary");
        ExpectError(Doc(kHeader, {"1,1," + key + "a,genesis,1,0"}),
                    Error::field_too_long, "default field length plus one");
    }
    {
        const std::string key(20, 'a');
        ExpectOk(Doc(kHeader, {"1,1," + key + ",genesis,1,0"}),
                 "custom field length boundary", Limits{.max_field_length = 20});
        ExpectError(Doc(kHeader, {"1,1," + key + "a,genesis,1,0"}),
                    Error::field_too_long, "custom field length exceeded",
                    Limits{.max_field_length = 20});
        // A quoted field over the limit is rejected too.
        ExpectError(Doc(
            "schema_version,revision,game_key,system_or_core,"
            "\"user:alice (A very long display name)\"",
            {"1,1,genesis-sonic,genesis,1"}),
            Error::field_too_long, "quoted field length", Limits{.max_field_length = 20});
    }
}

void CheckRecordNumbersIgnoreEmbeddedNewlines() {
    const std::string header =
        "schema_version,revision,game_key,system_or_core,\"user:alice (Alice\nA)\"";
    const Result result = Parse(Doc(header, {"1,1,genesis-sonic,genesis,2"}));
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
    // The header has exactly the four metadata columns, and no rom_locator column.
    assert(text.find("rom_locator") == std::string::npos);
    assert(text.find("alias:") == std::string::npos);
    // The public template carries game keys only, and no console paths or title IDs.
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
    CheckNoFinalTerminator();
    CheckPipeUserHeader();
    CheckUserIdPadding();
    CheckRealisticExport();
    assert(std::string(ErrorName(Error::unsupported_version)) == "unsupported_version");
    assert(std::string(ErrorName(Error::revision_not_incremented)) == "revision_not_incremented");
    std::puts("Visibility matrix: CSV parser, whole-document validator, revision and template PASS");
    return 0;
}
