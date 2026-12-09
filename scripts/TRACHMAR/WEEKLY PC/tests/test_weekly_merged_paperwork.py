import io
import os
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / "03WEEKLYMERGED.py"
PAPERWORK_DIR = r"C:\Users\JCox\Desktop\PPWK Temp"
SUFFIXES = ("PresortReports.pdf", "TT.pdf", "PT.pdf")


class WeeklyMergedPaperworkTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.weekly_base = self.root / "WEEKLY PC"
        self.job_input = self.weekly_base / "JOB" / "INPUT"
        self.job_output = self.weekly_base / "JOB" / "OUTPUT"
        self.paperwork = self.root / "PPWK Temp"
        for directory in (self.job_input, self.job_output, self.paperwork / "SENT"):
            directory.mkdir(parents=True)

        (self.job_input / "FHK_WEEKLY.csv").write_text(
            "UNIQUE ID,hoh_guardian_name,member_address1\n100,Example Name,10 Main St\n",
            encoding="utf-8",
        )
        (self.job_output / "TM WEEKLYPCEXP.csv").write_text(
            "UNIQUE ID,Pallet Number\n100,1\n", encoding="utf-8"
        )
        (self.job_output / "MOVE UPDATES.csv").write_text(
            "Full Name,Address Line 1,Address Line 2,City State ZIP Code\n",
            encoding="utf-8",
        )
        for suffix in SUFFIXES:
            (self.paperwork / f"TM WPC_{suffix}").write_bytes(suffix.encode("ascii"))

    def run_merge(self, *mail_class, month="11", week="11"):
        join = os.path.join
        rename = os.rename

        def join_fixture_paths(base, *parts):
            if base == PAPERWORK_DIR:
                base = self.paperwork
            return join(base, *parts)

        def rename_fixture_files(source, destination):
            for name in (source, destination):
                self.assertTrue(Path(name).is_relative_to(self.root), name)
            return rename(source, destination)

        output = io.StringIO()
        with (
            patch.dict(os.environ, {
                "GOJI_TM_BASE_PATH": str(self.weekly_base),
                "GOJI_PCEXP_STABILITY_CHECKS": "2",
                "GOJI_PCEXP_STABILITY_INTERVAL_SECONDS": "0.01",
                "GOJI_PCEXP_STABILITY_TIMEOUT_SECONDS": "5",
            }),
            patch.object(sys, "argv", [str(SCRIPT), "61002", month, week, *mail_class]),
            patch.object(os.path, "join", join_fixture_paths),
            patch.object(os, "rename", rename_fixture_files),
            redirect_stdout(output),
        ):
            runpy.run_path(str(SCRIPT), run_name="__main__")
        return output.getvalue()

    def test_standard_renames_all_three_in_place_and_can_be_rerun(self):
        for _ in range(2):
            output = self.run_merge("STANDARD")
            self.assertNotIn("Bulk Mailer paperwork not found", output)
            for suffix in SUFFIXES:
                destination = self.paperwork / f"61002 TM WPC 1111_{suffix}"
                self.assertEqual(destination.read_bytes(), suffix.encode("ascii"))
                self.assertFalse((self.paperwork / f"TM WPC_{suffix}").exists())
            self.assertEqual(list((self.paperwork / "SENT").iterdir()), [])

    def test_other_class_and_older_launcher_leave_paperwork_alone(self):
        for args in (("FIRST CLASS",), ()):
            with self.subTest(args=args):
                self.run_merge(*args)
                self.assertEqual(
                    {path.name for path in self.paperwork.glob("*.pdf")},
                    {f"TM WPC_{suffix}" for suffix in SUFFIXES},
                )

    def test_conflict_and_missing_file_are_reported_and_other_pdf_is_renamed(self):
        preserved = self.paperwork / "61002 TM WPC 0407_TT.pdf"
        preserved.write_bytes(b"prior paperwork")
        (self.paperwork / "TM WPC_PT.pdf").unlink()

        output = self.run_merge("STANDARD", month="04", week="07")

        self.assertIn("61002 TM WPC 0407_TT.pdf already exists", output)
        self.assertIn("Bulk Mailer paperwork not found:", output)
        self.assertIn("TM WPC_PT.pdf", output)
        self.assertEqual(preserved.read_bytes(), b"prior paperwork")
        self.assertEqual((self.paperwork / "TM WPC_TT.pdf").read_bytes(), b"TT.pdf")
        self.assertTrue((self.paperwork / "61002 TM WPC 0407_PresortReports.pdf").is_file())
        self.assertTrue((self.job_output / "FHK Weekly_Merged.csv").is_file())

    def test_failed_merge_leaves_paperwork_alone(self):
        (self.job_input / "FHK_WEEKLY.csv").unlink()

        with self.assertRaises(SystemExit) as error:
            self.run_merge("STANDARD")

        self.assertEqual(error.exception.code, 1)
        self.assertEqual(
            {path.name for path in self.paperwork.glob("*.pdf")},
            {f"TM WPC_{suffix}" for suffix in SUFFIXES},
        )
