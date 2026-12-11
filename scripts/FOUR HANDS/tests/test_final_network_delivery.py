import contextlib
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile
from datetime import date


SCRIPT_PATH = Path(__file__).resolve().parents[1] / "02 FINAL PROCESS.py"
SPEC = importlib.util.spec_from_file_location("four_hands_final", SCRIPT_PATH)
FINAL = importlib.util.module_from_spec(SPEC)
with contextlib.redirect_stdout(io.StringIO()):
    SPEC.loader.exec_module(FINAL)

BRAND = "BRAND"
HOSPITALITY = "HOSPITALITY"
JOB = "12345"
PRODUCTION_YEAR = 2026
JOB_YEAR = "2027"


class FinalNetworkDeliveryTests(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        work = root / "Automation"
        self.nas = root / "Network"
        self.ppwk = root / "PPWK Temp"
        self.buskro = root / "MOVE TO BUSKRO"
        self.ppwk.mkdir()
        self.buskro.mkdir()
        self.manifest = work / ".goji_fourhands_state.json"
        self.archive = work / "ARCHIVE"
        job_folder = self.nas / f"{PRODUCTION_YEAR}_SrcFiles" / "F" / "Four Hands" / f"{JOB}_LookBookLabels"
        self.data_dir = job_folder / "HP Indigo" / "DATA"
        brand_output = work / BRAND / "OUTPUT"
        hosp_output = work / HOSPITALITY / "OUTPUT"
        self.sources = {
            BRAND: brand_output / "FOUR HANDS (B).csv",
            HOSPITALITY: hosp_output / "FOUR HANDS (H).csv",
        }
        self.enterContext(patch.multiple(
            FINAL, create=True, BASE_DIR=work, MANIFEST_FILE=self.manifest,
            ARCHIVE_DIR=self.archive, FOUR_HANDS_NAS_BASE=self.nas,
            BRAND_DIR=brand_output.parent, HOSP_DIR=hosp_output.parent,
            BRAND_OUTPUT_DIR=brand_output, HOSP_OUTPUT_DIR=hosp_output,
            BRAND_SOURCE=self.sources[BRAND], HOSP_SOURCE=self.sources[HOSPITALITY],
            PRIMARY_DEST=self.ppwk, FALLBACK_DEST=self.buskro, temp_files_created=[],
        ))
        clock = self.enterContext(patch.object(FINAL, "date"))
        clock.today.return_value = date(PRODUCTION_YEAR, 12, 10)

    def prepare(self, versions):
        for version in versions:
            source = self.sources[version]
            source.parent.mkdir(parents=True)
            source.write_bytes(self.content(version))
        self.manifest.write_text(json.dumps({
            "job_number": JOB, "drop_number": "1", "versions_present": list(versions),
            "versions_complete": [], "outputs": {},
        }), encoding="utf-8")

    def content(self, version):
        return f"version\r\n{version}\r\n".encode()

    def output_name(self, version):
        return f"{JOB} FOUR HANDS ({version[0]}) D1_1.csv"

    def run_final(self, version, expected_exit=0):
        stdout = io.StringIO()
        args = [str(SCRIPT_PATH), JOB, "1", JOB_YEAR, "NOV", "1", version]
        with patch.object(sys, "argv", args), contextlib.redirect_stdout(stdout):
            exit_code = FINAL.main()
        self.assertEqual(exit_code, expected_exit, stdout.getvalue())
        self.assertEqual(list(self.ppwk.iterdir()), [])
        self.assertEqual(list(self.buskro.iterdir()), [])
        return stdout.getvalue()

    def assert_finished(self, stdout, versions):
        marker = f"=== FH_DATA_PATH ===\n{self.data_dir}\n=== END_FH_DATA_PATH ===\n"
        self.assertEqual(stdout.count(marker), 1, stdout)
        self.assertFalse(self.manifest.exists())
        self.assertFalse((self.nas / f"{JOB_YEAR}_SrcFiles").exists())
        self.assertEqual({path.name for path in self.data_dir.iterdir()},
                         {self.output_name(version) for version in versions})
        archive_path = next(self.archive.glob("*.zip"))
        marker_letters = "".join(v[0] for v in (BRAND, HOSPITALITY) if v in versions)
        self.assertTrue(archive_path.name.startswith(f"{JOB} FOUR HANDS {marker_letters}D1_"))
        with zipfile.ZipFile(archive_path) as archive:
            for version in versions:
                name = self.output_name(version)
                self.assertEqual((self.data_dir / name).read_bytes(), self.content(version))
                self.assertEqual(archive.read(f"{version}/OUTPUT/{name}"), self.content(version))

    def check_both_versions(self, first, second):
        self.prepare([first, second])
        self.assertNotIn("FH_DATA_PATH", self.run_final(first))
        self.assertEqual(list(self.archive.iterdir()), [])
        self.assertTrue(self.manifest.exists())
        self.assertEqual((self.data_dir / self.output_name(first)).read_bytes(), self.content(first))
        self.assert_finished(self.run_final(second), [first, second])

    def test_brand_then_hospitality(self):
        self.check_both_versions(BRAND, HOSPITALITY)

    def test_hospitality_then_brand(self):
        self.check_both_versions(HOSPITALITY, BRAND)

    def test_brand_only(self):
        self.prepare([BRAND])
        self.assert_finished(self.run_final(BRAND), [BRAND])

    def test_hospitality_only(self):
        self.prepare([HOSPITALITY])
        self.assert_finished(self.run_final(HOSPITALITY), [HOSPITALITY])

    def test_completes_job_with_legacy_hospitality_delivery(self):
        self.prepare([HOSPITALITY, BRAND])
        previous_output = self.sources[HOSPITALITY].with_name(self.output_name(HOSPITALITY))
        previous_output.write_bytes(self.content(HOSPITALITY))
        manifest = json.loads(self.manifest.read_text(encoding="utf-8"))
        manifest["versions_complete"] = [HOSPITALITY]
        manifest["outputs"][HOSPITALITY] = str(previous_output)
        self.manifest.write_text(json.dumps(manifest), encoding="utf-8")
        self.assert_finished(self.run_final(BRAND), [HOSPITALITY, BRAND])

    def test_conflicting_destination_suppresses_popup_and_allows_retry(self):
        self.prepare([BRAND, HOSPITALITY])
        self.run_final(BRAND)
        conflict = self.data_dir / self.output_name(HOSPITALITY)
        conflict.write_bytes(b"another file")
        self.assertNotIn("FH_DATA_PATH", self.run_final(HOSPITALITY, expected_exit=1))
        self.assertEqual(conflict.read_bytes(), b"another file")
        self.assertEqual(list(self.archive.iterdir()), [])
        self.assertTrue(self.sources[HOSPITALITY].is_file())
        manifest = json.loads(self.manifest.read_text(encoding="utf-8"))
        self.assertEqual(manifest["versions_complete"], [BRAND])
        conflict.unlink()
        self.assert_finished(self.run_final(HOSPITALITY), [BRAND, HOSPITALITY])


if __name__ == "__main__":
    unittest.main()
