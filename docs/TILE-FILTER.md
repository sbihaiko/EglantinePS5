# Tile filter inspect payload (spike 2 of spec #195, issue #203)

The tile filter is a resident payload that will change the `visible` value of a title in the
per-user icon tables of the console's `app.db`. This spike adds its `inspect` mode. The mode reads
the firmware 11.20 `app.db`, takes one consistent `sqlite3_backup` snapshot and changes nothing.
The host then reports the schema of every per-user icon table, so the spike can prove or disprove
the documented 13.60 layout on 11.20 before any write ticket starts.

**Current status.** The payload source and the host check exist, and the host tests pass. No
console session has run `inspect` yet. Acceptance criteria 2 to 8 on the device need the owner to
run `inspect` on the console, pull the snapshot and run the host check.

## Pinned inputs and options

| Input | Pin |
|---|---|
| PS5 Payload SDK | v0.42, from the boilerplate commit `dd44bbdc75437332ed22e3ba95126733419ef25a` (`tools/deps.json`) |
| SQLite amalgamation | 3.55.0, `https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip` |
| SQLite archive SHA-256 | `c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782` |
| `sqlite3.c` SHA-256 | `d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a` |
| `sqlite3.h` SHA-256 | `40f64c4288bb9ec835d5f8926bfcbb610e715af625d4041a4d82beaaa3945ed6` |
| Compiler options (claimed by the source) | `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`, `-Wl,--build-id=none` |
| SQLite options | `-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION=1 -DSQLITE_OMIT_SHARED_CACHE=1 -DSQLITE_OMIT_DEPRECATED=1 -DSQLITE_OMIT_TRACE=1 -DSQLITE_DQS=0 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_TEMP_STORE=3 -DSQLITE_USE_URI=1` |

`tools/build-tile-filter.sh` checks both source hashes and the `3.55.0` version header before it
builds, and it validates the ELF with `tools/validate-loader-elf.py`. The script uses `make` only
on the Linux build host or in CI, never on the Mac. `make deps` fetches the SQLite item from
`tools/deps.json`.

The package step (`tools/package-headless-native.sh`) builds the payload and puts it at
`/data/homebrew/PPSA98515/tile-filter.elf` on the console. To build it by hand on the build host:

```sh
bash tools/build-tile-filter.sh
```

The output is `build/tile-filter/tile-filter.elf`.

## Switches

| Switch | Read once at start | Default | Values |
|---|---|---|---|
| `EDEN_TILE_FILTER` | yes | unset (off) | unset, empty or `0`: off; `inspect`: take the snapshot; `write`: the single-tile write, only when `EDEN_VISIBILITY_WRITE` is on; `measure`: the writer measurement, only when `EDEN_VISIBILITY_MEASURE` and `EDEN_VISIBILITY_WRITE` are on; `sync`: one sheet fetch and one apply-once, only when `EDEN_VISIBILITY_APPLY` and `EDEN_TILE_FILTER_FETCH` are on (issue #240); `watch`: the sync step repeated on the poll schedule until the sentinel file exists, with the same two switches (issue #241); `autoload`: apply-once behind the autoload gate, only when `EDEN_VISIBILITY_AUTOLOAD` and `EDEN_VISIBILITY_APPLY` are on (issue #216); the apply commands in the apply-once section; any other value: exit 2 |
| `EDEN_TILE_FILTER_DB` | yes | `/system_data/priv/mms/app.db` | path of the live database |
| `EDEN_TILE_FILTER_OUT` | yes | `/data/eglantineps5/tile-filter` | output directory |
| `EDEN_VISIBILITY_PLAN` | yes | unset (off) | unset, empty or `0`: no plan; any other value: `inspect` appends the visibility plan to `inspect.log` |
| `EDEN_VISIBILITY_CATALOG` | yes | unset | local catalog file of the plan (roots, console users, games, native and tile title IDs) |
| `EDEN_VISIBILITY_CSV` | yes | unset | cached matrix export (CSV) that the plan reads |
| `EDEN_VISIBILITY_NATIVE` | yes | unset (off) | unset, empty or `0`: native games are not planned; any other value: the `native` catalog lines map game keys to native title IDs |
| `EDEN_VISIBILITY_WRITE` | yes | unset (off) | unset, empty or `0`: the write mode does nothing; any other value: `write` sets `visible = 0` on one row |
| `EDEN_VISIBILITY_WRITE_USER` | yes | unset | the table suffix `<suffix>` of `tbl_iconinfo_<suffix>` for the one test user |
| `EDEN_VISIBILITY_WRITE_TITLE` | yes | unset | the forwarder title ID of the one tile, for example `PPSA99200` |
| `EDEN_VISIBILITY_MEASURE` | yes | unset (off) | unset, empty or `0`: `measure` does nothing; any other value, with `EDEN_VISIBILITY_WRITE` on: `measure` runs the writer measurement (issue #237) |
| `EDEN_VISIBILITY_MEASURE_CASE` | yes | unset | the case label of one measurement run, up to 32 letters, digits, `-` or `_` |
| `EDEN_VISIBILITY_MEASURE_DELAY_S` | yes | `0` | whole seconds from `0` to `600`, the wait before `measure` reads the row; unset or empty is `0`; any other value, or a value above `600`, refuses the run with exit 2 and logs `result=refused_delay` |
| `EDEN_VISIBILITY_MEASURE_DETACH` | yes | unset (off) | unset, empty or `0`: `measure` runs in the exec session; any other value: `measure` forks, the parent exits `0` at once, and the child runs in a new session with stdout and stderr in `visibility-measure.log`; the child logs `TILE_FILTER measure pid=<pid>` and a final `TILE_FILTER measure exit=<code>` line |
| `EDEN_VISIBILITY_RECONCILE` | yes | unset (off) | unset, empty or `0`: the reconcile timer does nothing; any other value: in `watch` mode, the timer runs apply-once once per 60 seconds through the reconcile ledger, with the bounds in the reconcile section (issues #214 and #241); the other modes do not read it |
| `EDEN_VISIBILITY_JOURNAL_RETIRE` | yes | unset (off) | unset, empty or `0`: a successful restore leaves the journal in place; any other value: a successful restore renames `visibility-write.journal` to `visibility-write.journal.retired` (issue #215) |
| `EDEN_VISIBILITY_DB_IDENTITY` | yes | unset (off) | unset, empty or `0`: the write records no database identity; any other value: the write records the device and inode of the database file in the journal, and a restore refuses a database file with another identity (issue #215) |
| `EDEN_VISIBILITY_ALLOWLIST` | yes | unset (off) | unset, empty or `0`: only `PPSA` and `CUSA` title IDs are valid; any other value: the single-tile write, `measure`, the catalog `native` lines of `inspect`, `apply-once`, `autoload`, `sync` and `watch` also accept the fixed allowlist `ORBT00001`, `NPXS40075` and `NPXS40047` (issue #243) |
| `EDEN_VISIBILITY_OWNERSHIP` | yes | unset (off) | unset, empty or `0`: `apply-once`, `sync`, `watch` and `autoload` only hide, and no command reads or writes the ownership ledger; any other value: the batch reads and writes `apply-owned.txt`, and a matrix may show again a row that the filter hid (issue #251) |
| `EDEN_VISIBILITY_UNLISTED_HIDDEN` | yes | unset (off) | unset or empty: no user; a comma-separated list of console user IDs of 9 or 10 digits, padded as in #245: for each listed user, `inspect`, `apply-once`, `sync`, `watch` and `autoload` hide every game tile that no sheet row maps (issue #256). A listed user needs `EDEN_VISIBILITY_NATIVE` and `EDEN_VISIBILITY_OWNERSHIP` on. Any other value refuses the run with exit 1 |
| `EDEN_VISIBILITY_PROTECTED_FOLLOW` | yes | unset (off) | unset, empty or `0`: the plan keeps the protected app visible and the batch skips it; any other value: in `apply-once`, `sync`, `watch` and `autoload`, a protected app mapped to a matrix game follows the matrix behind the all-users guard (issue #255); the single-tile `write` still refuses it |
| `EDEN_VISIBILITY_SKIP_ROW_COUNT` | yes | unset (off) | unset, empty or `0`: a title with no row or with two rows in `app.db` is a `row_count` conflict and refuses the whole batch; any other value: `apply-once`, `sync`, `watch` and `autoload` skip that title, log one `TILE_FILTER apply skipped=<title ID> reason=<no_row or multiple_rows>` line per title and reason, and apply the other rows; a batch that changes or confirms no row ends `no_row_applied`, which is not a good apply (issue #301) |
| `EDEN_VISIBILITY_AUTOLOAD` | yes | unset (off) | unset, empty or `0`: `autoload` does nothing and exits `0`; any other value, with `EDEN_VISIBILITY_APPLY` on: `autoload` runs apply-once behind the start gate (issue #216) |
| `EDEN_VISIBILITY_AUTOLOAD_WATCH` | yes | unset (off) | unset, empty or `0`: `autoload` runs one apply-once and exits; any other value: after the start gate admits the start, `autoload` runs `watch` with the switches of `env.txt`, and the counter resets on the first good apply (issue #252); the other modes do not read it |
| `EDEN_VISIBILITY_AUTOLOAD_RETRIES` | yes | `3` | whole number from `1` to `10`: the number of failed starts in a row after which `autoload` stops starting; unset or empty is `3`; any other value refuses the run with exit 2 |

The payload and the restore ELF apply the same `env.txt` files as the app, in the same order, before they
read the switches: `/data/eglantineps5/config/env.txt`, `/data/homebrew/PPSA98515/env.txt`, then
`/data/eglantineps5/env.txt`. A later file wins.

The default database path is the documented path from the 13.60 notes. If firmware 11.20 keeps
`app.db` elsewhere, set `EDEN_TILE_FILTER_DB` in `/data/eglantineps5/env.txt` before the run.
Do not assume the path is right until the console run confirms it.

## How `inspect` keeps the live database unchanged

1. `inspect` opens `app.db` with `SQLITE_OPEN_READONLY` and stops if
   `sqlite3_db_readonly(source, "main")` is not `1`.
2. It copies the database with `sqlite3_backup_init`, `sqlite3_backup_step` and
   `sqlite3_backup_finish` into a temporary file in the output directory. The step size is 256
   pages. `SQLITE_BUSY` and `SQLITE_LOCKED` retry for up to 15 seconds.
3. It requires `SQLITE_DONE`, a `SQLITE_OK` finish and zero remaining pages.
4. It sets `journal_mode=DELETE` on the snapshot, runs `PRAGMA integrity_check` on the snapshot
   and requires `ok`. Both statements run on the snapshot file only.
5. It closes the snapshot, flushes it and renames it to `app-snapshot.db`.
6. It writes `inspect.log` beside the snapshot. The log holds the database path, the page count,
   the retry count, the read-only check, the integrity result and the result code. It holds no
   rows or user data.

The temporary file has a `.tmp.<pid>` suffix. A failed run removes it and writes the error to
the log when the output directory exists.

## Owner steps on the console

1. Set `EDEN_TILE_FILTER=inspect` in `/data/eglantineps5/env.txt`. Add `EDEN_TILE_FILTER_DB` or
   `EDEN_TILE_FILTER_OUT` only if the default path or directory is wrong.
2. Start `/data/homebrew/PPSA98515/tile-filter.elf` by hand through Ariel `exec`. The payload is
   an ordinary ELF; do not use the payload loader (`hbldr`).
3. Wait for the payload to exit with code `0`. It prints `TILE_FILTER result=ok` and writes the
   same lines to `inspect.log`.
4. Pull `/data/eglantineps5/tile-filter/app-snapshot.db` and `inspect.log` to the host with FTP.
   Keep the snapshot private. Do not commit it or attach it to an issue: it contains console
   user data.
5. Set `EDEN_TILE_FILTER=0` or remove the line from `env.txt` after the run, so the payload stays
   off by default.

## Host check

Run the host check on the pulled snapshot:

```sh
python3 -B tools/tile_filter_inspect.py app-snapshot.db --out report.json
```

The check opens the snapshot read-only through a `file:...?mode=ro` URI with `PRAGMA query_only=ON`.
It records the snapshot SHA-256 before and after the read and stops if the snapshot is not
`integrity_check` `ok`. It writes the JSON report to `--out` or to standard output. The report
schema name is `tile-filter-inspect/1`.

What the report holds:

- `sqlite_master`: every table, index, view and trigger, with its SQL.
- `tables`: for every table, `PRAGMA table_info` columns with order, type, NOT NULL, default and
  primary key, plus constraints from `PRAGMA index_list`, `PRAGMA index_info`,
  `PRAGMA foreign_key_list`, CHECK expressions and table constraints, plus triggers and row count.
- `icon_tables.suffixes` and `icon_tables.users`: every `tbl_iconinfo_<suffix>` table, the matched
  directory row and user ID, key columns, row keys, row count, `visible` values per row, counts
  per `visible` value, preserved columns (`dispLocation` and the concept and group columns) and
  missing documented columns.
- `icon_tables.differences_from_13_60`: each difference between the snapshot and the documented
  13.60 layout.
- `surfaces`: `home`, `library`, `search` and `recent`, each with `reads_tables`, `evidence` and
  `status`.

The report must not include user names, display names, mail addresses or any other personal
data. Do not commit a report built from a real snapshot.

## Surfaces (criterion 7)

A database schema alone cannot show which UI surfaces read the icon tables. Pass the owner's
console evidence in a JSON file with `--surfaces`:

```sh
python3 -B tools/tile_filter_inspect.py app-snapshot.db \
    --surfaces surfaces.json --out report.json
```

`surfaces.json` must name exactly `home`, `library`, `search` and `recent`. Each value needs a
boolean `reads_tables` and a non-empty `evidence` string. Without `--surfaces`, every surface is
recorded as `status: "not recorded"` with `reads_tables: null`.

## When the layout differs (criterion 8)

Read `icon_tables.differences_from_13_60` in the report. Also compare every key, constraint,
trigger and `visible` rule against the documented 13.60 layout. If the 11.20 layout differs, post
a comment on spec #195 that records each difference before any write ticket starts. A missing
`tbl_iconinfo_<user>` table for a directory user and empty `differences_from_13_60` both count as
findings to review.

## Visibility plan (issue #207)

With `EDEN_VISIBILITY_PLAN` set, `inspect` also plans the visibility of each home screen tile for
each managed user. It reads files and writes nothing to the live database. The planned changes
appear in `inspect.log` after `TILE_FILTER integrity_check=ok`, in `TILE_FILTER plan` lines.

The plan runs in this order:

1. It reads the catalog from `EDEN_VISIBILITY_CATALOG`. A line is one of `root <alias> <path>`,
   `user <id>`, `game <key> <system> <ROM path>`, `native <key> <title ID>` or
   `tile <key> <title ID>`. A `#` line is a comment. A `native` title ID is a `PPSA` (PS5) or
   `CUSA` (PS4) ID with five digits. With `EDEN_VISIBILITY_ALLOWLIST` on, it may also be an ID of
   the fixed allowlist (see below). A `tile` title ID has four uppercase letters and five digits.
2. It reads and validates the matrix export from `EDEN_VISIBILITY_CSV`.
3. It reads each folder under `/data/homebrew`. The title ID comes from `sce_sys/param.json`
   (`contentId`). The target, the `--rom` argument and `system_or_core` come from `forwarder.json`.
   The folder name is never used to match a game.
4. It maps each matrix game to one tile. A ROM path under a catalog root becomes
   `<alias>:<relative path>`, so a basename alone never identifies a game. A title ID on two tiles
   is reused, and both tiles stay untouched. A game or tile with two candidates is ambiguous.
   With `EDEN_VISIBILITY_NATIVE` set, a game key with a `native` line maps to that title ID. A game
   with a native line and a forwarder tile is ambiguous. A game key with no catalog entry is
   reported as `status=unknown` and is not planned.
   A `tile` line maps the game key to the tile with that title ID, a forwarder tile or a native
   tile. It wins over the ROM path match and over a `native` line of the same game key, and it is
   never a reuse. A title ID named by two game keys, or a game key with two `tile` lines, is
   ambiguous, and the games and tiles stay untouched. A `tile` line that names no forwarder folder
   joins the plan only with `EDEN_VISIBILITY_NATIVE` set.
5. It plans each tile per user. A protected app stays visible. An unknown or ambiguous tile stays
   untouched. A user who is not in the matrix gets the unfiltered baseline, which hides nothing.

After step 2, the plan prints `TILE_FILTER plan cache=ok revision=<n> users=<count> games=<count>`.
`<n>` is the content revision of the matrix, the same unsigned 64-bit hash as in the apply line
(see "Apply once for the full matrix"). A missing export prints `TILE_FILTER plan cache=missing result=error`. A
rejected export prints `TILE_FILTER plan cache=rejected result=error error=<error>`.

The protected list holds `PPSA98515`, the EglantinePS5 app, only. The system apps, the recovery
tools, ShadowMountPlus and the other emulator apps have no title IDs in the repository yet. The
owner must supply them before the list can cover them.

A forwarder folder without a `system_or_core` value in `forwarder.json` does not map by ROM
path. The current forwarder writer does not write that value, so a forwarder tile maps only
through a `tile` line, for example `tile star-fox PPSA99204` (issue #246).
Host tests: `headless/visibility_plan_check.cpp`.

### Protected app follows the sheet (issue #255)

`EDEN_VISIBILITY_PROTECTED_FOLLOW` is read once at start. Off (the default), the rules above hold.

1. With the switch on, a protected app whose tile maps to a matrix game follows the matrix like any other
   tile. Map `PPSA98515` with a catalog line, for example `tile eglantineps5 PPSA98515`.
2. A protected app with no mapped game stays visible with the reason `protected app`.
3. The batch hides the row where the cell is `0`. It shows the row again where the cell is `1` and the
   ownership ledger holds the row (`EDEN_VISIBILITY_OWNERSHIP`, issue #251).
4. The all-users guard: the batch never leaves a protected app hidden for every console user of the plan.
   It counts the rows of the batch after the batch, and the rows of the other users as they are now. When
   no user keeps the app visible, the batch drops every hide row of that app.
5. The apply result line then ends with `protected_refused=<title IDs>`, or `protected_refused=none`.
   This field comes after `unlisted=<count>` of issue #256 when both switches are set. With the switch
   off, the line has no such field.
6. The single-tile `write` and `measure` still refuse `PPSA98515` with `protected_title`.
7. A batch record or an ownership ledger that names a protected app is valid only with the switch on.
   Restore such an operation before you turn the switch off.
8. `EDEN_VISIBILITY_UNLISTED_HIDDEN` (issue #256) never hides a protected app. With this switch on, a
   protected app with a sheet row follows the sheet and is never `unlisted`.

Host tests: `headless/visibility_plan_check.cpp` and `headless/visibility_apply_check.cpp`.

## Fixed allowlist of other title IDs (issue #243)

**Current status.** The allowlist and its host check `headless/visibility_allowlist_check.cpp` exist.
No console session has hidden an allowlisted tile yet.

The write accepts only `PPSA` and `CUSA` title IDs. Some apps that the owner wants to hide have other
IDs. The allowlist is a constant in `headless/visibility_plan.h` (`kAllowlistedTitles`), not a switch:

| Title ID | App |
|---|---|
| `ORBT00001` | Orbit Store |
| `NPXS40075` | Media gallery |
| `NPXS40047` | PlayStation Store |

Rules:

1. With `EDEN_VISIBILITY_ALLOWLIST` off (the default), every ID outside `PPSA` and `CUSA` is refused
   with `bad_title`, as before.
2. With the switch on, the single-tile write and `measure` accept an allowlisted ID in
   `EDEN_VISIBILITY_WRITE_TITLE`. A catalog `native <key> <title ID>` line may name an allowlisted ID,
   so `apply-once` and the `inspect` plan map it like a native game.
3. Every other ID outside `PPSA` and `CUSA` stays refused with `bad_title`.
4. The protected list wins. `PPSA98515` is refused with `protected_title` and stays visible in every plan.
5. A restore reads a single-tile journal or a batch record that holds an allowlisted ID whatever the switch
   says, so a write made with the switch on can still be undone after the switch goes off.

## Single-tile write and restore (issue #208)

**Current status.** The write, the journal and the restore ELF exist, and the host check
`headless/visibility_write_check.cpp` passes. No console session has run the write or the restore.

`EDEN_TILE_FILTER=write` with `EDEN_VISIBILITY_WRITE=1` sets `visible = 0` on one row. The row is
the tile `EDEN_VISIBILITY_WRITE_TITLE` in the table `tbl_iconinfo_<EDEN_VISIBILITY_WRITE_USER>`.
The key column is `titleId`, as in the documented 13.60 layout. Firmware 11.20 has not confirmed
this layout on a console. The write opens the database read-write and never creates a table.

The write runs in this order:

1. It reads the row. It stops unless exactly one row has the key and holds `0` or `1`. A row that
   already holds `0` causes no snapshot, no journal and no write.
2. It takes a `sqlite3_backup` snapshot, `visibility-write-snapshot-<epoch>.db`. It runs
   `integrity_check`, flushes the file and renames it into place.
3. It writes `visibility-write.journal` with the database path, the snapshot path, the table
   suffix, the title ID and the old value. It flushes the file before the write.
4. It runs `BEGIN IMMEDIATE`, then `UPDATE ... SET visible = 0 WHERE titleId = ? AND visible = <old>`.
   It commits only when exactly one row changed. The statement changes no other column.
5. It reads the row back and appends the result to `visibility-write.log`.

The restore ELF `tile-filter-restore.elf` reads `visibility-write.journal` and sets the old value
back. It takes a snapshot first. It leaves the row alone when the row already holds the old value.
It refuses when the row holds neither value. It reads the database path from the journal. Each write
replaces the journal, so one restore undoes the last write only.

With `EDEN_VISIBILITY_JOURNAL_RETIRE` set, a restore that ends with the old value renames the journal to
`visibility-write.journal.retired`. A later restore then finds no journal and writes nothing, so it cannot
undo a change that the owner made after the restore. The rule is off by default. Until the owner sets the
switch, a second restore on the same journal can still undo a later change to the tile.

The writer measurement (issue #237) uses this write and restore. Its procedure and result slots are in
`docs/spikes/0237-app-db-writers.md`.

## Apply once for the full matrix (issue #211)

**Current status.** The pure logic exists in `headless/visibility_apply.h`, and the host check
`headless/visibility_apply_check.cpp` passes. The console adapter exists in `headless/tile_filter/apply_once.cpp`.
Its host check is `headless/visibility_apply_adapter_check.cpp`. The ownership ledger (issue #251) sets
`owned` when `EDEN_VISIBILITY_OWNERSHIP` is on. With the switch off, `owned` stays false and the batch only
hides. No console session has run the ledger.

The adapter reads these switches once at start. All of them are off by default.

| Switch | Meaning |
|---|---|
| `EDEN_TILE_FILTER=apply-once` | Runs `apply-once`. Needs `EDEN_VISIBILITY_APPLY=1`. |
| `EDEN_TILE_FILTER=status` | Prints the rows set per user, the sentinel state and the last recovery record. |
| `EDEN_TILE_FILTER=disable` | Creates the sentinel file `apply-disabled`. |
| `EDEN_TILE_FILTER=restore` | Runs `restore`. Needs `EDEN_TILE_FILTER_OPERATION=<operation>`. |
| `EDEN_TILE_FILTER=restore-all` | Runs `restore --all`. Needs `EDEN_VISIBILITY_APPLY=1` and `EDEN_VISIBILITY_RESTORE_ALL=1`. |
| `EDEN_VISIBILITY_RESTORE_ALL` | Set to `1` to allow `restore-all`. |
| `EDEN_VISIBILITY_APPLY` | Set to `1` to allow the four commands. |
| `EDEN_VISIBILITY_MATRIX_FILE` | The matrix export that `apply-once` reads. |
| `EDEN_VISIBILITY_CSV` | The cache path. The validated matrix is written here. |
| `EDEN_TILE_FILTER_OPERATION` | The operation id that `restore` sets back. |
| `EDEN_VISIBILITY_ALLOWLIST` | Set to `1` to let catalog `native` lines name the fixed allowlist (issue #243). |
| `EDEN_VISIBILITY_OWNERSHIP` | Set to `1` to read and write the ownership ledger `apply-owned.txt` (issue #251). |
| `EDEN_VISIBILITY_PROTECTED_FOLLOW` | Set to `1` to let a mapped protected app follow the matrix (issue #255). |

`apply-once` runs in this order:

1. It validates the matrix export and stops on the first rejected document.
2. It caches the validated export. The batch never reads the network.
3. It plans each managed user's rows. The protected app and unknown rows stay untouched.
4. It stops while the sentinel file exists.
5. It takes the write lock with a bounded timeout of 3 seconds.
6. It observes every planned row. A conflict stops the batch before any write. With `EDEN_VISIBILITY_SKIP_ROW_COUNT` on, a title with no row or with two rows is skipped instead, and the other rows apply.
7. It makes no snapshot and writes nothing when the matrix already holds.
8. It takes a snapshot, then writes the recovery record `eglantineps5-tile-filter-batch 1`.
9. It runs one transaction. It revalidates the rows, changes each row by its old value, then commits.
10. It verifies every row after the commit. A mismatch aborts the batch.
11. With `EDEN_VISIBILITY_OWNERSHIP` on, it writes the ownership ledger before it returns.
12. It checks that the journal mode did not change.

### Ownership ledger (issue #251)

The ledger `apply-owned.txt` in the output directory lists the rows that a committed batch of this filter
changed from visible to hidden. The file starts with the line `eglantineps5-tile-filter-owned 1`. Then it
holds one sorted `<suffix>|<title_id>` row per line, and it ends with the line `end`. The batch writes it
with the same durability as the recovery record: a temporary file, `fsync`, a rename, then an `fsync` of
the directory.

- The batch reads the ledger after it takes the write lock.
- `Observe` reports `owned=true` only for a row that the ledger holds and that is hidden now.
- A matrix that shows an owned row makes the batch set it to `visible=1`. The recovery record journals the change like any other change.
- After the commit and the verify, the batch adds each row it hid and drops each row it showed.
- A row hidden by another writer is not in the ledger, so the batch never shows it (#215).
- `restore <operation>` and `restore --all` drop every row of the restored record from the ledger. This includes a row that already held its old value.
- A missing or corrupt ledger counts as empty, so the batch only hides. The next committed batch replaces a corrupt ledger with its own rows.
- A failed ledger write after the commit gives `result=ledger_failed`. The rows stay committed, and the recovery record still covers them.
- With the switch off, no command reads or writes the ledger. A restore with the switch off leaves the ledger as it is.

`sync`, `watch`, its reconcile tick and `autoload` run apply-once, so they use the ledger when the switch
is on. A row that the filter shows leaves the ledger. When another writer hides it again, the reconcile
tick does not show it again.

The apply, restore and restore-all lines end with the field `ownership=<state>`. The state is `off` with
the switch off, `missing` when the file does not exist, `ok` when it parses, `corrupt` when it does not
parse, and `unread` when the command stopped before the write lock.

The line `TILE_FILTER apply result=<result> revision=<n> changes=<count> noop=<yes|no> snapshot=<path> ownership=<state>`
reports the matrix revision as `<n>`. The payload derives `<n>` from the document content (#247): it is
the 64-bit FNV-1a hash of the canonical matrix identity (the user IDs, then each game key, system and
cell row), printed as an unsigned 64-bit decimal number (0 to 18446744073709551615, never 0). Do
not compare two values by size: a newer document can give a smaller number. The `revision` column of the sheet does not set it. Column
order, row order and user labels do not change it. Any cell, user or game change gives a new value.
A changed document is applied whatever its `revision` column says. An unchanged document gives the
same `<n>`, and its batch takes no snapshot and writes nothing when the rows already hold. See
`docs/VISIBILITY-MATRIX.md`, section "Revision mechanism".

`restore <operation>` plans its changes from the recovery record. It sets back only the rows that
the batch changed. A row that holds neither value is a conflict, and the restore writes nothing for it.
A row hidden before the batch is not in the record, so it keeps its state. A restore into a replaced
database is refused when the record holds the database identity.

`restore --all` reads each batch record in the order the batches ran, and restores the newest first. It
stops at the first record that does not restore. Each batch writes its record to `apply-record-<operation>.txt`
and appends its operation id to `apply-index.txt`. A reconcile write is one batch, so it is one operation.

Provisional decisions, not yet confirmed by the owner:

- Free space is not checked. The console has no `statfs`, so the adapter assumes ample space and relies on the snapshot write to fail on a full disk.
- `status` reads the last recovery record, not the live database.
- `restore` covers only the last recorded batch.
- Snapshots are not pruned yet. Two batches in the same second share one snapshot file name.
- The operation id is `apply-<epoch>`.
- `restore --all` sets a row back to its recorded value. The batch records `from=1` for every row it hides, so a row first seen after a registration returns to `visible=1`. A row with `from=0` comes only from a show of an owned row (issue #251).

Open part of #211: the console run.

### Hide unlisted game tiles (issue #256)

`EDEN_VISIBILITY_UNLISTED_HIDDEN` replaces the allowlist of the foreign `visd` daemon through the sheet.
`visd` hides from the Atari user every game tile that its list does not name, also a game installed later.
With the switch set to that user, the filter does the same from the sheet, and `visd` can stop.

1. Before the batch takes the lock, the store reads the `titleId` of every row of `tbl_iconinfo_<suffix>` for each listed user. `inspect` reads the same rows from its snapshot.
2. A `PPSA` or `CUSA` title ID that no sheet row maps gets the plan row `action=hidden reason=unlisted`.
3. A mapped tile follows the sheet as before. An ambiguous or reused tile stays untouched.
4. System titles (`NPXS`, `ORBT`), the allowlist of #243, the protected apps and a title ID with two rows in the table stay out of the plan.
5. A baseline user and a user that is not listed keep today's plan.
6. The batch hides the rows like any other change, so they enter the ownership ledger. A later sheet row that shows the game shows the row again.

A failed table read stops the batch with `result=observe_failed` before any write. With the switch set,
the apply line ends with the new field `unlisted=<count>`: the number of plan rows hidden for this reason.
Without the switch, the apply line is the same as before.

The native switch is required because a native game of the sheet maps only through its `native` catalog
line; without the switch, every native game would count as unlisted. The ownership switch is required so
that a later sheet row can show a hidden row again.

To stop `visd`, set in `/data/eglantineps5/env.txt`:

```
EDEN_VISIBILITY_NATIVE=1
EDEN_VISIBILITY_OWNERSHIP=1
EDEN_VISIBILITY_UNLISTED_HIDDEN=<Atari user ID>
```

Then run `inspect` with `EDEN_VISIBILITY_PLAN=1` and read the `reason=unlisted` lines before the first
apply. Not yet checked on the console.

## Sync from the sheet (issue #240)

**Current status.** The sync step exists in `headless/tile_filter/sync_once.cpp`, and the host check
`headless/visibility_sync_check.cpp` passes in CI. No console session has run `sync`.

| Switch | Meaning |
|---|---|
| `EDEN_TILE_FILTER=sync` | Runs one sync step, then exits. Needs `EDEN_VISIBILITY_APPLY=1` and `EDEN_TILE_FILTER_FETCH=1`. |
| `EDEN_TILE_FILTER_FETCH` | Set to `1` to allow the fetch. Without it, `sync` does nothing and exits `0`. |
| `EDEN_TILE_FILTER_SHEET_ID`, `EDEN_TILE_FILTER_GID` | The sheet export, as for `fetch` (`docs/TILE_FILTER_FETCH.md`). |
| `EDEN_TILE_FILTER_SHEET_ENDPOINT` | Unset or empty: the export URL. `gviz`: `https://docs.google.com/spreadsheets/d/<id>/gviz/tq?tqx=out:csv&gid=<gid>`, with no redirect (issue #249). Any other value: `sync` and `watch` refuse and exit `2`. |
| `EDEN_VISIBILITY_CSV` | The cache path. `sync` refuses to run without it. |
| `EDEN_VISIBILITY_CATALOG` | The catalog that maps the matrix games to the tiles. `sync` refuses to run without it. |

`EDEN_VISIBILITY_MATRIX_FILE` is not read by `sync`.

One sync step runs in this order:

1. It reads the cache and validates it. A cache that does not validate counts as no cache.
2. It fetches the export once through the sheet client. The client validates the whole document before
   it returns it. With a valid cache, the request carries the `ETag` and `Last-Modified` of the cached
   document as `If-None-Match` and `If-Modified-Since`.
3. It classifies the answer with the poll rules of `headless/visibility_poll.h`: fresh, not modified,
   throttled or failed. A rejected document is a failed fetch.
4. Fresh: it runs apply-once on the fetched document through the adapter. The adapter caches the
   document after its own validation. A document the adapter refuses, for example an invalid one,
   leaves the cache unchanged. A valid document with changed content is always applied, even with
   the same or a lower `revision` column (#247).
5. Failed with a cache: it runs apply-once on the cached matrix through the adapter.
6. Failed with no cache: it writes nothing and does no filtering.
7. Not modified or throttled: it writes nothing and keeps the cached matrix.
8. It prints one line `TILE_FILTER sync kind=<kind> filter=<filter> failure=<failure> status=<status>
   apply=<skipped|fetched|cached> apply_exit=<code> failures=<count> next_delay_ms=<ms>`.

The next fetch waits one poll period (60 seconds, with jitter) after a fresh or not-modified answer. A
throttled answer waits for `Retry-After`, capped at one hour, and at least one poll period, so
`Retry-After: 0` or a past date never starts the next fetch at once (review of #241). It waits one poll
period when the header is absent or invalid. Only a failed fetch advances the backoff: 1 second, doubled after each failure, up to
5 minutes. `sync` runs one step and exits, so it only prints the delay. The watch mode (issue #241) calls
`RunSyncOnce` on a timer with the same state.

Exit codes: the apply-once exit code when apply-once ran, `1` for a failed fetch with no cache, and `0`
for a not-modified or throttled answer.

Provisional decisions, not yet confirmed by the owner:

- A throttled answer does not apply the cached matrix. The spec says only that it keeps the cache.
- The validators live in memory. A one-shot `sync` starts with none, so it never gets a not-modified
  answer. Only the watch mode keeps them between steps.
- The operation id of a sync batch is `apply-<epoch>`, as for apply-once.

**Owner steps on the console (not run).**

1. Prepare a sheet with two users. Hide one game for one user.
2. Set `EDEN_TILE_FILTER=sync`, `EDEN_VISIBILITY_APPLY=1`, `EDEN_TILE_FILTER_FETCH=1`,
   `EDEN_TILE_FILTER_SHEET_ID`, `EDEN_TILE_FILTER_GID`, `EDEN_VISIBILITY_CSV` and
   `EDEN_VISIBILITY_CATALOG` in `/data/eglantineps5/env.txt`.
3. Start `/data/homebrew/PPSA98515/tile-filter.elf` by hand through Ariel `exec`. Wait for exit code `0`.
4. Check that the game is hidden for that user only. Record the `TILE_FILTER sync` line on issue #240.
5. Set `EDEN_TILE_FILTER=0` after the run.

## Watch mode (issue #241)

**Current status.** The loop exists in `headless/tile_filter/watch_loop.cpp`, and the host check
`headless/visibility_watch_check.cpp` passes in CI. It drives the loop with a fake clock, a stub sheet
transport through the real `SheetClient`, and a fixture `app.db`. No console session has run `watch`.

| Switch | Meaning |
|---|---|
| `EDEN_TILE_FILTER=watch` | Repeats the sync step until the sentinel file exists. Needs `EDEN_VISIBILITY_APPLY=1` and `EDEN_TILE_FILTER_FETCH=1`, and the same sheet, cache and catalog switches as `sync`. |
| `EDEN_VISIBILITY_RECONCILE` | Set to `1` to run the reconcile tick. Without it, `watch` only repeats the sync step. |

The loop runs in this order:

1. It prints `TILE_FILTER watch start reconcile=<on|off>`.
2. Before each step, it checks the sentinel file `apply-disabled` in the output directory. The sentinel
   stops the loop. The loop prints `TILE_FILTER watch result=stopped_by_sentinel syncs=<count>
   ticks=<count> conflicts=<count>` and exits `0`. `EDEN_TILE_FILTER=disable` creates the sentinel.
3. When the next fetch is due, it runs one sync step (see "Sync from the sheet"). Each poll draws its
   own jitter. The next fetch waits the delay of that step: 60 seconds with jitter, the failed-fetch
   backoff capped at 5 minutes, or `Retry-After` on a throttled answer, capped at one hour and at least
   one poll period.
4. With reconcile on, when the next tick is due, it runs apply-once on the cached matrix through the
   reconcile ledger and prints `TILE_FILTER watch tick apply=cached apply_exit=<code>
   conflicts=<count>`. Without a valid cache, the tick writes nothing and prints
   `TILE_FILTER watch tick apply=skipped reason=no_cache`.
5. An apply-once of the sync step also goes through the ledger and counts as the tick, so the next
   tick is due 60 seconds later.
6. It sleeps until the next fetch or tick, at most one second at a time, so the sentinel stops the loop
   within about one second.

Each corrective write is one apply-once batch with its own operation id `apply-<epoch>-<pid>-<batch>`,
its own record and its own journal. `<pid>` is the process id of the loop and `<batch>` counts the sync
steps and ticks of the loop from 1, so two batches in the same second keep two ids (review of #241). `restore` and `restore --all` undo it. The loop has no second write path.

A tile that registers after the first apply starts visible for every user (#237). The forwarder folders
are scanned again for each apply-once, so the next tick plans the new tile and hides it for each user
that the matrix hides it from. A tile whose game the matrix does not list stays visible and is not
planned.

A new matrix revision ends every hold and clears the strikes of the ledger, including a persistent
conflict. The revision counts only when apply-once accepts the export.
A revision is a content hash, so a new revision means a different document, not a newer one. The
watch mode has no staleness guard: see `docs/VISIBILITY-MATRIX.md`, section "Revision mechanism".

Provisional decisions, not yet confirmed by the owner:

- A failed fetch with a cache applies the cached matrix at each backoff step, as `sync` does.
- The catalog is read once at start. A change to the catalog needs a restart of the loop.

**Owner steps on the console (not run).**

1. Set the switches of `sync`, `EDEN_TILE_FILTER=watch` and `EDEN_VISIBILITY_RECONCILE=1` in
   `/data/eglantineps5/env.txt`.
2. Start `/data/homebrew/PPSA98515/tile-filter.elf` through Ariel `exec`. Check the
   `TILE_FILTER watch start reconcile=on` line.
3. Register one new tile of a game that the matrix hides for one user. Wait 60 seconds. Check that the
   tile is hidden for that user only.
4. Set `visible = 1` by hand on one hidden row. Wait 60 seconds. Check that the row is hidden again.
5. Run `EDEN_TILE_FILTER=disable`. Check the `TILE_FILTER watch result=stopped_by_sentinel` line in
   `apply.log`. Record the lines on issue #241.
6. Set `EDEN_TILE_FILTER=0` after the run.

To start the watch at boot, use the autoload start with `EDEN_VISIBILITY_AUTOLOAD_WATCH=1` (see
"Autoload rollout").

## Reconcile on a timer (issue #214)

**Current status.** The logic exists in `headless/visibility_reconcile.h`, and the host check
`headless/visibility_reconcile_check.cpp` passes. The watch mode (issue #241) reads
`EDEN_VISIBILITY_RECONCILE` and runs the timer. No console session has run the timer.

The timer runs apply-once inside the watch mode. Each tick does one apply-once, with a period of 60
seconds. The tick is the only trigger. A registration reset, a forwarder sweep, a recreated tile or a
title-ID reuse leaves a drift that the next tick observes. The filter then writes the matrix value
back. Whether registration resets `visible` depends on the measurement in `docs/spikes/0237-app-db-writers.md`.

Bounds:

1. A drift is restored by the tick after it, within 63 seconds: the 60 second period and the 3 second
   write lock timeout.
2. A row written in three ticks in a row is held. The first hold lasts 300 seconds. The second hold
   lasts 600 seconds. A held row is not written, and its drift stays until the hold ends.
3. A row that reaches a third hold is a persistent conflict. The filter stops writing that row until
   the payload restarts. The status record lists it as
   `conflict=<suffix>|<title ID>|persistent_rewrite`.

The hold bounds the number of writes to a row that a writer keeps resetting. A held row misses the
63 second restore bound. Its restore waits for the hold to end.

The retry state lives in memory. A payload restart clears the holds and the persistent conflicts. A new
matrix revision clears them too (issue #241).

## Failure drill (issue #215)

**Current status.** The host check `headless/visibility_drill_check.cpp` exists and passes. It runs the
single-tile write and the restore against a fault-injecting model of `app.db`. No console session has run
the drill. The console drill below is an owner step and has not run.

The host check covers:

1. A process kill after each boundary: snapshot, journal, `BEGIN IMMEDIATE`, update and commit. Each kill
   ends with the test tile visible after the restore, and unrelated rows unchanged. A restore killed after
   each of its boundaries (snapshot, `BEGIN IMMEDIATE`, update, commit and retire) recovers on a second restore.
2. A failed snapshot (disk-full or missing backup), a failed journal write, SQLite contention on
   `BEGIN IMMEDIATE`, and a failed commit. Each leaves every row unchanged.
3. A restore without a backup writes nothing and keeps the journal.
4. A corrupt or truncated journal is refused.
5. The snapshot and the journal exist before the transaction writes the row.
6. A successful restore retires its journal when `EDEN_VISIBILITY_JOURNAL_RETIRE` is set.
7. A restore refuses a journal whose tile row no longer exists, which covers title-ID reuse and a recreated
   tile at the row level.
8. A journal that recorded the database identity refuses a restore into a replaced database file. A
   journal without an identity restores as before. The identity is recorded only when
   `EDEN_VISIBILITY_DB_IDENTITY` is on at write time.
9. A test tile hidden before the write gets no snapshot, no journal and no update. A test tile that
   holds neither value makes the restore refuse, with no update.
10. A restore that hits SQLite contention on `BEGIN IMMEDIATE`, or a failed commit, keeps the row hidden and keeps the journal.
11. A daemon killed after the journal, `BEGIN IMMEDIATE`, the update or the commit is recovered from the
   serialized journal file alone, as the restore ELF reads it. The host model restarts the store and parses
   the text. It does not run the ELF.
12. The write refuses the recovery tool title `PPSA98515`, so the recovery tool stays visible.
13. A corrupt cached matrix does not activate, so no row is written from it.
14. Two tiles that share a title ID go through `Resolve`, `Plan` and apply-once. The apply path never observes
   or writes that title ID, and the other tile still hides.

These checks run against the current logic. They lock the existing behaviour and needed no code change.

The host check does not cover these points, and the console runs must cover them:

- Database replacement on the console: the identity comes from the file system, so only a console run
  shows the replaced file.
- Forwarder recreation and a sweep that resets `visible`: the reconcile section covers the timer, not the
  console run.
- Autoload disabled on the console: the apply-once adapter has a host check (`headless/visibility_apply_adapter_check.cpp`),
  but no console run has checked it with autoload disabled.
- Recovery through the restore ELF after a killed daemon and after a disabled build (owner steps 10 to 17).
- Disk-full and SQLite contention on the console, not in a fixture.

**Decision needed from the owner.** The restore takes a snapshot first, so a disk-full state blocks the
restore. The tile then stays hidden. The spec does not say whether a restore may skip the snapshot when the
disk is full.

**Owner steps on the console (not run).**

1. Set `EDEN_TILE_FILTER=write`, `EDEN_VISIBILITY_WRITE=1`, `EDEN_VISIBILITY_WRITE_USER` and
   `EDEN_VISIBILITY_WRITE_TITLE` in `/data/eglantineps5/env.txt` for the test tile only.
2. Set `EDEN_VISIBILITY_JOURNAL_RETIRE=1` and `EDEN_VISIBILITY_DB_IDENTITY=1` in the same file.
3. Start `/data/homebrew/PPSA98515/tile-filter.elf` by hand through Ariel `exec`. Wait for exit code `0`.
4. Check that the test tile is hidden on the Home screen for the test user.
5. Start `/data/homebrew/PPSA98515/tile-filter-restore.elf` by hand through Ariel `exec`. Wait for exit code `0`.
6. Check that the test tile is visible again. Check that `visibility-write.journal.retired` exists.
7. Start the restore ELF a second time. Check that it refuses with no journal and that the tile stays visible.
8. Set `EDEN_TILE_FILTER=0` and `EDEN_VISIBILITY_WRITE=0` after the run, so the payload stays off by default.
9. Pull `visibility-write.log` and `visibility-write.journal.retired` to the host with FTP. Keep both private.

**Owner steps for a killed daemon (criterion 8, not run).** Use the same env.txt as steps 1 and 2.

10. Start `/data/homebrew/PPSA98515/tile-filter.elf` by hand through Ariel `exec`, with autoload disabled.
11. Reset the console while the write runs, after `visibility-write.journal` appears on the console and before the log shows `commit`.
12. Wait for the console to boot to the Home screen. Check that the test tile is visible or hidden, and note which.
13. Start `/data/homebrew/PPSA98515/tile-filter-restore.elf` by hand through Ariel `exec`. Wait for exit code `0`.
14. Check that the test tile is visible for the test user. Check that `visibility-write.journal.retired` exists.

**Owner steps for a disabled build (criterion 9, not run).** Use the same env.txt as steps 1 and 2.

15. Write the test tile hidden with steps 3 and 4 above.
16. Set `EDEN_TILE_FILTER=0` in env.txt, so the payload stays off, and reboot with autoload disabled.
17. Start `/data/homebrew/PPSA98515/tile-filter-restore.elf` by hand through Ariel `exec`. Wait for exit code `0`. Check that the test tile is visible again.

## Autoload rollout (issue #216)

**Current status.** The start gate exists in `headless/visibility_autoload.h` and its file adapter in
`headless/tile_filter/autoload.h`. The host check `headless/visibility_autoload_check.cpp` passes. The
rollout tool `tools/tile-filter-autoload.py` and its test `tools/test_tile_filter_autoload.py` exist. No
console session has started the payload from the autoloader.

The console autoloader reads `/mnt/usb0/ps5_autoloader/autoload.txt` at boot and starts each payload it
names. The autoloader gives the payload no arguments, so the payload reads its mode from `env.txt`.
`EDEN_TILE_FILTER=autoload` selects the start path. A manual start through Ariel `exec` with the same
`env.txt` runs the same start path.

The start path runs in this order:

1. It stops with exit `0` when `EDEN_VISIBILITY_AUTOLOAD` or `EDEN_VISIBILITY_APPLY` is off.
2. It stops with exit `0` while the sentinel file `apply-disabled` exists. The counter stays unchanged.
3. It reads the counter file `autoload-attempts.txt`. A counter that cannot be read stops the start with
   exit `1`. The file stays unchanged.
4. It stops with exit `1` when the counter has reached `EDEN_VISIBILITY_AUTOLOAD_RETRIES`.
5. It writes the counter plus one before the run, so a start that crashes counts as failed.
6. It runs apply-once, as `EDEN_TILE_FILTER=apply-once` does.
7. A run with exit `0` resets the counter to `0`. A failed run keeps the counter.

### Watch start (issue #252)

`EDEN_VISIBILITY_AUTOLOAD_WATCH` is read once at start. Off, which is the default, the start path above
runs unchanged. On, steps 1 to 5 run unchanged, then the start runs `watch` instead of apply-once:

1. It appends `TILE_FILTER autoload mode=watch` to `autoload.log` after the gate line.
2. It runs `watch` with the switches of `env.txt`: `EDEN_TILE_FILTER_FETCH`, the sheet ID, the gid,
   `EDEN_TILE_FILTER_SHEET_ENDPOINT`, `EDEN_VISIBILITY_CATALOG`, `EDEN_VISIBILITY_CSV`,
   `EDEN_VISIBILITY_OWNERSHIP` and `EDEN_VISIBILITY_RECONCILE`.
3. The first apply of the watch that exits `0`, a sync step or a reconcile tick, resets the counter to
   `0`. A later apply does not write the counter again.
4. A watch that ends before a good apply keeps the counter, so the retry bound still stops a failing
   start. A `watch` that refuses its switches ends with no apply, counts as a failed start, and logs a
   refusal line (see below). With `EDEN_TILE_FILTER_FETCH` off, the watch exits `0` and does nothing.
5. The sentinel `apply-disabled` prevents the start, and it stops a running watch within about one
   second, as in `watch` mode. When the watch ends, the start appends the result line.

A crash after the first good apply leaves the counter at `0`, so the next boot starts again.

The watch hashes the running ELF from the first installed copy that opens, in this order:

1. `tile-filter.elf` under `ps5_autoloader/` on `/mnt/usb0` to `/mnt/usb7`, in port order (`usb0`, `usb1`
   up to `usb7`). The console may mount a drive on any of these ports (issue #299).
2. `/data/homebrew/PPSA98515/tile-filter.elf`, the app folder copy.

When no copy opens, it hashes the path in `argv[0]`. Host check only: a bare `argv[0]` with no directory still starts when an installed copy opens.
Not yet checked on the console: the autoloader passes `argv[0]` as a bare name. The console has not
confirmed this.

The counter and the log `autoload.log` sit in the output directory beside `apply-disabled`. The log has
one `TILE_FILTER autoload gate=<gate> failed_starts=<n> retries=<n>` line per start. A start that runs
adds one `TILE_FILTER autoload result=<ok|failed> exit=<code> counter=<reset|reset_failed|kept>` line.
The gates are `start`, `off`, `sentinel`, `retries_exhausted`, `counter_unreadable` and
`counter_write_failed`.

With `EDEN_VISIBILITY_AUTOLOAD_WATCH` on, every exit `1` or `2` of the watch start names its reason in
one line, `TILE_FILTER autoload refused reason=<name>`. The names are `elf_unhashable`, `endpoint_invalid`,
`unlisted_invalid`, `unlisted_needs_native_ownership`, `cache_unset`, `catalog_unreadable`,
`retries_invalid`, `watch_failed` (an exit `1` or `2` with no named reason), and the gate names above.
Each name is written before the start returns.

Not yet checked on the console: `autoload.log` showed two `gate=start` lines per boot in the owner's
report on #298. The start writes one gate line per process, so a second line means a second launcher
run. The launcher that starts it is not in this repository.

After a stop at the bound, the payload does not start again at the next boot. To start again, fix the
cause, then delete `/data/eglantineps5/tile-filter/autoload-attempts.txt` over FTP. A raised
`EDEN_VISIBILITY_AUTOLOAD_RETRIES` also allows more starts.

### Rollout tool

`tools/tile-filter-autoload.py` edits local copies of `autoload.txt` and `/data/eglantineps5/env.txt`.
It never connects to the console.

- `enable` adds the line `tile-filter.elf` before `orbit_store.elf`, or at the end when that line is
  missing. It writes `EDEN_TILE_FILTER=autoload`, `EDEN_VISIBILITY_AUTOLOAD=1` and
  `EDEN_VISIBILITY_APPLY=1`. `--retries <n>` also writes `EDEN_VISIBILITY_AUTOLOAD_RETRIES`. It warns
  for each of `EDEN_VISIBILITY_CATALOG`, `EDEN_VISIBILITY_MATRIX_FILE` and `EDEN_VISIBILITY_CSV` that
  the file does not set.
- `enable --watch` also writes `EDEN_VISIBILITY_AUTOLOAD_WATCH=1`, and `enable --no-watch` writes `0`.
  Without either option, the switch stays as it is. With the watch on, the tool warns for each of
  `EDEN_VISIBILITY_CATALOG`, `EDEN_VISIBILITY_CSV`, `EDEN_TILE_FILTER_FETCH`,
  `EDEN_TILE_FILTER_SHEET_ID` and `EDEN_TILE_FILTER_GID` that the file does not set.
- `disable` removes the payload line and writes `EDEN_VISIBILITY_AUTOLOAD=0`. `EDEN_VISIBILITY_APPLY`
  stays as it is.
- Both commands remove `EDEN_VISIBILITY_MEASURE`, `EDEN_VISIBILITY_MEASURE_CASE`,
  `EDEN_VISIBILITY_MEASURE_DELAY_S` and `EDEN_VISIBILITY_MEASURE_DETACH` from `env.txt`, so the console
  does not start a measurement.
- `--check` writes nothing and exits `1` when a file would change. A second `enable` changes nothing.

Assumption, not yet checked on the console: the autoloader takes a payload name relative to its own
folder, as the other lines do. The tool therefore writes `tile-filter.elf`, and the ELF must sit in
`/mnt/usb0/ps5_autoloader/`. `--elf` sets another name.

**Owner steps on the console (not run).** Spec #195 allows the autoload only after every spike passes.

1. Copy `build/tile-filter/tile-filter.elf` to `/mnt/usb0/ps5_autoloader/` over FTP.
2. Pull `/mnt/usb0/ps5_autoloader/autoload.txt` and `/data/eglantineps5/env.txt` over FTP.
3. Run `python3 tools/tile-filter-autoload.py enable --autoload autoload.txt --env env.txt --check`.
   Read the planned changes and the warnings.
4. Run the same command without `--check`. Push both files back over FTP.
5. Restart the console and run the jailbreak. Read `/data/eglantineps5/tile-filter/autoload.log` and
   `apply.log` through Ariel `cat`.
6. To check the bound, make the start fail, for example with an unreadable matrix file. Restart until
   `autoload.log` shows `gate=retries_exhausted`.
7. To check the sentinel, set `EDEN_TILE_FILTER=disable` and start the payload by hand through Ariel
   `exec`. Set `EDEN_TILE_FILTER=autoload` again. Restart and find `gate=sentinel` in `autoload.log`.
   Delete `apply-disabled` over FTP after the check.
8. Check that system apps, recovery tools, ShadowMountPlus and the emulator apps stay visible and
   launchable for each user.
9. To roll back, run the tool with `disable`, push both files and restart.
10. Watch start (issue #252): run the tool with `enable --watch`, push both files and restart. Check
    `gate=start` and `mode=watch` in `autoload.log` and `TILE_FILTER watch start` in `apply.log`.
    Edit the sheet. Check that the edit takes effect within two poll periods.
