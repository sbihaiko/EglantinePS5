// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "sheet_policy.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Eden::TileFilter::Csv {

inline constexpr int kSupportedVersion = 1;

enum class Error {
    None = 0,
    Empty,
    TooLarge,
    HtmlPage,
    InvalidUtf8,
    UnterminatedQuote,
    MalformedRow,
    HeaderMissing,
    NoUserColumns,
    UnsupportedVersion,
    NoRows,
    DuplicateUser,
    InvalidUser,
    TooManyColumns,
    TooManyRows,
    FieldTooLong,
    BlankCell,
    InvalidCell,
    FormulaError,
    DuplicateGameKey,
    InvalidGameKey,
    InvalidSystem,
    InvalidRomLocator,
};

inline const char* ErrorName(Error error) {
    switch (error) {
    case Error::None:
        return "none";
    case Error::Empty:
        return "empty";
    case Error::TooLarge:
        return "too_large";
    case Error::HtmlPage:
        return "html_page";
    case Error::InvalidUtf8:
        return "invalid_utf8";
    case Error::UnterminatedQuote:
        return "unterminated_quote";
    case Error::MalformedRow:
        return "malformed_row";
    case Error::HeaderMissing:
        return "header_missing";
    case Error::NoUserColumns:
        return "no_user_columns";
    case Error::UnsupportedVersion:
        return "unsupported_version";
    case Error::NoRows:
        return "no_rows";
    case Error::DuplicateUser:
        return "duplicate_user";
    case Error::InvalidUser:
        return "invalid_user";
    case Error::TooManyColumns:
        return "too_many_columns";
    case Error::TooManyRows:
        return "too_many_rows";
    case Error::FieldTooLong:
        return "field_too_long";
    case Error::BlankCell:
        return "blank_cell";
    case Error::InvalidCell:
        return "invalid_cell";
    case Error::FormulaError:
        return "formula_error";
    case Error::DuplicateGameKey:
        return "duplicate_game_key";
    case Error::InvalidGameKey:
        return "invalid_game_key";
    case Error::InvalidSystem:
        return "invalid_system";
    case Error::InvalidRomLocator:
        return "invalid_rom_locator";
    }
    return "unknown";
}

struct Row {
    std::string game_key;
    std::string system_or_core;
    std::string rom_locator;
    std::vector<bool> visible;

    bool operator==(const Row&) const = default;
};

struct Matrix {
    int version = 0;
    // Sorted local user IDs; visible follows this order regardless of CSV column order.
    std::vector<std::string> users;
    std::vector<Row> rows;

    bool operator==(const Matrix&) const = default;
};

struct ParseResult {
    bool ok = false;
    Matrix matrix;
    Error error = Error::None;
};

inline ParseResult Fail(Error error) {
    ParseResult result;
    result.error = error;
    return result;
}

inline bool IsValidUtf8Text(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == 0) {
            return false;
        }
        if (c < 0x80) {
            if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0x7f) {
                return false;
            }
            ++i;
            continue;
        }
        std::size_t length = 0;
        std::uint32_t codepoint = 0;
        if ((c & 0xE0) == 0xC0) {
            length = 2;
            codepoint = c & 0x1F;
            if (codepoint < 2) {
                return false;
            }
        } else if ((c & 0xF0) == 0xE0) {
            length = 3;
            codepoint = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            length = 4;
            codepoint = c & 0x07;
        } else {
            return false;
        }
        if (i + length > text.size()) {
            return false;
        }
        for (std::size_t j = 1; j < length; ++j) {
            const unsigned char next = static_cast<unsigned char>(text[i + j]);
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        if ((length == 3 && codepoint < 0x800) || (length == 4 && codepoint < 0x10000) ||
            codepoint > 0x10FFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            return false;
        }
        i += length;
    }
    return true;
}

inline bool IsFormulaError(std::string_view field) {
    if (!field.empty() && field[0] == '=') {
        return true;
    }
    static constexpr std::string_view kErrors[] = {
        "#N/A", "#REF!", "#VALUE!", "#NAME?", "#DIV/0!", "#ERROR!",
        "#NUM!", "#NULL!", "#SPILL!", "#CALC!",
    };
    for (std::string_view token : kErrors) {
        if (field == token) {
            return true;
        }
    }
    return false;
}

inline bool ValidUserIdChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           c == '.' || c == '_' || c == '-';
}

inline bool ValidUserId(std::string_view id) {
    if (id.empty() || id.size() > kMaxUserIdBytes) {
        return false;
    }
    for (char c : id) {
        if (!ValidUserIdChar(c)) {
            return false;
        }
    }
    return true;
}

inline bool ValidGameKey(std::string_view key) {
    if (key.empty() || key.size() > kMaxGameKeyBytes) {
        return false;
    }
    for (char c : key) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                        (c >= 'A' && c <= 'Z') || c == '.' || c == '_' || c == '-' ||
                        c == ':';
        if (!ok) {
            return false;
        }
    }
    return true;
}

inline bool ValidSystem(std::string_view text) {
    if (text.empty() || text.size() > kMaxSystemBytes) {
        return false;
    }
    for (unsigned char c : text) {
        if (c < 0x20 || c == 0x7f) {
            return false;
        }
    }
    return true;
}

inline bool ValidRomLocator(std::string_view text) {
    if (text.empty() || text.size() > kMaxRomLocatorBytes) {
        return false;
    }
    for (unsigned char c : text) {
        if (c != '\n' && c != '\r' && c != '\t' && (c < 0x20 || c == 0x7f)) {
            return false;
        }
    }
    return true;
}

inline ParseResult ParseMatrix(std::string_view input) {
    if (input.empty()) {
        return Fail(Error::Empty);
    }
    if (input.size() > kMaxResponseBytes) {
        return Fail(Error::TooLarge);
    }
    if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB &&
        static_cast<unsigned char>(input[2]) == 0xBF) {
        input.remove_prefix(3);
    }
    if (input.empty()) {
        return Fail(Error::Empty);
    }
    // A leading HTML/XML page (login, error page) is never CSV.
    {
        std::size_t i = 0;
        while (i < input.size() && (input[i] == ' ' || input[i] == '\t' || input[i] == '\r' ||
                                    input[i] == '\n')) {
            ++i;
        }
        if (i == input.size()) {
            return Fail(Error::Empty);
        }
        if (input[i] == '<') {
            return Fail(Error::HtmlPage);
        }
    }
    if (!IsValidUtf8Text(input)) {
        return Fail(Error::InvalidUtf8);
    }

    std::vector<std::vector<std::string>> records;
    std::vector<std::string> row;
    std::string field;
    bool in_quotes = false;
    bool after_quote = false;
    bool row_started = false;

    auto append_char = [&](char c) -> Error {
        if (field.size() >= kMaxFieldBytes) {
            return Error::FieldTooLong;
        }
        field.push_back(c);
        return Error::None;
    };
    auto finish_field = [&]() -> Error {
        if (row.size() >= kMaxColumns) {
            return Error::TooManyColumns;
        }
        row.push_back(std::move(field));
        field.clear();
        return Error::None;
    };
    auto finish_row = [&]() -> Error {
        const Error field_error = finish_field();
        if (field_error != Error::None) {
            return field_error;
        }
        if (records.size() > kMaxRows) {
            return Error::TooManyRows;
        }
        records.push_back(std::move(row));
        row.clear();
        row_started = false;
        return Error::None;
    };

    std::size_t i = 0;
    while (i < input.size()) {
        const char c = input[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < input.size() && input[i + 1] == '"') {
                    const Error error = append_char('"');
                    if (error != Error::None) {
                        return Fail(error);
                    }
                    i += 2;
                } else {
                    in_quotes = false;
                    after_quote = true;
                    ++i;
                }
            } else {
                const Error error = append_char(c);
                if (error != Error::None) {
                    return Fail(error);
                }
                ++i;
            }
            continue;
        }
        if (after_quote) {
            if (c == ',') {
                const Error error = finish_field();
                if (error != Error::None) {
                    return Fail(error);
                }
                after_quote = false;
                row_started = true;
                ++i;
            } else if (c == '\r' || c == '\n') {
                const Error error = finish_row();
                if (error != Error::None) {
                    return Fail(error);
                }
                after_quote = false;
                if (c == '\r' && i + 1 < input.size() && input[i + 1] == '\n') {
                    i += 2;
                } else {
                    ++i;
                }
            } else {
                return Fail(Error::MalformedRow);
            }
            continue;
        }
        if (c == '"') {
            if (!field.empty()) {
                return Fail(Error::MalformedRow);
            }
            in_quotes = true;
            row_started = true;
            ++i;
            continue;
        }
        if (c == ',') {
            const Error error = finish_field();
            if (error != Error::None) {
                return Fail(error);
            }
            row_started = true;
            ++i;
            continue;
        }
        if (c == '\r' || c == '\n') {
            const Error error = finish_row();
            if (error != Error::None) {
                return Fail(error);
            }
            if (c == '\r' && i + 1 < input.size() && input[i + 1] == '\n') {
                i += 2;
            } else {
                ++i;
            }
            continue;
        }
        const Error error = append_char(c);
        if (error != Error::None) {
            return Fail(error);
        }
        row_started = true;
        ++i;
    }
    if (in_quotes) {
        return Fail(Error::UnterminatedQuote);
    }
    if (after_quote || row_started) {
        const Error error = finish_row();
        if (error != Error::None) {
            return Fail(error);
        }
    }
    if (records.empty()) {
        return Fail(Error::Empty);
    }

    const std::vector<std::string>& header = records[0];
    if (header.size() < 4 || header[0] != "version" || header[1] != "game_key" ||
        header[2] != "system_or_core" || header[3] != "rom_locator") {
        return Fail(Error::HeaderMissing);
    }
    if (header.size() == 4) {
        return Fail(Error::NoUserColumns);
    }
    if (records.size() < 2) {
        return Fail(Error::NoRows);
    }

    std::vector<std::string> column_ids;
    column_ids.reserve(header.size() - 4);
    for (std::size_t col = 4; col < header.size(); ++col) {
        const std::string& name = header[col];
        if (name.rfind("user:", 0) != 0) {
            return Fail(Error::InvalidUser);
        }
        const std::string id = name.substr(5);
        if (!ValidUserId(id)) {
            return Fail(Error::InvalidUser);
        }
        if (std::find(column_ids.begin(), column_ids.end(), id) != column_ids.end()) {
            return Fail(Error::DuplicateUser);
        }
        column_ids.push_back(id);
    }

    Matrix matrix;
    matrix.version = kSupportedVersion;
    matrix.users = column_ids;
    std::sort(matrix.users.begin(), matrix.users.end());
    matrix.rows.reserve(records.size() - 1);

    std::vector<std::string> seen_keys;
    seen_keys.reserve(records.size() - 1);

    for (std::size_t r = 1; r < records.size(); ++r) {
        const std::vector<std::string>& cells = records[r];
        if (cells.size() != header.size()) {
            return Fail(Error::MalformedRow);
        }
        for (const std::string& cell : cells) {
            if (cell.empty()) {
                return Fail(Error::BlankCell);
            }
            if (IsFormulaError(cell)) {
                return Fail(Error::FormulaError);
            }
        }
        if (cells[0] != "1") {
            return Fail(Error::UnsupportedVersion);
        }
        if (!ValidGameKey(cells[1])) {
            return Fail(Error::InvalidGameKey);
        }
        if (!ValidSystem(cells[2])) {
            return Fail(Error::InvalidSystem);
        }
        if (!ValidRomLocator(cells[3])) {
            return Fail(Error::InvalidRomLocator);
        }
        if (std::find(seen_keys.begin(), seen_keys.end(), cells[1]) != seen_keys.end()) {
            return Fail(Error::DuplicateGameKey);
        }
        seen_keys.push_back(cells[1]);

        Row parsed;
        parsed.game_key = cells[1];
        parsed.system_or_core = cells[2];
        parsed.rom_locator = cells[3];
        parsed.visible.assign(column_ids.size(), false);
        for (std::size_t col = 0; col < column_ids.size(); ++col) {
            const std::string& cell = cells[4 + col];
            bool value = false;
            if (cell == "1") {
                value = true;
            } else if (cell == "0") {
                value = false;
            } else {
                return Fail(Error::InvalidCell);
            }
            const auto it = std::lower_bound(matrix.users.begin(), matrix.users.end(),
                                             column_ids[col]);
            const std::size_t sorted_index = static_cast<std::size_t>(it - matrix.users.begin());
            parsed.visible[sorted_index] = value;
        }
        matrix.rows.push_back(std::move(parsed));
    }

    ParseResult result;
    result.ok = true;
    result.matrix = std::move(matrix);
    result.error = Error::None;
    return result;
}

} // namespace Eden::TileFilter::Csv
