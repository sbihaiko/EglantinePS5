#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host check of the tile filter inspect evidence (issue #203, Spike 2 of spec #195).

The host check reads a snapshot of the console's app.db and reports the schema of every
per-user icon table. The fixtures here are synthetic SQLite databases built by the test;
no console dump is used.
"""

import hashlib
import importlib.util
import json
import pathlib
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
SCRIPT = HERE / "tile_filter_inspect.py"
SCRATCH = ROOT / ".scratch"

SURFACES = {
    "home": {"reads_tables": True, "evidence": "tile hidden on Home after visible=0"},
    "library": {"reads_tables": True, "evidence": "tile hidden in library after visible=0"},
    "search": {"reads_tables": True, "evidence": "tile hidden in search after visible=0"},
    "recent": {"reads_tables": True, "evidence": "tile hidden in recent after visible=0"},
}


def load_module():
    spec = importlib.util.spec_from_file_location("tile_filter_inspect", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def build_fixture(path):
    connection = sqlite3.connect(path)
    connection.executescript(
        """
        PRAGMA user_version = 7;
        PRAGMA application_id = 1234;
        CREATE TABLE tbl_user (
            user_id INTEGER PRIMARY KEY,
            suffix TEXT NOT NULL
        );
        INSERT INTO tbl_user (user_id, suffix) VALUES (1001, '1'), (1002, '2');
        CREATE TABLE tbl_other (
            id INTEGER PRIMARY KEY,
            note TEXT
        );
        CREATE TABLE tbl_iconinfo_1 (
            titleId TEXT PRIMARY KEY,
            visible INTEGER NOT NULL DEFAULT 1 CHECK (visible IN (0, 1)),
            dispLocation INTEGER NOT NULL DEFAULT 0,
            conceptId TEXT,
            groupId TEXT,
            CONSTRAINT uq_icon UNIQUE (titleId, conceptId)
        );
        CREATE TABLE tbl_iconinfo_2 (
            title_id TEXT PRIMARY KEY,
            visible INTEGER NOT NULL,
            dispLocation INTEGER,
            concept_id TEXT,
            group_name TEXT,
            parent_id INTEGER REFERENCES tbl_other(id)
        );
        CREATE UNIQUE INDEX idx_icon2_title ON tbl_iconinfo_2(title_id);
        CREATE TRIGGER trg_iconinfo_1_visible AFTER UPDATE OF visible ON tbl_iconinfo_1
        BEGIN
            SELECT RAISE(IGNORE);
        END;
        INSERT INTO tbl_iconinfo_1 (titleId, visible, dispLocation, conceptId, groupId)
            VALUES ('PPSA99200', 1, 0, 'C1', 'G1'),
                   ('PPSA99201', 0, 0, 'C2', 'G1'),
                   ('PPSA99202', 1, 1, 'C3', 'G2');
        INSERT INTO tbl_iconinfo_2 (title_id, visible, dispLocation, concept_id, group_name)
            VALUES ('T1', 1, 0, 'C4', 'G3'),
                   ('T2', 1, 0, 'C5', 'G3');
        """
    )
    connection.commit()
    connection.close()


class TileFilterInspectTest(unittest.TestCase):
    def setUp(self):
        SCRATCH.mkdir(exist_ok=True)
        self.directory = pathlib.Path(tempfile.mkdtemp(prefix="tile-filter-", dir=SCRATCH))
        self.addCleanup(shutil.rmtree, self.directory, ignore_errors=True)
        self.snapshot = self.directory / "app-snapshot.db"
        build_fixture(self.snapshot)

    def report(self, surfaces=None):
        module = load_module()
        return module.inspect_snapshot(str(self.snapshot), surfaces)

    def test_report_lists_master_table_info_constraints_and_triggers(self):
        report = self.report()
        self.assertEqual(report["schema"], "tile-filter-inspect/1")
        self.assertTrue(report["snapshot"]["read_only"])
        self.assertEqual(report["snapshot"]["integrity"], "ok")
        self.assertEqual(report["snapshot"]["user_version"], 7)
        self.assertEqual(report["snapshot"]["application_id"], 1234)
        master = {(row["type"], row["name"]): row for row in report["sqlite_master"]}
        self.assertIn(("table", "tbl_iconinfo_1"), master)
        self.assertIn(("table", "tbl_iconinfo_2"), master)
        self.assertIn(("index", "idx_icon2_title"), master)
        self.assertIn(("trigger", "trg_iconinfo_1_visible"), master)
        self.assertIn("CREATE TABLE tbl_iconinfo_1", master[("table", "tbl_iconinfo_1")]["sql"])
        tables = {table["name"]: table for table in report["tables"]}
        icon = tables["tbl_iconinfo_1"]
        info = {column["name"]: column for column in icon["table_info"]}
        self.assertEqual(list(info), ["titleId", "visible", "dispLocation", "conceptId", "groupId"])
        self.assertEqual(info["titleId"]["pk"], 1)
        self.assertEqual(info["visible"]["type"], "INTEGER")
        self.assertEqual(info["visible"]["notnull"], 1)
        self.assertEqual(info["visible"]["dflt_value"], "1")
        self.assertEqual(info["dispLocation"]["notnull"], 1)
        constraints = icon["constraints"]
        self.assertEqual(constraints["primary_key"], ["titleId"])
        self.assertIn("visible", constraints["not_null"])
        self.assertIn("dispLocation", constraints["not_null"])
        self.assertIn("visible IN (0, 1)", constraints["check"])
        self.assertIn("CONSTRAINT uq_icon UNIQUE (titleId, conceptId)",
                      constraints["table_constraints"])
        self.assertTrue(any(
            entry["columns"] == ["titleId", "conceptId"] and entry["origin"] == "u"
            for entry in constraints["unique"]), constraints["unique"])
        self.assertTrue(any(
            entry["name"] == "idx_icon2_title" and entry["columns"] == ["title_id"]
            and entry["unique"] for entry in tables["tbl_iconinfo_2"]["constraints"]["indexes"]))
        foreign = tables["tbl_iconinfo_2"]["constraints"]["foreign_keys"]
        self.assertEqual(len(foreign), 1)
        self.assertEqual(foreign[0]["from"], ["parent_id"])
        self.assertEqual(foreign[0]["to_table"], "tbl_other")
        self.assertEqual(foreign[0]["to"], ["id"])
        triggers = {trigger["name"]: trigger for trigger in report["triggers"]}
        self.assertIn("trg_iconinfo_1_visible", triggers)
        self.assertIn("AFTER UPDATE OF visible", triggers["trg_iconinfo_1_visible"]["sql"])
        self.assertEqual(triggers["trg_iconinfo_1_visible"]["table"], "tbl_iconinfo_1")
        self.assertEqual(icon["row_count"], 3)

    def test_report_names_managed_users_suffixes_row_keys_cardinality_and_visible(self):
        report = self.report()
        icons = report["icon_tables"]
        self.assertEqual(icons["suffixes"], ["1", "2"])
        users = {entry["suffix"]: entry for entry in icons["users"]}
        self.assertEqual(set(users), {"1", "2"})
        first = users["1"]
        self.assertEqual(first["table"], "tbl_iconinfo_1")
        self.assertEqual(first["user_id"], 1001)
        self.assertEqual(first["key_columns"], ["titleId"])
        self.assertEqual(first["row_count"], 3)
        self.assertEqual(first["row_keys"], ["PPSA99200", "PPSA99201", "PPSA99202"])
        self.assertEqual({row["key"]: row["visible"] for row in first["rows"]},
                         {"PPSA99200": 1, "PPSA99201": 0, "PPSA99202": 1})
        self.assertEqual(first["visible_values"],
                         [{"value": 0, "count": 1}, {"value": 1, "count": 2}])
        self.assertEqual(first["preserved_columns"], ["dispLocation", "conceptId", "groupId"])
        self.assertEqual(first["missing_documented"], [])
        second = users["2"]
        self.assertEqual(second["table"], "tbl_iconinfo_2")
        self.assertEqual(second["user_id"], 1002)
        self.assertEqual(second["key_columns"], ["title_id"])
        self.assertEqual(second["row_count"], 2)
        self.assertEqual({row["key"]: row["visible"] for row in second["rows"]},
                         {"T1": 1, "T2": 1})
        self.assertEqual(second["visible_values"], [{"value": 1, "count": 2}])
        self.assertEqual(second["preserved_columns"],
                         ["dispLocation", "concept_id", "group_name"])
        self.assertEqual(icons["differences_from_13_60"], [])
        directory = {entry["table"]: entry for entry in icons["user_directory"]}
        self.assertEqual(directory["tbl_user"]["rows"],
                         [{"user_id": 1001, "suffix": "1"}, {"user_id": 1002, "suffix": "2"}])

    def test_report_flags_differences_from_13_60_layout(self):
        other = self.directory / "diff.db"
        connection = sqlite3.connect(other)
        connection.executescript(
            """
            CREATE TABLE tbl_user (user_id INTEGER PRIMARY KEY, suffix TEXT);
            INSERT INTO tbl_user (user_id, suffix) VALUES (2001, '3'), (2002, '4');
            CREATE TABLE tbl_iconinfo_3 (
                id INTEGER PRIMARY KEY,
                dispLocation INTEGER
            );
            INSERT INTO tbl_iconinfo_3 (id, dispLocation) VALUES (1, 0);
            """
        )
        connection.commit()
        connection.close()
        report = load_module().inspect_snapshot(str(other))
        differences = report["icon_tables"]["differences_from_13_60"]
        self.assertTrue(any("8" not in item and "visible" in item and "tbl_iconinfo_3" in item
                            for item in differences), differences)
        self.assertTrue(any("suffix 4" in item or "2002" in item for item in differences),
                        differences)
        self.assertTrue(any("concept" in item for item in differences), differences)
        self.assertTrue(any("group" in item for item in differences), differences)

        empty = self.directory / "empty.db"
        sqlite3.connect(empty).close()
        empty_report = load_module().inspect_snapshot(str(empty))
        self.assertTrue(any("tbl_iconinfo" in item
                            for item in empty_report["icon_tables"]["differences_from_13_60"]))

    def test_report_records_home_library_search_and_recent_surfaces(self):
        report = self.report(SURFACES)
        self.assertEqual(set(report["surfaces"]), {"home", "library", "search", "recent"})
        for name, expected in SURFACES.items():
            self.assertEqual(report["surfaces"][name]["reads_tables"], True)
            self.assertEqual(report["surfaces"][name]["evidence"], expected["evidence"])
            self.assertEqual(report["surfaces"][name]["status"], "recorded")
        unrecorded = self.report()
        for name in ("home", "library", "search", "recent"):
            self.assertIsNone(unrecorded["surfaces"][name]["reads_tables"])
            self.assertEqual(unrecorded["surfaces"][name]["status"], "not recorded")
        with self.assertRaises(ValueError):
            self.report({"home": {"reads_tables": True, "evidence": "x"}})

    def test_cli_writes_report_and_leaves_snapshot_unchanged(self):
        before = hashlib.sha256(self.snapshot.read_bytes()).hexdigest()
        surfaces_file = self.directory / "surfaces.json"
        surfaces_file.write_text(json.dumps(SURFACES))
        output = self.directory / "report.json"
        result = subprocess.run(
            [sys.executable, "-B", str(SCRIPT), str(self.snapshot),
             "--surfaces", str(surfaces_file), "--out", str(output)],
            capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(hashlib.sha256(self.snapshot.read_bytes()).hexdigest(), before)
        report = json.loads(output.read_text())
        self.assertEqual(report["snapshot"]["sha256"], before)
        self.assertEqual(report["icon_tables"]["suffixes"], ["1", "2"])
        self.assertTrue(report["surfaces"]["home"]["reads_tables"])
        other = subprocess.run(
            [sys.executable, "-B", str(SCRIPT), str(self.directory / "missing.db")],
            capture_output=True, text=True)
        self.assertNotEqual(other.returncode, 0)
        self.assertIn("missing.db", other.stderr)

    def test_build_pins_and_switch_are_pinned_and_off_by_default(self):
        deps = json.loads((ROOT / "tools" / "deps.json").read_text())
        sqlite = next(item for item in deps["items"] if item["name"] == "sqlite-amalgamation")
        self.assertEqual(sqlite["url"],
                         "https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip")
        self.assertEqual(sqlite["sha256"],
                         "c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782")
        makefile = (ROOT / "headless" / "tile_filter" / "Makefile").read_text()
        for flag in ("-DSQLITE_THREADSAFE=0", "-DSQLITE_OMIT_LOAD_EXTENSION=1",
                     "-DSQLITE_TEMP_STORE=3", "-DSQLITE_DQS=0"):
            self.assertIn(flag, makefile)
        build = (ROOT / "tools" / "build-tile-filter.sh").read_text()
        self.assertIn("d16663a4682aed21b2e595c68d94758b94c1efba655636093cf18f12b4c1df5a", build)
        self.assertIn("3.55.0", build)
        switch = (ROOT / "headless" / "tile_filter" / "switch.h").read_text()
        self.assertIn('"EDEN_TILE_FILTER"', switch)
        self.assertIn('"inspect"', switch)
        source = (ROOT / "headless" / "tile_filter" / "inspect.cpp").read_text()
        self.assertIn("SQLITE_OPEN_READONLY", source)
        self.assertIn("sqlite3_backup_init", source)
        self.assertIn("sqlite3_backup_step", source)
        self.assertIn("sqlite3_backup_finish", source)
        self.assertIn("SQLITE_DONE", source)
        self.assertIn("sqlite3_db_readonly", source)
        main = (ROOT / "headless" / "tile_filter" / "main.cpp").read_text()
        self.assertEqual(main.count('std::getenv("EDEN_TILE_FILTER")'), 1)


if __name__ == "__main__":
    unittest.main()
