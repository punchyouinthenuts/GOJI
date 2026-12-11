import contextlib
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

import openpyxl


SCRIPT_PATH = Path(__file__).resolve().parents[1] / "01 INITIAL.py"
SPEC = importlib.util.spec_from_file_location("four_hands_initial", SCRIPT_PATH)
INITIAL = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = INITIAL
with contextlib.redirect_stdout(io.StringIO()):
    SPEC.loader.exec_module(INITIAL)


class BrandWorkbookTests(unittest.TestCase):
    def test_brand_and_legacy_worksheets_both_pair_with_commercial(self):
        headers = (
            "Customer Number", "Account Name", "First Name", "Last Name",
            "Billing Address Line 1", "Billing City", "Billing State/Province",
            "Billing Zip/Postal Code", "Mailing Country", "Primary Segment", "Secondary Segment",
        )
        for brand_sheet_name in ("Brand", "Residential"):
            with self.subTest(sheet=brand_sheet_name), tempfile.TemporaryDirectory() as temp:
                work = Path(temp)
                source = work / "ORIGINAL"
                source.mkdir()
                workbook = openpyxl.Workbook()
                brand = workbook.active
                brand.title = brand_sheet_name
                hospitality = workbook.create_sheet("Commercial")
                for number, sheet in enumerate((brand, hospitality), start=1):
                    sheet.append(headers)
                    sheet.append(
                        (str(number), "Example", "Test", "User", "1 Sample St", "Sample",
                         "TX", "75001", "US", sheet.title, "")
                    )
                workbook.save(source / "Example.xlsx")
                workbook.close()

                brand_csv = work / "BRAND" / "INPUT" / "INPUT.csv"
                hospitality_csv = work / "HOSPITALITY" / "INPUT" / "INPUT.csv"
                manifest_file = work / ".goji_fourhands_state.json"
                with contextlib.redirect_stdout(io.StringIO()):
                    versions, outputs = INITIAL.process_initial(
                        source, brand_csv, hospitality_csv, manifest_file,
                    )

                self.assertEqual(versions, ["BRAND", "HOSPITALITY"])
                self.assertEqual(outputs["BRAND"]["Customer Number"].tolist(), ["1"])
                self.assertEqual(outputs["HOSPITALITY"]["Customer Number"].tolist(), ["2"])
                self.assertTrue(brand_csv.is_file())
                self.assertTrue(hospitality_csv.is_file())
                manifest = json.loads(manifest_file.read_text(encoding="utf-8"))
                self.assertEqual(manifest["versions_present"], versions)
