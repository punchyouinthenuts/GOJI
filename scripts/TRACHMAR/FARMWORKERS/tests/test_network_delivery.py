import contextlib
from datetime import datetime
import importlib.util
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile


SCRIPT_PATH = Path(__file__).resolve().parents[1] / "02 POST PROCESS.py"
OUTPUT_NAME = "12345 FARMWORKERS (SORTED).csv"


class NetworkDeliveryTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.work = self.root / "data"
        self.work.mkdir()
        self.network = self.root / "network"
        self.network.mkdir()
        self.basket = self.root / "basket"
        self.archive = self.root / "archive"
        (self.work / "FARMWORKERS.csv").write_text("MATCHID\n001\n", encoding="utf-8")
        (self.work / "NOT MAILED.csv").write_text("MATCHID\n", encoding="utf-8")
        (self.work / "FARMWORKERS (SORTED).csv").write_text(
            "Endorsement Line,ZIP Code\nTEST,01234\n", encoding="utf-8"
        )
        spec = importlib.util.spec_from_file_location("farmworkers_post_process", SCRIPT_PATH)
        self.process = importlib.util.module_from_spec(spec)
        # The script ensures the canonical automation root exists at import time.
        with patch("os.makedirs"), contextlib.redirect_stdout(io.StringIO()):
            spec.loader.exec_module(self.process)
        self.addCleanup(self.process.cleanup_tmp)
        self.process.MOVE_BASKET = self.basket
        self.clock = self.enterContext(patch.object(self.process, "datetime"))
        self.clock.now.return_value = datetime(2026, 12, 10, 9)

    def network_data(self, year):
        trachmar = self.network / f"{year}_SrcFiles" / "T" / "Trachmar"
        return trachmar / "12345_FARMWORKERS" / "HP Indigo" / "DATA"

    def run_process(self, quarter, mailing_year, mode):
        args = [
            str(SCRIPT_PATH), "12345", quarter, str(mailing_year), "--mode", mode,
            "--work-dir", str(self.work), "--archive-root", str(self.archive),
            "--network-base", str(self.network),
        ]
        stdout = io.StringIO()
        with patch.object(sys, "argv", args), contextlib.redirect_stdout(stdout):
            self.process.main()
        return stdout.getvalue()

    def run_final(self, quarter, mailing_year, destination):
        stdout = self.run_process(quarter, mailing_year, "prearchive")
        self.assertIn(
            f"=== NAS_FOLDER_PATH ===\n{destination}\n=== END_NAS_FOLDER_PATH ===\n",
            stdout,
        )
        self.assertEqual(
            (destination / OUTPUT_NAME).read_bytes(),
            (self.work / OUTPUT_NAME).read_bytes(),
        )

    def test_creates_production_year_folder_for_next_year_job(self):
        self.run_final("1ST", 2027, self.network_data(2026))
        self.assertFalse(self.network_data(2027).exists())

    def test_uses_production_year_when_both_job_folders_exist(self):
        production = self.network_data(2026)
        mailing = self.network_data(2027)
        production.mkdir(parents=True)
        mailing.mkdir(parents=True)
        (mailing / OUTPUT_NAME).write_bytes(b"earlier delivery attempt")
        self.run_final("2ND", 2027, production)
        self.assertEqual((mailing / OUTPUT_NAME).read_bytes(), b"earlier delivery attempt")

    def test_uses_new_production_year_for_previous_year_job(self):
        self.clock.now.return_value = datetime(2027, 1, 1)
        mailing = self.network_data(2026)
        mailing.mkdir(parents=True)
        self.run_final("4TH", 2026, self.network_data(2027))
        self.assertFalse((mailing / OUTPUT_NAME).exists())

    def test_same_mailing_and_production_year(self):
        self.run_final("4TH", 2026, self.network_data(2026))

    def test_archive_uses_mailing_year_and_quarter(self):
        destination = self.network_data(2026)
        self.run_final("1ST", 2027, destination)
        self.run_process("1ST", 2027, "archive")
        with zipfile.ZipFile(self.archive / "12345_1ST2027.zip") as archive:
            self.assertEqual(archive.read(OUTPUT_NAME), (destination / OUTPUT_NAME).read_bytes())

    def test_unavailable_network_uses_local_basket(self):
        self.network.rmdir()
        self.run_final("1ST", 2027, self.basket)


if __name__ == "__main__":
    unittest.main()
