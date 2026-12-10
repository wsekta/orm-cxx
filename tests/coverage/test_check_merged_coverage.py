"""Behavioral tests for the cross-backend LCOV gate."""

import subprocess
import sys
from pathlib import Path
import shutil
import unittest
from uuid import uuid4


SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "check_merged_coverage.py"


class MergedCoverageTests(unittest.TestCase):
    def setUp(self):
        scratch = Path(__file__).resolve().parents[2] / "build" / "coverage-script-tests"
        scratch.mkdir(parents=True, exist_ok=True)
        self.root = scratch / str(uuid4())
        self.root.mkdir()
        self.addCleanup(shutil.rmtree, self.root)
        (self.root / "src").mkdir()
        (self.root / "src" / "example.cpp").write_text("line 1\nline 2\n", encoding="utf-8")
        self.sqlite = self.root / "sqlite.lcov"
        self.postgresql = self.root / "postgresql.lcov"
        self.output = self.root / "merged.lcov"

    def report(self, path, prefix, hits):
        path.write_text(
            f"TN:\nSF:{prefix}/src/example.cpp\n"
            + "".join(f"DA:{line},{count}\n" for line, count in hits.items())
            + "end_of_record\n",
            encoding="utf-8",
        )

    def run_gate(self, reports=None, sqlserver_report=None):
        return subprocess.run(
            [
                sys.executable,
                str(SCRIPT),
                *(str(report) for report in (reports or [self.sqlite, self.postgresql])),
                *(["--sqlserver-report", str(sqlserver_report)] if sqlserver_report else []),
                "--source-root",
                str(self.root),
                "--output",
                str(self.output),
            ],
            capture_output=True,
            text=True,
            check=False,
        )

    def test_complementary_hits_merge_across_different_prefixes(self):
        self.report(self.sqlite, "/builder/one", {1: 2, 2: 0})
        self.report(self.postgresql, "/builder/two", {1: 0, 2: 1})
        result = self.run_gate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2/2 (0 missing)", result.stdout)
        self.assertIn("SF:src/example.cpp", self.output.read_text(encoding="utf-8"))

    def test_shared_miss_fails_and_is_written_to_merged_report(self):
        self.report(self.sqlite, "/builder/one", {1: 1, 2: 0})
        self.report(self.postgresql, "/builder/two", {1: 1, 2: 0})
        result = self.run_gate()
        self.assertEqual(result.returncode, 1)
        self.assertIn("src/example.cpp:2", result.stdout)
        self.assertIn("DA:2,0", self.output.read_text(encoding="utf-8"))

    def test_module_sources_merge_across_windows_and_unix_prefixes(self):
        (self.root / "modules").mkdir()
        (self.root / "modules" / "orm.cppm").write_text("export module orm;\n", encoding="utf-8")
        self.sqlite.write_text("SF:C:\\builder\\modules\\orm.cppm\nDA:1,0\nend_of_record\n", encoding="utf-8")
        self.postgresql.write_text("SF:/builder/modules/orm.cppm\nDA:1,1\nend_of_record\n", encoding="utf-8")
        result = self.run_gate()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("SF:modules/orm.cppm", self.output.read_text(encoding="utf-8"))

    def test_missing_input_fails(self):
        self.report(self.sqlite, "/builder/one", {1: 1})
        result = self.run_gate()
        self.assertEqual(result.returncode, 1)
        self.assertIn("is missing", result.stderr)

    def test_empty_input_fails(self):
        self.report(self.sqlite, "/builder/one", {1: 1})
        self.postgresql.write_text("", encoding="utf-8")
        result = self.run_gate()
        self.assertEqual(result.returncode, 1)
        self.assertIn("is empty", result.stderr)

    def test_unrelated_source_path_fails(self):
        self.report(self.sqlite, "/builder/one", {1: 1})
        self.postgresql.write_text("SF:/external/vendor.cpp\nDA:1,1\nend_of_record\n", encoding="utf-8")
        result = self.run_gate()
        self.assertEqual(result.returncode, 1)
        self.assertIn("outside this checkout", result.stderr)

    def test_four_independent_backends_contribute_unique_lines(self):
        reports = [self.root / f"backend-{index}.lcov" for index in range(4)]
        for index, report in enumerate(reports):
            self.report(report, f"/builder/{index}", {line: int(line == index + 1) for line in range(1, 5)})
        result = self.run_gate(reports)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("4/4 (0 missing)", result.stdout)

    def test_single_core_report_is_valid(self):
        self.report(self.sqlite, "/core", {1: 1, 2: 3})
        result = self.run_gate([self.sqlite])
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_a_missing_fourth_report_cannot_be_silently_omitted(self):
        reports = [self.root / f"backend-{index}.lcov" for index in range(4)]
        for report in reports[:3]:
            self.report(report, "/builder", {1: 1})
        result = self.run_gate(reports)
        self.assertEqual(result.returncode, 1)
        self.assertIn("is missing", result.stderr)

    def test_sqlserver_shared_lines_merge_and_its_adapter_stays_in_its_own_report(self):
        sqlserver_source = self.root / "src/database/sqlserver/Native.cpp"
        sqlserver_source.parent.mkdir(parents=True)
        sqlserver_source.write_text("experimental\n", encoding="utf-8")
        self.report(self.sqlite, "/legacy", {1: 1, 2: 0})
        sqlserver = self.root / "sqlserver.lcov"
        experimental = "SF:/builder/src/database/sqlserver/Native.cpp\nDA:1,0\nend_of_record\n"
        sqlserver.write_text("SF:/builder/src/example.cpp\nDA:2,1\nend_of_record\n" + experimental, encoding="utf-8")
        result = self.run_gate([self.sqlite], sqlserver)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2/2 (0 missing)", result.stdout)
        self.assertNotIn("Native.cpp", self.output.read_text(encoding="utf-8"))
        self.assertIn(experimental, sqlserver.read_text(encoding="utf-8"))

    def test_sqlserver_supplement_does_not_hide_shared_or_legacy_misses(self):
        shared_source = self.root / "src/database/sqlserver_common.cpp"
        shared_source.parent.mkdir()
        shared_source.write_text("shared\n", encoding="utf-8")
        self.report(self.sqlite, "/legacy", {1: 1, 2: 0})
        sqlserver = self.root / "sqlserver.lcov"
        sqlserver.write_text("SF:/builder/src/database/sqlserver_common.cpp\nDA:1,0\nend_of_record\n", encoding="utf-8")
        result = self.run_gate([self.sqlite], sqlserver)
        self.assertEqual(result.returncode, 1)
        self.assertIn("src/example.cpp:2", result.stdout)
        self.assertIn("src/database/sqlserver_common.cpp:1", result.stdout)

    def test_missing_empty_or_experimental_only_sqlserver_supplement_fails(self):
        sqlserver_source = self.root / "src/database/sqlserver/Native.cpp"
        sqlserver_source.parent.mkdir(parents=True)
        sqlserver_source.write_text("experimental\n", encoding="utf-8")
        self.report(self.sqlite, "/legacy", {1: 1, 2: 1})
        sqlserver = self.root / "sqlserver.lcov"
        inputs = ((None, "is missing"), ("", "is empty"),
                  ("SF:/builder/src/database/sqlserver/Native.cpp\nDA:1,1\nend_of_record\n", "no shared sources"))
        for contents, expected in inputs:
            if contents is not None:
                sqlserver.write_text(contents, encoding="utf-8")
            with self.subTest(expected=expected):
                result = self.run_gate([self.sqlite], sqlserver)
                self.assertEqual(result.returncode, 1)
                self.assertIn(expected, result.stderr)


if __name__ == "__main__":
    unittest.main()
