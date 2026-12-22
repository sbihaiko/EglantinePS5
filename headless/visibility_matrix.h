// SPDX-License-Identifier: GPL-3.0-or-later
// The Google Sheet visibility matrix contract (spec #195, issue #206): the CSV parser and the
// whole-document validator. The sheet has users as columns and games as rows, and the cells say
// whether each user sees each game. The owner edits the public sheet by hand; one valid export
// becomes one Matrix that the payload activates atomically. An invalid export yields no matrix.
//
// The contract is documented in docs/VISIBILITY-MATRIX.md. The runtime behaviour stays off until
// EDEN_VISIBILITY_MATRIX is set to a non-zero value; the payload reads it once at start.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Eden::VisibilityMatrix {

// Schema version accepted in the schema_version column. Any other value rejects the document.
inline constexpr int kSchemaVersion = 1;

// Runtime switch: unset, empty or "0" is off. Read once at start.
inline constexpr const char* kSwitch = "EDEN_VISIBILITY_MATRIX";

// Limits of one CSV export. The defaults are the contract; a caller may pass a smaller Limits.
inline constexpr std::size_t kMaxResponseBytes = 256 * 1024;
inline constexpr std::size_t kMaxRows = 2000;       // game rows, without the header
inline constexpr std::size_t kMaxColumns = 64;      // all columns, metadata and users together
inline constexpr std::size_t kMaxFieldLength = 256; // bytes of one decoded CSV field

inline constexpr const char* kSchemaColumn = "schema_version";
inline constexpr const char* kRevisionColumn = "revision";
inline constexpr const char* kGameKeyColumn = "game_key";
inline constexpr const char* kSystemColumn = "system_or_core";
inline constexpr const char* kUserColumnPrefix = "user:";
inline constexpr char kUserIdSeparator = '|';

// The console names the icon table of a user tbl_iconinfo_<10 decimal digits>, with leading zeros
// (issue #245). A user ID made only of decimal digits and shorter than 10 digits maps to the
// zero-padded 10-digit form, so "278477928" and "0278477928" name the same user. Any other ID keeps
// its value. The matrix, the catalog and the plan read every user ID through this one rule.
inline constexpr std::size_t kUserIdDigits = 10;

inline std::string CanonicalUserId(std::string_view id) {
    if (id.empty() || id.size() >= kUserIdDigits) return std::string{id};
    for (char c : id)
        if (c < '0' || c > '9') return std::string{id};
    return std::string(kUserIdDigits - id.size(), '0') + std::string{id};
}

struct Limits {
    std::size_t max_response_bytes = kMaxResponseBytes;
    std::size_t max_rows = kMaxRows;
    std::size_t max_columns = kMaxColumns;
    std::size_t max_field_length = kMaxFieldLength;
};

struct User {
    std::string id;    // local user ID from a user:<id> or "<label> | <id>" column
    std::string label; // display name, a label only and not part of the matrix identity
};

struct Game {
    std::string game_key;       // stable game key
    std::string system_or_core; // system or core name
    std::vector<std::uint8_t> visible; // 1 or 0, aligned with Matrix::users
};

struct Matrix {
    // The matrix revision, derived from the content (#247): ContentRevision() of the identity
    // below. Equal identity gives an equal revision; any identity change gives a new one.
    std::uint64_t revision = 0;
    // The sheet's own `revision` column. It is validated and kept, but it is informative only.
    std::uint64_t sheet_revision = 0;
    std::vector<User> users; // sorted by id
    std::vector<Game> games; // sorted by game_key

    // Matrix identity: the user IDs, the game rows and every cell. Display-name labels and the
    // revision column are not part of it, so a renamed user keeps the same matrix. Column order
    // and row order are canonicalised, so a column reorder produces the same matrix.
    bool operator==(const Matrix& other) const {
        if (users.size() != other.users.size() || games.size() != other.games.size()) return false;
        for (std::size_t i = 0; i < users.size(); ++i)
            if (users[i].id != other.users[i].id) return false;
        for (std::size_t i = 0; i < games.size(); ++i) {
            const Game& a = games[i];
            const Game& b = other.games[i];
            if (a.game_key != b.game_key || a.system_or_core != b.system_or_core ||
                a.visible != b.visible)
                return false;
        }
        return true;
    }
    bool operator!=(const Matrix& other) const { return !(*this == other); }
};

// The content revision: 64-bit FNV-1a over the canonical identity (user IDs in order, then each
// game key, system and cell row). Keys and IDs never hold a NUL byte, so NUL separates fields.
// Zero is kept for "no matrix", so a zero hash becomes 1.
inline std::uint64_t ContentRevision(const Matrix& matrix) {
    std::uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](std::string_view bytes) {
        for (const char c : bytes) {
            hash ^= static_cast<unsigned char>(c);
            hash *= 1099511628211ull;
        }
        hash *= 1099511628211ull; // the NUL separator: XOR with 0, then multiply
    };
    mix("users");
    for (const User& user : matrix.users) mix(user.id);
    mix("games");
    for (const Game& game : matrix.games) {
        mix(game.game_key);
        mix(game.system_or_core);
        std::string cells;
        for (const std::uint8_t cell : game.visible) cells.push_back(cell ? '1' : '0');
        mix(cells);
    }
    return hash == 0 ? 1 : hash;
}

enum class Error {
    none,
    empty_document,
    response_too_large,
    truncated,
    invalid_utf8,
    html_response,
    malformed_csv,
    malformed_header,
    too_many_columns,
    too_many_rows,
    field_too_long,
    duplicate_column,
    unsupported_version,
    malformed_row,
    blank_cell,
    formula_error,
    invalid_revision,
    revision_mismatch,
    invalid_game_key,
    duplicate_game_key,
    invalid_system_or_core,
    invalid_cell_value,
    stale_revision,
    revision_not_incremented,
};

// Stable error name for logs and the status record.
inline const char* ErrorName(Error error) {
    switch (error) {
    case Error::none: return "none";
    case Error::empty_document: return "empty_document";
    case Error::response_too_large: return "response_too_large";
    case Error::truncated: return "truncated";
    case Error::invalid_utf8: return "invalid_utf8";
    case Error::html_response: return "html_response";
    case Error::malformed_csv: return "malformed_csv";
    case Error::malformed_header: return "malformed_header";
    case Error::too_many_columns: return "too_many_columns";
    case Error::too_many_rows: return "too_many_rows";
    case Error::field_too_long: return "field_too_long";
    case Error::duplicate_column: return "duplicate_column";
    case Error::unsupported_version: return "unsupported_version";
    case Error::malformed_row: return "malformed_row";
    case Error::blank_cell: return "blank_cell";
    case Error::formula_error: return "formula_error";
    case Error::invalid_revision: return "invalid_revision";
    case Error::revision_mismatch: return "revision_mismatch";
    case Error::invalid_game_key: return "invalid_game_key";
    case Error::duplicate_game_key: return "duplicate_game_key";
    case Error::invalid_system_or_core: return "invalid_system_or_core";
    case Error::invalid_cell_value: return "invalid_cell_value";
    case Error::stale_revision: return "stale_revision";
    case Error::revision_not_incremented: return "revision_not_incremented";
    }
    return "unknown";
}

struct Result {
    bool ok = false;
    Matrix matrix;
    Error error = Error::none;
    std::size_t record = 0; // 1-based CSV record: the header is record 1
    std::string detail;
};

// The result of applying one export over the active matrix (nullptr when none is active).
struct Activation {
    bool ok = false;
    bool changed = false;
    Matrix matrix;
    Error error = Error::none;
    std::size_t record = 0;
    std::string detail;
};

namespace detail {

inline bool IsIdChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-';
}

inline bool IsKeyChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

// Lower-case token: [a-z0-9][a-z0-9._-]*. Used for a game key and a system or core.
inline bool ValidKey(std::string_view value) {
    if (value.empty()) return false;
    const char first = value.front();
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) return false;
    for (char c : value)
        if (!IsKeyChar(c)) return false;
    return true;
}

// A formula cell or a Google Sheets formula error. Cells must be the literal 1 or 0.
inline bool IsFormula(std::string_view cell) {
    if (cell.empty()) return false;
    if (cell.front() == '#' || cell.front() == '=') return true;
    return cell.size() >= 4 && cell.substr(0, 4) == "Err:";
}

inline bool ValidUtf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto lead = static_cast<unsigned char>(text[i]);
        if (lead < 0x80) {
            ++i;
            continue;
        }
        std::size_t extra = 0;
        std::uint32_t code = 0;
        if ((lead & 0xE0) == 0xC0) {
            extra = 1;
            code = lead & 0x1F;
            if (code < 2) return false;
        } else if ((lead & 0xF0) == 0xE0) {
            extra = 2;
            code = lead & 0x0F;
        } else if ((lead & 0xF8) == 0xF0) {
            extra = 3;
            code = lead & 0x07;
        } else {
            return false;
        }
        if (i + extra >= text.size()) return false;
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) return false;
            code = (code << 6) | (next & 0x3F);
        }
        if (extra == 1 && code < 0x80) return false;
        if (extra == 2 && code < 0x800) return false;
        if (extra == 3 && code < 0x10000) return false;
        if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return false;
        i += extra + 1;
    }
    return true;
}

inline bool ParseRevision(std::string_view text, std::uint64_t& revision) {
    if (text.empty() || text.front() < '1' || text.front() > '9') return false;
    std::uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) return false;
        value = value * 10 + digit;
    }
    revision = value;
    return true;
}

// user:<local-user-id> with an optional display-name label in parentheses:
//   user:atari-1              -> id "atari-1", empty label
//   user:atari-1 (Atari 1)    -> id "atari-1", label "Atari 1"
// The label is ignored for identity; the local user ID is the key.
inline bool ParseUserHeader(std::string_view cell, std::string& id, std::string& label) {
    const std::string_view prefix(kUserColumnPrefix);
    if (cell.size() <= prefix.size() || cell.substr(0, prefix.size()) != prefix) return false;
    std::size_t pos = prefix.size();
    const std::size_t start = pos;
    while (pos < cell.size() && IsIdChar(cell[pos])) ++pos;
    if (pos == start) return false;
    id.assign(cell.substr(start, pos - start));
    label.clear();
    if (pos == cell.size()) return true;
    if (pos + 2 >= cell.size() || cell[pos] != ' ' || cell[pos + 1] != '(' || cell.back() != ')')
        return false;
    // pos + 3 <= size: an open and close parenthesis with at least one byte inside.
    if (cell.size() <= pos + 3) return false;
    const std::string_view inner = cell.substr(pos + 2, cell.size() - (pos + 2) - 1);
    const std::size_t first = inner.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return false;
    const std::size_t last = inner.find_last_not_of(" \t\r\n");
    label.assign(inner.substr(first, last - first + 1));
    return true;
}

inline std::string_view Trim(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

// "<display name> | <local user ID>" (issue #231), the form of the owner's sheet:
//   Atari-1 | 278477916       -> id "278477916", label "Atari-1" (Parse pads it to "0278477916")
// The ID is after the last "|". Spaces around "|" are ignored. Both parts must be non-empty.
inline bool ParsePipeUserHeader(std::string_view cell, std::string& id, std::string& label) {
    const std::size_t bar = cell.rfind(kUserIdSeparator);
    if (bar == std::string_view::npos) return false;
    const std::string_view id_part = Trim(cell.substr(bar + 1));
    const std::string_view label_part = Trim(cell.substr(0, bar));
    if (id_part.empty() || label_part.empty()) return false;
    for (char c : id_part)
        if (!IsIdChar(c)) return false;
    id.assign(id_part);
    label.assign(label_part);
    return true;
}

struct CsvFailure {
    Error error = Error::none;
    std::size_t record = 0;
    std::string detail;
};

// RFC 4180-style records: quoted commas, doubled quotes, embedded newlines inside quotes, CRLF
// or LF record ends. Length and column limits are checked as fields are read.
inline CsvFailure ParseRecords(std::string_view text, const Limits& limits,
                               std::vector<std::vector<std::string>>& records) {
    std::size_t pos = 0;
    std::size_t record_no = 1;
    while (pos < text.size()) {
        std::vector<std::string> record;
        for (;;) {
            std::string field;
            if (pos < text.size() && text[pos] == '"') {
                ++pos;
                bool closed = false;
                while (pos < text.size()) {
                    const char c = text[pos];
                    if (c == '"') {
                        if (pos + 1 < text.size() && text[pos + 1] == '"') {
                            if (field.size() >= limits.max_field_length)
                                return {Error::field_too_long, record_no, "field exceeds the length limit"};
                            field.push_back('"');
                            pos += 2;
                            continue;
                        }
                        ++pos;
                        closed = true;
                        break;
                    }
                    if (field.size() >= limits.max_field_length)
                        return {Error::field_too_long, record_no, "field exceeds the length limit"};
                    field.push_back(c);
                    ++pos;
                }
                if (!closed) return {Error::truncated, record_no, "quoted field is not closed"};
                if (pos < text.size() && text[pos] != ',' && text[pos] != '\n' &&
                    !(text[pos] == '\r' && pos + 1 < text.size() && text[pos + 1] == '\n'))
                    return {Error::malformed_csv, record_no, "characters after closing quote"};
            } else {
                while (pos < text.size() && text[pos] != ',' && text[pos] != '\n' && text[pos] != '\r') {
                    if (text[pos] == '"')
                        return {Error::malformed_csv, record_no, "quote in unquoted field"};
                    if (field.size() >= limits.max_field_length)
                        return {Error::field_too_long, record_no, "field exceeds the length limit"};
                    field.push_back(text[pos]);
                    ++pos;
                }
            }
            record.push_back(std::move(field));
            if (record.size() > limits.max_columns)
                return {Error::too_many_columns, record_no, "column count exceeds the limit"};
            // Google Sheets ends the export without a final line break (issue #232): the end of
            // the text closes the last record. The fetch layer checks that the body is complete.
            if (pos >= text.size()) break;
            const char delimiter = text[pos];
            if (delimiter == ',') {
                ++pos;
                continue;
            }
            if (delimiter == '\n') {
                ++pos;
                break;
            }
            if (delimiter == '\r' && pos + 1 < text.size() && text[pos + 1] == '\n') {
                pos += 2;
                break;
            }
            return {Error::malformed_csv, record_no, "carriage return without newline"};
        }
        records.push_back(std::move(record));
        if (records.size() - 1 > limits.max_rows)
            return {Error::too_many_rows, record_no, "row count exceeds the limit"};
        ++record_no;
    }
    return {};
}

} // namespace detail

// Parses and validates one CSV export as a whole. On success the returned Matrix holds every row
// and cell; on any failure the Matrix is empty and the whole document is rejected.
inline Result Parse(std::string_view csv, const Limits& limits = Limits{}) {
    auto fail = [](Error error, std::size_t record, std::string detail) {
        Result result;
        result.error = error;
        result.record = record;
        result.detail = std::move(detail);
        return result;
    };

    if (csv.size() > limits.max_response_bytes)
        return fail(Error::response_too_large, 0, "response exceeds the size limit");

    // Optional UTF-8 BOM.
    if (csv.size() >= 3 && static_cast<unsigned char>(csv[0]) == 0xEF &&
        static_cast<unsigned char>(csv[1]) == 0xBB && static_cast<unsigned char>(csv[2]) == 0xBF)
        csv.remove_prefix(3);
    if (csv.empty()) return fail(Error::empty_document, 0, "the document is empty");

    // An HTML login page or any HTML error page is not CSV.
    {
        std::size_t at = 0;
        while (at < csv.size() && (csv[at] == ' ' || csv[at] == '\t' || csv[at] == '\r' || csv[at] == '\n'))
            ++at;
        if (at < csv.size() && csv[at] == '<')
            return fail(Error::html_response, 0, "the response is an HTML page");
    }

    if (!detail::ValidUtf8(csv)) return fail(Error::invalid_utf8, 0, "invalid UTF-8");
    if (csv.find('\0') != std::string_view::npos)
        return fail(Error::malformed_csv, 0, "NUL byte in document");

    std::vector<std::vector<std::string>> records;
    const detail::CsvFailure csv_error = detail::ParseRecords(csv, limits, records);
    if (csv_error.error != Error::none)
        return fail(csv_error.error, csv_error.record, csv_error.detail);
    if (records.empty()) return fail(Error::empty_document, 0, "the document is empty");

    // Header: the four metadata columns first (in any order), then the user columns, each
    // user:<id> or "<label> | <id>".
    enum MetaIndex { kSchema, kRevision, kGameKey, kSystem, kMetaCount };
    const char* const meta_names[kMetaCount] = {kSchemaColumn, kRevisionColumn, kGameKeyColumn,
                                                kSystemColumn};
    const std::vector<std::string>& header = records[0];
    int meta_column[kMetaCount] = {-1, -1, -1, -1};
    int meta_seen = 0;
    bool seen_user_column = false;
    std::vector<User> header_users;
    std::vector<std::size_t> header_user_columns;
    std::unordered_set<std::string> seen_user_ids;
    for (std::size_t column = 0; column < header.size(); ++column) {
        const std::string& cell = header[column];
        if (cell.empty()) return fail(Error::blank_cell, 1, "blank header cell");
        int meta = -1;
        for (int m = 0; m < kMetaCount; ++m)
            if (cell == meta_names[m]) meta = m;
        if (meta >= 0) {
            if (meta_column[meta] >= 0)
                return fail(Error::duplicate_column, 1, "duplicate metadata column");
            if (seen_user_column || column >= static_cast<std::size_t>(kMetaCount))
                return fail(Error::malformed_header, 1, "metadata columns must precede user columns");
            meta_column[meta] = static_cast<int>(column);
            ++meta_seen;
            continue;
        }
        const bool prefixed = cell.rfind(kUserColumnPrefix, 0) == 0;
        if (prefixed || cell.find(kUserIdSeparator) != std::string::npos) {
            seen_user_column = true;
            User user;
            const bool parsed = prefixed ? detail::ParseUserHeader(cell, user.id, user.label)
                                         : detail::ParsePipeUserHeader(cell, user.id, user.label);
            if (!parsed) return fail(Error::malformed_header, 1, "malformed user column header");
            user.id = CanonicalUserId(user.id);
            if (!seen_user_ids.insert(user.id).second)
                return fail(Error::duplicate_column, 1, "duplicate user column");
            header_users.push_back(std::move(user));
            header_user_columns.push_back(column);
            continue;
        }
        return fail(Error::malformed_header, 1, "unknown header column");
    }
    if (meta_seen != kMetaCount)
        return fail(Error::malformed_header, 1, "missing metadata column");
    if (header_users.empty())
        return fail(Error::malformed_header, 1, "no user columns");
    if (records.size() == 1)
        return fail(Error::empty_document, 1, "the document has no game rows");

    std::vector<Game> games;
    games.reserve(records.size() - 1);
    std::unordered_set<std::string> seen_game_keys;
    std::uint64_t revision = 0;
    bool have_revision = false;
    for (std::size_t r = 1; r < records.size(); ++r) {
        const std::vector<std::string>& row = records[r];
        const std::size_t record_no = r + 1;
        if (row.size() != header.size())
            return fail(Error::malformed_row, record_no, "row column count differs from the header");
        for (const std::string& cell : row) {
            if (cell.empty()) return fail(Error::blank_cell, record_no, "blank cell");
            if (detail::IsFormula(cell))
                return fail(Error::formula_error, record_no, "formula error or formula cell");
        }
        const std::string& schema = row[static_cast<std::size_t>(meta_column[kSchema])];
        if (schema != "1")
            return fail(Error::unsupported_version, record_no, "unsupported schema_version");
        std::uint64_t row_revision = 0;
        if (!detail::ParseRevision(row[static_cast<std::size_t>(meta_column[kRevision])], row_revision))
            return fail(Error::invalid_revision, record_no, "revision is not a positive integer");
        if (!have_revision) {
            revision = row_revision;
            have_revision = true;
        } else if (row_revision != revision) {
            return fail(Error::revision_mismatch, record_no, "rows carry different revisions");
        }
        Game game;
        game.game_key = row[static_cast<std::size_t>(meta_column[kGameKey])];
        if (!detail::ValidKey(game.game_key))
            return fail(Error::invalid_game_key, record_no, "invalid game_key");
        if (!seen_game_keys.insert(game.game_key).second)
            return fail(Error::duplicate_game_key, record_no, "duplicate game_key");
        game.system_or_core = row[static_cast<std::size_t>(meta_column[kSystem])];
        if (!detail::ValidKey(game.system_or_core))
            return fail(Error::invalid_system_or_core, record_no, "invalid system_or_core");
        game.visible.assign(header_users.size(), 0);
        for (std::size_t u = 0; u < header_users.size(); ++u) {
            const std::string& cell = row[header_user_columns[u]];
            if (cell == "1") {
                game.visible[u] = 1;
            } else if (cell == "0") {
                game.visible[u] = 0;
            } else {
                return fail(Error::invalid_cell_value, record_no, "cell is not 1 or 0");
            }
        }
        games.push_back(std::move(game));
    }

    // Canonical form: users sorted by ID (columns reordered by name gave the same cells), games
    // sorted by key. Labels stay beside their IDs but are not part of the identity.
    std::vector<std::size_t> user_order(header_users.size());
    std::iota(user_order.begin(), user_order.end(), 0);
    std::sort(user_order.begin(), user_order.end(), [&](std::size_t a, std::size_t b) {
        return header_users[a].id < header_users[b].id;
    });
    Matrix matrix;
    matrix.sheet_revision = revision;
    matrix.users.reserve(header_users.size());
    std::vector<std::size_t> old_to_new(header_users.size());
    for (std::size_t new_index = 0; new_index < user_order.size(); ++new_index) {
        const std::size_t old_index = user_order[new_index];
        matrix.users.push_back(header_users[old_index]);
        old_to_new[old_index] = new_index;
    }
    for (Game& game : games) {
        std::vector<std::uint8_t> visible(header_users.size(), 0);
        for (std::size_t old_index = 0; old_index < header_users.size(); ++old_index)
            visible[old_to_new[old_index]] = game.visible[old_index];
        game.visible = std::move(visible);
    }
    std::sort(games.begin(), games.end(), [](const Game& a, const Game& b) {
        return a.game_key < b.game_key;
    });
    matrix.games = std::move(games);
    matrix.revision = ContentRevision(matrix);

    Result result;
    result.ok = true;
    result.matrix = std::move(matrix);
    return result;
}

// Applies one export over the active matrix. A failed document returns no matrix. The revision
// comes from the content (#247), so this is the one place that decides a change: the same
// identity is an idempotent poll, and any other valid document is a change. The revision column
// is informative, so stale_revision and revision_not_incremented are no longer returned.
inline Activation Activate(std::string_view csv, const Matrix* active,
                           const Limits& limits = Limits{}) {
    Result parsed = Parse(csv, limits);
    Activation activation;
    if (!parsed.ok) {
        activation.error = parsed.error;
        activation.record = parsed.record;
        activation.detail = std::move(parsed.detail);
        return activation;
    }
    activation.ok = true;
    activation.changed = active == nullptr || parsed.matrix != *active;
    activation.matrix = std::move(parsed.matrix);
    return activation;
}

// The cell for one game and one user; nullopt when the game or the user is not in the matrix.
inline std::optional<bool> Visible(const Matrix& matrix, std::string_view game_key,
                                   std::string_view user_id) {
    const std::string id = CanonicalUserId(user_id);
    std::size_t user_index = matrix.users.size();
    for (std::size_t i = 0; i < matrix.users.size(); ++i) {
        if (matrix.users[i].id == id) {
            user_index = i;
            break;
        }
    }
    if (user_index == matrix.users.size()) return std::nullopt;
    for (const Game& game : matrix.games) {
        if (game.game_key != game_key) continue;
        if (user_index >= game.visible.size()) return std::nullopt;
        return game.visible[user_index] != 0;
    }
    return std::nullopt;
}

// EDEN_VISIBILITY_MATRIX: set, non-empty and not "0" turns the runtime behaviour on. Unset or
// empty leaves it off, which is the default and never reads the matrix.
inline bool SwitchEnabled(const char* value) {
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

// Reads the switch once at the start of the payload and keeps that answer for the session.
inline bool EnabledFromEnv() {
    static const bool enabled = SwitchEnabled(std::getenv(kSwitch));
    return enabled;
}

} // namespace Eden::VisibilityMatrix
