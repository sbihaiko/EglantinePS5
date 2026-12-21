# Google Sheet visibility matrix contract (spec #195, issues #206, #231, #232)

The owner keeps one public Google Sheet with users as columns and games as rows. Each cell says
whether one user sees one game. The payload downloads the CSV export of the pinned tab, parses it,
and validates the whole document. A valid document becomes one matrix and activates atomically.
An invalid document yields no matrix and changes nothing on the console.

This issue delivers the parser, the whole-document validator, the revision mechanism and the
template sheet as host-tested code. No console session has run it.

## Sheet layout

Row 1 is the header. The first four columns are the metadata columns, in any order inside that
block. User columns follow in any order. Column reordering inside either block produces the same
matrix.

| Metadata column | Value |
|---|---|
| `schema_version` | `1`. Any other value rejects the whole document. |
| `revision` | A positive decimal integer with no leading zero. Every row carries the same value. |
| `game_key` | A stable game key: `[a-z0-9][a-z0-9._-]*`. It must be unique in the document. |
| `system_or_core` | A system name or a core name: `[a-z0-9][a-z0-9._-]*`. |

The sheet has no `rom_locator` column. It only repeated `game_key`, and the local catalog on the
console maps `game_key` to the tile outside the public sheet. A header that still has
`rom_locator` is an unknown header column and rejects the document as `malformed_header`.

A user column header has one of two forms. The local user ID uses the characters
`[A-Za-z0-9._-]` in both forms.

| Form | Example | Local user ID | Label |
|---|---|---|---|
| `<display name> \| <local user ID>` | `Atari-1 \| 278477916` | after the last `\|` | before the last `\|` |
| `user:<local user ID>` with an optional `(<display name>)` | `user:atari-1 (Atari 1)` | after `user:` | inside the parentheses |

In the `|` form, the parser ignores the spaces around `|`. The ID and the label must both be
non-empty after trimming. A bad `|` header is `malformed_header`. A header cell that is not a
metadata column, does not start with `user:`, and has no `|` is an unknown header column.

The display name is a label only. The matrix keys a user by the local user ID, so renaming the
label keeps that user's matrix. Two columns with the same local user ID are duplicate columns,
even when their labels differ or they use different forms.

The console names the icon table of a user `tbl_iconinfo_<ID>`, and the ID has 10 decimal
digits with leading zeros, for example `tbl_iconinfo_0278477928` (issue #245). The owner's sheet
can drop the leading zero, as in `Bihaiko | 278477928`. One rule reads every user ID: in the
matrix header, in a catalog `user` line, and in the console user list of the plan.

| User ID | Read as | Why |
|---|---|---|
| `278477928` | `0278477928` | decimal digits, shorter than 10: zero-padded to 10 digits |
| `0278477928` | `0278477928` | decimal digits, 10 digits: kept |
| `12345678901` | `12345678901` | decimal digits, longer than 10: kept |
| `atari-1` | `atari-1` | not only decimal digits: kept |

So `278477928` and `0278477928` name the same user and the same table, and two columns with
these IDs are duplicate columns. The rule is `VisibilityMatrix::CanonicalUserId` in
`headless/visibility_matrix.h`.

Every data row has one game. The `game_key` is the stable row key. The `system_or_core` column
names the console system or the emulator core. A console path or a title ID such as `PPSA99200`
is not a valid `game_key` and rejects the document.

Every cell under a user column is exactly `1` (the user sees the game) or `0` (the user does not
see the game). A blank cell, any other value, a formula cell, or a formula error rejects the whole
document.

## Accepted CSV form

The parser accepts UTF-8 with an optional byte-order mark (BOM). It accepts quoted fields with
commas, doubled quotes (`""`), embedded newlines inside quotes, and CRLF or LF record endings. A
data row may not have a different column count from the header.

The last record may end with or without a record terminator. Google Sheets exports CSV with no
final line break (issue #232). The parser does not use the final terminator to detect a cut
response. The fetch layer checks that the HTTP body is complete. A cut inside a quoted field is
still `truncated`, and a cut that shortens the last row is still `malformed_row`.

The parser rejects the whole document for these conditions:

| Condition | Error |
|---|---|
| Empty response, BOM only, or header without game rows | `empty_document` |
| Response over the size limit | `response_too_large` |
| Unterminated quoted field | `truncated` |
| Invalid or incomplete UTF-8 | `invalid_utf8` |
| Response starts with `<` after whitespace (an HTML login or error page) | `html_response` |
| Unquoted quote, characters after a closing quote, lone carriage return, NUL byte | `malformed_csv` |
| Unknown header column (including `rom_locator`), missing metadata column, wrong column order, bad user header, no user columns | `malformed_header` |
| Over the column, row, or field-length limit | `too_many_columns`, `too_many_rows`, `field_too_long` |
| Duplicate metadata column or duplicate user ID column | `duplicate_column` |
| `schema_version` is not `1` | `unsupported_version` |
| Row column count differs from the header, including a short last row | `malformed_row` |
| Any blank cell | `blank_cell` |
| A formula cell (`=...`) or a formula error (`#REF!`, `#N/A`, `Err:...`) | `formula_error` |
| `revision` is not a positive integer, or differs between rows | `invalid_revision`, `revision_mismatch` |
| Invalid `game_key` or `system_or_core` | `invalid_game_key`, `invalid_system_or_core` |
| Duplicate `game_key` | `duplicate_game_key` |
| A user cell is not `1` or `0` | `invalid_cell_value` |

A rejected document returns an empty matrix and the 1-based CSV record number where the check
failed. The header is record 1. An embedded newline inside a quoted field does not change the
record number.

## Limits

The validator enforces these default limits on every response:

| Limit | Default | Meaning |
|---|---|---|
| Response size | 262144 bytes (256 KiB) | Whole CSV response |
| Row count | 2000 | Game rows, without the header |
| Column count | 64 | Metadata columns and user columns together |
| Field length | 256 bytes | One decoded CSV field |

A caller may pass smaller `Limits` values to `Parse` or `Activate`.

## Revision mechanism for multi-cell edits

`revision` is the publication figure of the whole document. It appears on every data row, and the
validator requires one common value.

1. Edit the cells for the change.
2. Set the new `revision` value on every data row in the same edit. A sheet can fill the revision
   column down after the first cell.
3. Wait for the export to show the new revision, then let the payload fetch it. Google Sheets
   exports the whole tab at one moment; the payload never applies rows from an incomplete
   download.

`Activate(csv, active)` applies the document against the active matrix:

- A lower revision returns `stale_revision`. An older export never replaces a newer matrix.
- The same revision with different cells returns `revision_not_incremented`. A cell edit without a
  revision bump is rejected as a whole.
- The same revision with the same cells is an idempotent poll: it returns `ok` with
  `changed = false`. A display-name label change alone is the same matrix.
- A higher revision returns `ok` with `changed = true` and the complete new matrix in one value.
  The payload replaces the active matrix as a whole.

A revision bump publishes every edited cell together. A partial edit that mixes two revisions is
rejected with `revision_mismatch`.

## Template sheet

`headless/visibility_matrix_template.csv` is a template that follows this contract. It uses
three users in both header forms and six games keyed by `game_key` only. It contains no console
path and no console title ID. To start a sheet, import the template into the pinned tab and
replace the users and rows. Keep the metadata columns in the first four positions and keep the
revision column equal on every row.

## Runtime switch

The parser and validator are pure functions. The runtime behaviour stays off by default until the
payload reads `EDEN_VISIBILITY_MATRIX` once at start:

| Value | State |
|---|---|
| unset, empty, or `0` | Off |
| any other value | On |

The payload must read the switch once and keep that answer for the session. `EnabledFromEnv()`
implements that read.

## Host tests

The host check runs without the console:

```sh
clang++-18 -std=c++20 -Wall -Wextra -I headless \
    headless/visibility_matrix_check.cpp -o /tmp/eden-visibility-matrix-check
/tmp/eden-visibility-matrix-check
```

`headless/visibility_matrix_check.cpp` covers each accept case and each reject case, the revision
mechanism, atomic rejection, the limits, the runtime switch, the template file, both user header
forms, the zero-padded user ID, a document with no final line break, and a fixture shaped like
the owner's real export. `headless/visibility_plan_check.cpp` plans a sheet header
`Name | 278477928` against the catalog line `user 0278477928`.
