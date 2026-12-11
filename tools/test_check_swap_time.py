#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of tools/check-swap-time.py against the fixture logs in fixtures/swap-time/."""

import pathlib
import subprocess
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parent
SCRIPT = HERE / "check-swap-time.py"
FIXTURES = HERE.parent / "fixtures" / "swap-time"


def run(name, *extra):
    return subprocess.run([sys.executable, "-B", str(SCRIPT), str(FIXTURES / name), *extra],
                          capture_output=True, text=True)


class CheckSwapTime(unittest.TestCase):
    def test_good_log_passes(self):
        done = run("good.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertIn("EDEN_SWAP_TIME", done.stdout)

    def test_missing_line_fails(self):
        done = run("missing.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("missing", done.stderr + done.stdout)

    def test_malformed_line_fails(self):
        done = run("malformed.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("malformed", done.stderr + done.stdout)

    def test_stage_sum_outside_five_percent_fails(self):
        done = run("mismatch.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("5%", done.stderr + done.stdout)

    def test_memo_fields_pass(self):
        done = run("memo.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_stale_memo_fails(self):
        done = run("memo-stale.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("stale", done.stderr + done.stdout)

    def test_some_memo_fields_missing_fails(self):
        done = run("memo-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("malformed", done.stderr + done.stdout)

    def test_recover_fields_pass(self):
        done = run("recover.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_some_recover_fields_missing_fails(self):
        done = run("recover-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("recover_lock_cuts", done.stderr + done.stdout)

    def test_pack_fields_pass(self):
        done = run("memo-pack.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_one_pack_field_missing_fails(self):
        done = run("memo-pack-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("memo_pack_late", done.stderr + done.stdout)

    def test_more_late_than_defers_fails(self):
        done = run("memo-pack-more.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("more than", done.stderr + done.stdout)

    def test_hold_and_plan_fields_pass(self):
        done = run("hold.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_some_hold_fields_missing_fails(self):
        done = run("hold-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("pack_hold_p99_us", done.stderr + done.stdout)

    def test_p99_hold_more_than_max_fails(self):
        done = run("hold-inverted.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("more than", done.stderr + done.stdout)

    def test_some_plan_fields_missing_fails(self):
        done = run("plan-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("plan_hit_units", done.stderr + done.stdout)

    def test_unit_map_fields_pass(self):
        done = run("dirty.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_one_unit_map_field_missing_fails(self):
        done = run("dirty-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("unit_map_written", done.stderr + done.stdout)

    def test_unit_map_counts_with_the_switch_off_fail(self):
        done = run("dirty-off-counts.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("unit_map_on=0", done.stderr + done.stdout)

    def test_unit_map_fields_with_the_switch_off_pass(self):
        # With the switch off the map keeps nothing: a real off log has 0 in all three counts,
        # and exactly that log passes (the doc says "both 0 with the switch off").
        done = run("dirty-off.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_a_unit_map_count_that_decreases_fails(self):
        # The unit-map counts are session-monotonic, like data_writes: the line never resets them,
        # so a count below the line before is a defect in the log or the build.
        done = run("dirty-decrease.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("unit_map_reused", done.stderr + done.stdout)
        self.assertIn("not monotonic", done.stderr + done.stdout)

    def test_a_line_without_unit_map_fields_passes(self):
        done = run("dirty-none.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_fresh_store_markers_pass(self):
        done = run("last-hit-fresh.log",
                   "--index", str(FIXTURES / "last-hit-index-empty.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-empty.bin"))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_store_with_hits_markers_pass(self):
        done = run("last-hit-hits.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-hits.bin"))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_older_format_index_passes(self):
        done = run("last-hit-older.log", "--index", str(FIXTURES / "last-hit-index.bin"))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_missing_marker_fails(self):
        done = run("last-hit-hits.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-short.bin"))
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("missing marker", done.stderr + done.stdout)

    def test_marker_ahead_of_session_fails(self):
        done = run("last-hit-hits.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-ahead.bin"))
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("ahead of session", done.stderr + done.stdout)

    def test_malformed_session_reports_only_malformed(self):
        done = run("last-hit-malformed-session.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-hits.bin"))
        output = done.stderr + done.stdout
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("malformed", output)
        self.assertNotIn("missing session", output)

    def test_two_reports_of_one_session_pass(self):
        done = run("last-hit-two-reports.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-hits.bin"))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_two_reports_check_the_earlier_session(self):
        done = run("last-hit-two-sessions.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-two-sessions.bin"))
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("ahead of session 3", done.stderr + done.stdout)

    def test_marker_file_longer_than_index_fails(self):
        done = run("last-hit-hits.log",
                   "--index", str(FIXTURES / "last-hit-index.bin"),
                   "--last-hit", str(FIXTURES / "last-hit-long.bin"))
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("more markers than index", done.stderr + done.stdout)

    def test_log_before_new_fields_keeps_its_verdict(self):
        done = run("good.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertEqual(done.stdout.strip(),
                         "%s: EDEN_SWAP_TIME lines are present and well formed" % (FIXTURES / "good.log"))

    def test_reconciled_new_fields_pass(self):
        done = run("reconciled.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_bytes_mismatch_fails(self):
        done = run("bytes-mismatch.log")
        output = done.stderr + done.stdout
        self.assertNotEqual(done.returncode, 0, done.stdout)
        for name in ("hash_bytes", "found_bytes", "append_bytes", "zero_bytes"):
            self.assertIn(name, output)

    def test_some_new_fields_missing_fails(self):
        done = run("new-fields-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("frame_alloc_wait_ms", done.stderr + done.stdout)

    def test_malformed_new_field_fails(self):
        done = run("new-field-malformed.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("fsyncs", done.stderr + done.stdout)
        self.assertIn("malformed", done.stderr + done.stdout)

    def test_frame_field_not_whole_ms_fails(self):
        done = run("frame-fraction.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("frame_fault_read_ms", done.stderr + done.stdout)

    def test_denied_fields_apart_fail(self):
        done = run("denied-apart.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("denied_bytes", done.stderr + done.stdout)

    def test_growing_byte_counters_pass(self):
        done = run("bytes-monotonic.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_byte_counter_decrease_fails(self):
        done = run("bytes-decrease.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("monotonic", done.stderr + done.stdout)

    def test_every_fixture_has_a_test(self):
        source = pathlib.Path(__file__).read_text(encoding="utf-8")
        uncovered = [path.name for path in sorted(FIXTURES.iterdir())
                     if '"%s"' % path.name not in source]
        self.assertEqual(uncovered, [])

    def test_filtered_copy_passes(self):
        done = run("copy-filtered.log", "--last-hit", str(FIXTURES / "copy-hot.bin"))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_copy_with_unhit_unit_fails(self):
        done = run("copy-filtered.log", "--last-hit", str(FIXTURES / "copy-zero-hot.bin"))
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("filter", done.stderr + done.stdout)

    def test_copy_out_of_last_hit_order_fails(self):
        done = run("copy-filtered.log", "--last-hit", str(FIXTURES / "copy-unordered.bin"))
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("last-hit order", done.stderr + done.stdout)

    def test_full_store_copy_at_cap_passes(self):
        done = run("copy-full-store.log", "--last-hit", str(FIXTURES / "copy-full.bin"))
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_copy_past_cap_fails(self):
        done = run("copy-over-cap.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("over cap", done.stderr + done.stdout)

    def test_copy_skipped_without_start_over_passes(self):
        for name in ("copy-skipped-missing.log", "copy-skipped-malformed.log", "copy-skipped-future.log"):
            with self.subTest(name=name):
                done = run(name)
                self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_copy_skip_with_unknown_reason_fails(self):
        done = run("copy-skipped-unknown.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("skipped", done.stderr + done.stdout)

    def test_failed_copy_that_names_failure_passes(self):
        done = run("copy-failed.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_failed_copy_without_failure_fails(self):
        done = run("copy-failed-unnamed.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("unnamed failure", done.stderr + done.stdout)

    def test_two_copy_lines_fail(self):
        done = run("copy-twice.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("one copy per launch", done.stderr + done.stdout)

    def test_copy_size_and_time_pass(self):
        done = run("copy-report.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_some_copy_report_fields_missing_fails(self):
        done = run("copy-report-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("copy_ms", done.stderr + done.stdout)

    def test_copy_bytes_not_units_of_a_slot_fails(self):
        done = run("copy-report-size.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("copy_bytes", done.stderr + done.stdout)

    def test_hit_rate_and_growth_pass(self):
        done = run("hit-report.log")
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)

    def test_some_hit_report_fields_missing_fails(self):
        done = run("hit-report-partial.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("store_growth_mib", done.stderr + done.stdout)

    def test_hit_rate_over_100_fails(self):
        done = run("hit-report-over.log")
        self.assertNotEqual(done.returncode, 0, done.stdout)
        self.assertIn("hash_hit_pct", done.stderr + done.stdout)


if __name__ == "__main__":
    unittest.main()
