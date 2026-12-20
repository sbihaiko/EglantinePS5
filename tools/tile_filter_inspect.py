#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read-only host check of a tile filter app.db snapshot (issue #203, Spike 2).

  python3 -B tools/tile_filter_inspect.py SNAPSHOT [--out REPORT.json] [--surfaces FILE]

The snapshot is opened read-only. The report lists sqlite_master, PRAGMA table_info,
constraints and triggers for every table, then the per-user icon tables
(tbl_iconinfo_<suffix>): the managed user, suffix, row keys, cardinality and visible values,
and the differences from the documented 13.60 layout (spec #195). The four surface slots
(home, library, search, recent) record the console surface evidence passed with --surfaces.
"""

import argparse
import hashlib
import json
import os
import pathlib
import re
import sqlite3
import sys
import urllib.parse

SCHEMA = "tile-filter-inspect/1"
SURFACES = ("home", "library", "search", "recent")
DOCUMENTED_KEY = "title id row key"
DOCUMENTED_COLUMNS = ("visible", "dispLocation", "concept", "group")
ICON_TABLE = re.compile(r"^tbl_iconinfo_(.+)$", re.IGNORECASE)
USER_TABLE = re.compile(r"(^|_)(user|users|userinfo|account|accounts)($|_)", re.IGNORECASE)
KEY_CANDIDATES = ("titleid", "title_id", "conceptid", "concept_id", "id", "key")
ID_LIKE = re.compile(
    r"^(id|uid|user|userid|user_id|suffix|slot|ordinal|index|number|account_id|accountid|uuid)$"
    r"|_id$", re.IGNORECASE)
NAME_LIKE = re.compile(r"(name|nick|mail|alias|display)", re.IGNORECASE)
SUFFIX_COLUMNS = ("suffix", "slot", "ordinal", "index", "number")
USER_ID_COLUMNS = ("user_id", "userid", "uid", "id")


def quote(name):
    return '"' + name.replace('"', '""') + '"'


def json_value(value):
    if isinstance(value, bytes):
        return {"hex": value.hex()}
    return value


def value_sort_key(value):
    if value is None:
        return (0, "")
    if isinstance(value, bool):
        return (1, str(value))
    if isinstance(value, (int, float)):
        return (2, value)
    if isinstance(value, str):
        return (3, value)
    return (4, json.dumps(value, sort_keys=True))


def literal_sort_key(value):
    return json.dumps(value, sort_keys=True)


def split_sql_items(body):
    """Top-level comma-separated items, keeping quoted strings and comments intact."""
    items = []
    current = []
    depth = 0
    quote_char = None
    index = 0
    while index < len(body):
        char = body[index]
        if quote_char is not None:
            current.append(char)
            if quote_char == "]":
                if char == "]":
                    quote_char = None
            elif char == quote_char:
                if index + 1 < len(body) and body[index + 1] == quote_char:
                    current.append(body[index + 1])
                    index += 1
                else:
                    quote_char = None
            index += 1
            continue
        if char in ("'", '"', "`"):
            quote_char = char
            current.append(char)
            index += 1
            continue
        if char == "[":
            quote_char = "]"
            current.append(char)
            index += 1
            continue
        if char == "-" and index + 1 < len(body) and body[index + 1] == "-":
            end = body.find("\n", index)
            end = len(body) if end < 0 else end
            current.append(body[index:end])
            index = end
            continue
        if char == "/" and index + 1 < len(body) and body[index + 1] == "*":
            end = body.find("*/", index + 2)
            end = len(body) if end < 0 else end + 2
            current.append(body[index:end])
            index = end
            continue
        if char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
        if char == "," and depth == 0:
            items.append("".join(current).strip())
            current = []
        else:
            current.append(char)
        index += 1
    tail = "".join(current).strip()
    if tail:
        items.append(tail)
    return [item for item in items if item]


def table_body(sql):
    """The inside of the top-level parentheses of CREATE TABLE, or None."""
    if not sql:
        return None
    start = sql.find("(")
    if start < 0:
        return None
    depth = 0
    quote_char = None
    index = start
    while index < len(sql):
        char = sql[index]
        if quote_char is not None:
            if quote_char == "]":
                if char == "]":
                    quote_char = None
            elif char == quote_char:
                if index + 1 < len(sql) and sql[index + 1] == quote_char:
                    index += 1
                else:
                    quote_char = None
            index += 1
            continue
        if char in ("'", '"', "`"):
            quote_char = char
        elif char == "[":
            quote_char = "]"
        elif char == "(":
            depth += 1
        elif char == ")":
            depth -= 1
            if depth == 0:
                return sql[start + 1:index]
        index += 1
    return None


def check_expressions(sql):
    """Every CHECK (...) expression in a CREATE TABLE statement, with balanced parentheses."""
    if not sql:
        return []
    found = []
    pattern = re.compile(r"\bCHECK\s*\(", re.IGNORECASE)
    for match in pattern.finditer(sql):
        start = match.end() - 1
        depth = 0
        quote_char = None
        index = start
        while index < len(sql):
            char = sql[index]
            if quote_char is not None:
                if quote_char == "]":
                    if char == "]":
                        quote_char = None
                elif char == quote_char:
                    if index + 1 < len(sql) and sql[index + 1] == quote_char:
                        index += 1
                    else:
                        quote_char = None
                index += 1
                continue
            if char in ("'", '"', "`"):
                quote_char = char
            elif char == "[":
                quote_char = "]"
            elif char == "(":
                depth += 1
            elif char == ")":
                depth -= 1
                if depth == 0:
                    found.append(sql[start + 1:index].strip())
                    break
            index += 1
    return found


def constraints_for(connection, table, sql):
    columns = connection.execute("PRAGMA table_info({})".format(quote(table))).fetchall()
    primary_key = [row[1] for row in sorted(
        (row for row in columns if row[5] > 0), key=lambda row: row[5])]
    not_null = [row[1] for row in columns if row[3]]
    indexes = []
    unique = []
    for seq, name, is_unique, origin, partial in connection.execute(
            "PRAGMA index_list({})".format(quote(table))).fetchall():
        info = connection.execute("PRAGMA index_info({})".format(quote(name))).fetchall()
        index_columns = [row[2] for row in sorted(info, key=lambda row: row[0])]
        entry = {
            "name": name,
            "unique": bool(is_unique),
            "origin": origin,
            "partial": bool(partial),
            "columns": index_columns,
        }
        indexes.append(entry)
        if is_unique:
            unique.append({
                "columns": index_columns,
                "origin": origin,
                "index": name,
            })
    foreign_keys = []
    grouped = {}
    for row in connection.execute("PRAGMA foreign_key_list({})".format(quote(table))).fetchall():
        # id, seq, table, from, to, on_update, on_delete, match
        key = (row[0], row[2], row[5], row[6], row[7])
        grouped.setdefault(key, []).append(row)
    for key in sorted(grouped):
        rows = sorted(grouped[key], key=lambda row: row[1])
        foreign_keys.append({
            "id": key[0],
            "to_table": key[1],
            "from": [row[3] for row in rows],
            "to": [row[4] for row in rows],
            "on_update": key[2],
            "on_delete": key[3],
            "match": key[4],
        })
    body = table_body(sql)
    clauses = []
    if body is not None:
        for item in split_sql_items(body):
            if re.match(r"^(CONSTRAINT|PRIMARY\s+KEY|UNIQUE|CHECK|FOREIGN\s+KEY)\b",
                        item, re.IGNORECASE):
                clauses.append(re.sub(r"\s+", " ", item))
    return {
        "primary_key": primary_key,
        "not_null": not_null,
        "unique": unique,
        "check": check_expressions(sql),
        "foreign_keys": foreign_keys,
        "indexes": indexes,
        "table_constraints": clauses,
    }


def key_columns_for(table_info, table):
    primary = [row["name"] for row in sorted(
        (row for row in table_info if row["pk"] > 0), key=lambda row: row["pk"])]
    if primary:
        return primary, primary
    names = {row["name"].lower(): row["name"] for row in table_info}
    for candidate in KEY_CANDIDATES:
        if candidate in names:
            return [names[candidate]], [names[candidate]]
    return ["rowid"], None


def read_rows(connection, table, table_info, key_columns, visible_column):
    column_names = [row["name"] for row in table_info]
    selected = []
    key_exprs = []
    if key_columns == ["rowid"]:
        key_exprs = ["rowid"]
        selected.append("rowid")
    else:
        for key in key_columns:
            selected.append(quote(key))
            key_exprs.append(key)
    visible_expr = None
    if visible_column is not None:
        visible_expr = quote(visible_column)
        selected.append(visible_expr)
    query = "SELECT {} FROM {}".format(", ".join(selected), quote(table))
    rows = []
    for raw in connection.execute(query).fetchall():
        key_values = [json_value(raw[i]) for i in range(len(key_exprs))]
        visible = json_value(raw[len(key_exprs)]) if visible_expr is not None else None
        key = key_values[0] if len(key_values) == 1 else key_values
        rows.append({"key": key, "visible": visible, "_sort": literal_sort_key(key)})
    rows.sort(key=lambda row: row["_sort"])
    for row in rows:
        del row["_sort"]
    return rows, column_names


def inspect_snapshot(snapshot_path, surfaces=None):
    path = pathlib.Path(snapshot_path)
    if not path.is_file():
        raise FileNotFoundError("snapshot not found: {}".format(path))
    surfaces_section = normalize_surfaces(surfaces)
    data = path.read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    uri = "file:{}?mode=ro".format(urllib.parse.quote(str(path.resolve()), safe="/:"))
    connection = sqlite3.connect(uri, uri=True)
    try:
        connection.execute("PRAGMA query_only = ON")
        integrity_rows = connection.execute("PRAGMA integrity_check").fetchall()
        integrity = "; ".join(str(row[0]) for row in integrity_rows)
        if integrity != "ok":
            raise RuntimeError("snapshot integrity_check failed: {}".format(integrity))
        user_version = connection.execute("PRAGMA user_version").fetchone()[0]
        application_id = connection.execute("PRAGMA application_id").fetchone()[0]
        page_size = connection.execute("PRAGMA page_size").fetchone()[0]
        page_count = connection.execute("PRAGMA page_count").fetchone()[0]
        journal_mode = connection.execute("PRAGMA journal_mode").fetchone()[0]
        master = []
        for row in connection.execute(
                "SELECT type, name, tbl_name, rootpage, sql FROM sqlite_master "
                "ORDER BY type, name"):
            master.append({
                "type": row[0],
                "name": row[1],
                "tbl_name": row[2],
                "rootpage": row[3],
                "sql": row[4],
            })
        tables = []
        table_map = {}
        for table_name in [row["name"] for row in master if row["type"] == "table"]:
            sql = connection.execute(
                "SELECT sql FROM sqlite_master WHERE type='table' AND name=?", (table_name,)
            ).fetchone()[0]
            table_info = []
            for row in connection.execute(
                    "PRAGMA table_info({})".format(quote(table_name))).fetchall():
                # cid, name, type, notnull, dflt_value, pk
                table_info.append({
                    "cid": row[0],
                    "name": row[1],
                    "type": row[2],
                    "notnull": row[3],
                    "dflt_value": json_value(row[4]),
                    "pk": row[5],
                })
            triggers = [
                {"name": row["name"], "sql": row["sql"]}
                for row in master
                if row["type"] == "trigger" and row["tbl_name"] == table_name
            ]
            row_count = connection.execute(
                "SELECT COUNT(*) FROM {}".format(quote(table_name))).fetchone()[0]
            entry = {
                "name": table_name,
                "sql": sql,
                "table_info": table_info,
                "constraints": constraints_for(connection, table_name, sql),
                "triggers": triggers,
                "row_count": row_count,
            }
            tables.append(entry)
            table_map[table_name] = entry
        triggers = [
            {"name": row["name"], "table": row["tbl_name"], "sql": row["sql"]}
            for row in master if row["type"] == "trigger"
        ]
        icon_tables = inspect_icon_tables(connection, table_map)
    finally:
        connection.close()
    return {
        "schema": SCHEMA,
        "snapshot": {
            "path": str(path),
            "sha256": digest,
            "size_bytes": len(data),
            "sqlite_version": sqlite3.sqlite_version,
            "integrity": integrity,
            "read_only": True,
            "user_version": user_version,
            "application_id": application_id,
            "page_size": page_size,
            "page_count": page_count,
            "journal_mode": journal_mode,
        },
        "sqlite_master": master,
        "tables": tables,
        "triggers": triggers,
        "icon_tables": icon_tables,
        "surfaces": surfaces_section,
    }


def normalize_surfaces(surfaces):
    if surfaces is None:
        return {
            name: {"reads_tables": None, "evidence": "", "status": "not recorded"}
            for name in SURFACES
        }
    if not isinstance(surfaces, dict) or set(surfaces) != set(SURFACES):
        raise ValueError("surfaces evidence must name exactly: {}".format(", ".join(SURFACES)))
    result = {}
    for name in SURFACES:
        entry = surfaces[name]
        if (not isinstance(entry, dict) or not isinstance(entry.get("reads_tables"), bool)
                or not isinstance(entry.get("evidence"), str) or not entry["evidence"].strip()):
            raise ValueError("surfaces evidence for {!r} needs reads_tables (bool) and "
                             "non-empty evidence".format(name))
        result[name] = {
            "reads_tables": entry["reads_tables"],
            "evidence": entry["evidence"],
            "status": "recorded",
        }
    return result


def inspect_icon_tables(connection, table_map):
    differences = []
    suffixes = []
    icon_names = {}
    base_table = None
    for name in sorted(table_map):
        if name.lower() == "tbl_iconinfo":
            base_table = name
            continue
        match = ICON_TABLE.match(name)
        if match:
            suffix = match.group(1)
            suffixes.append(suffix)
            icon_names[suffix] = name
    suffixes.sort(key=lambda value: (0, int(value), value) if value.isdigit()
                  else (1, 0, value))
    directory_tables = []
    directory_rows = []
    for name in sorted(table_map):
        lower = name.lower()
        if lower.startswith("sqlite_") or ICON_TABLE.match(name) or lower == "tbl_iconinfo":
            continue
        if not USER_TABLE.search(lower):
            continue
        table = table_map[name]
        id_columns = [column["name"] for column in table["table_info"]
                      if ID_LIKE.match(column["name"]) and not NAME_LIKE.search(column["name"])]
        rows = []
        if id_columns:
            selected = ", ".join(quote(column) for column in id_columns)
            for raw in connection.execute(
                    "SELECT {} FROM {}".format(selected, quote(name))).fetchall():
                row = {column: json_value(value) for column, value in zip(id_columns, raw)}
                rows.append(row)
                directory_rows.append((name, row))
        directory_tables.append({
            "table": name,
            "id_columns": id_columns,
            "rows": rows,
            "row_count": table["row_count"],
        })
    matched_rows = set()

    def match_directory_user(suffix):
        preferred = None
        for table_name, row in directory_rows:
            for column in SUFFIX_COLUMNS:
                for key, value in row.items():
                    if key.lower() == column and str(value) == suffix:
                        return table_name, row
            for key, value in row.items():
                if str(value) == suffix:
                    if preferred is None:
                        preferred = (table_name, row)
        return preferred

    def user_id_of(table_name, row):
        for candidate in USER_ID_COLUMNS:
            for key, value in row.items():
                if key.lower() == candidate:
                    return value
        for key, value in row.items():
            if key.lower() in SUFFIX_COLUMNS:
                continue
            return value
        return None

    users = []
    for suffix in suffixes:
        table_name = icon_names[suffix]
        table = table_map[table_name]
        table_info = [{"name": column["name"], "pk": column["pk"],
                       "type": column["type"]} for column in table["table_info"]]
        column_names = [column["name"] for column in table["table_info"]]
        lowered = {name.lower(): name for name in column_names}
        visible_column = lowered.get("visible")
        found = match_directory_user(suffix)
        user_id = None
        if found is not None:
            matched_rows.add((found[0], literal_sort_key(found[1])))
            user_id = user_id_of(*found)
        key_columns, _ = key_columns_for(table_info, table_name)
        if key_columns == ["rowid"] and table["sql"] and "WITHOUT ROWID" in table["sql"].upper():
            key_columns = []
        missing = []
        if visible_column is None:
            missing.append("visible")
        if "displocation" not in lowered:
            missing.append("dispLocation")
        if not any("concept" in name.lower() for name in column_names):
            missing.append("concept")
        if not any("group" in name.lower() for name in column_names):
            missing.append("group")
        for item in missing:
            differences.append("{} is missing documented column {}".format(table_name, item))
        preserved = []
        if "displocation" in lowered:
            preserved.append(lowered["displocation"])
        for kind in ("concept", "group"):
            for name in column_names:
                if kind in name.lower():
                    preserved.append(name)
        if not key_columns:
            differences.append("{} has no row key column".format(table_name))
            rows = []
            row_count = table["row_count"]
        else:
            rows, _ = read_rows(connection, table_name, table["table_info"], key_columns,
                                visible_column)
            row_count = table["row_count"]
            keys = [literal_sort_key(row["key"]) for row in rows]
            if len(set(keys)) != len(keys):
                differences.append("{} has duplicate row keys".format(table_name))
        counts = {}
        for row in rows:
            marker = literal_sort_key(row["visible"])
            if marker not in counts:
                counts[marker] = {"value": row["visible"], "count": 0}
            counts[marker]["count"] += 1
        visible_values = sorted(counts.values(), key=lambda item: value_sort_key(item["value"]))
        users.append({
            "suffix": suffix,
            "table": table_name,
            "user_id": user_id,
            "key_columns": key_columns,
            "visible_column": visible_column,
            "row_count": row_count,
            "row_keys": [row["key"] for row in rows],
            "rows": rows,
            "visible_values": visible_values,
            "columns": column_names,
            "preserved_columns": preserved,
            "missing_documented": missing,
        })
    if not suffixes:
        differences.append("no tbl_iconinfo_<user> table found")
    for table_name, row in directory_rows:
        if (table_name, literal_sort_key(row)) in matched_rows:
            continue
        suffix_values = [str(value) for key, value in row.items()
                         if key.lower() in SUFFIX_COLUMNS]
        possible_suffix = suffix_values[0] if suffix_values else None
        if possible_suffix is not None and possible_suffix in icon_names:
            continue
        user_label = user_id_of(table_name, row)
        if user_label is None:
            user_label = row
        if possible_suffix is not None:
            differences.append(
                "user {} (suffix {}) has no {} table".format(
                    user_label, possible_suffix, "tbl_iconinfo_" + possible_suffix))
        else:
            differences.append("user {} has no matching tbl_iconinfo_<user> table".format(
                user_label))
    return {
        "baseline_13_60": {
            "pattern": "tbl_iconinfo_<user>",
            "documented_columns": list(DOCUMENTED_COLUMNS),
            "documented_key": DOCUMENTED_KEY,
        },
        "base_table": base_table,
        "suffixes": suffixes,
        "users": users,
        "user_directory": directory_tables,
        "differences_from_13_60": differences,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description="Report the schema of a tile filter app.db snapshot.")
    parser.add_argument("snapshot", help="path to the app.db snapshot pulled from the console")
    parser.add_argument("--out", help="write the JSON report to this file instead of stdout")
    parser.add_argument("--surfaces", help="JSON file with the home, library, search and recent "
                                           "surface evidence")
    args = parser.parse_args(argv)
    try:
        surfaces = None
        if args.surfaces:
            surfaces = json.loads(pathlib.Path(args.surfaces).read_text())
        report = inspect_snapshot(args.snapshot, surfaces)
    except FileNotFoundError as error:
        print("tile-filter inspect: {}".format(error), file=sys.stderr)
        return 1
    except (OSError, sqlite3.Error, RuntimeError, ValueError, json.JSONDecodeError) as error:
        print("tile-filter inspect: {}".format(error), file=sys.stderr)
        return 1
    text = json.dumps(report, indent=2) + "\n"
    if args.out:
        pathlib.Path(args.out).write_text(text)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
