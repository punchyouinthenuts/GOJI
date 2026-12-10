import contextlib
import csv
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from datetime import date, datetime
from pathlib import Path
from unittest.mock import patch


SCRIPTS = Path(__file__).resolve().parents[1] / "TRACHMAR"
PRODUCTION_DATE = date(2026, 12, 10)
TRACHMAR_NETWORK = r"\\NAS1069D9\AMPrintData\2026_SrcFiles\T\Trachmar"


class ProductionNetworkYearTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def load(self, name, relative_path):
        module_name = f"goji_test_{name}"
        spec = importlib.util.spec_from_file_location(module_name, SCRIPTS / relative_path)
        module = importlib.util.module_from_spec(spec)
        sys.modules[module_name] = module
        self.addCleanup(sys.modules.pop, module_name, None)
        spec.loader.exec_module(module)
        return module

    def test_broken_appointments_builds_production_year_network_path(self):
        module = self.load("broken_appointments", "BROKEN APPOINTMENTS/02 FINAL PROCESS.py")
        with patch.object(module, "datetime") as clock:
            clock.date.today.return_value = PRODUCTION_DATE
            self.assertEqual(module.get_paths()["network_base"], Path(TRACHMAR_NETWORK))

    def test_healthy_beginnings_builds_production_year_network_path(self):
        module = self.load("healthy_beginnings", "HEALTHY BEGINNINGS/02 FINAL PROCESS.py")
        with patch.object(module, "datetime") as clock, contextlib.redirect_stdout(io.StringIO()):
            clock.date.today.return_value = PRODUCTION_DATE
            self.assertEqual(module.get_base_paths()["network_base"], TRACHMAR_NETWORK)

    def test_ca_delivers_and_reports_production_year_with_job_year_argument(self):
        module = self.load("tmca", "CA/TMCA.py")
        nas = self.root / "nas"
        production_year = date.today().year
        job_year = production_year + 1
        nas_data = nas / f"{production_year}_SrcFiles" / "T" / "Trachmar" / "12345_CA-EDR" / "HP Indigo" / "DATA"
        nas_data.mkdir(parents=True)
        press = self.root / "press"
        press.mkdir()
        edr_input = self.root / "EDR" / "INPUT"
        edr_input.mkdir(parents=True)
        fields = module.EDR_REQUIRED_DIRECT + ["First_Name", "Last_Name"]
        with (edr_input / "LA_EDR.csv").open("w", newline="", encoding="utf-8") as source:
            writer = csv.DictWriter(source, fieldnames=fields)
            writer.writeheader()
            writer.writerow({
                "First_Name": "Test", "Last_Name": "Member", "Member_Language": "EN",
                "Member_Address_1": "1 Main St", "Member_City": "Orlando",
                "Member_State": "FL", "Member_Zip": "01234",
            })
        output = io.StringIO()
        error = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(error):
            result = module.main([
                "--phase", "process", "--job", "12345", "--year", str(job_year),
                "--ba-input", str(self.root / "BA" / "INPUT"), "--edr-input", str(edr_input),
                "--w-dest", str(press), "--w-fallback", str(self.root / "press-fallback"),
                "--nas-base", str(nas), "--nas-fallback", str(self.root / "nas-fallback"),
            ])
        self.assertEqual(result, 0, error.getvalue())
        lines = output.getvalue().splitlines()
        begin = next(i for i, line in enumerate(lines) if "TMCA_RESULT_BEGIN" in line)
        end = next(i for i, line in enumerate(lines) if "TMCA_RESULT_END" in line)
        payload = "\n".join(lines[begin + 1:end])
        result_data = json.loads(payload)
        self.assertEqual(Path(result_data["nas_dest"]), nas_data)
        expected_files = {"12345 TM CA EDR LA_1.csv", "12345 TM CA EDR IJ LA_1.csv"}
        self.assertEqual(set(result_data["deliverables"]["nas"]), expected_files)
        self.assertEqual({file.name for file in nas_data.glob("*.csv")}, expected_files)
        self.assertFalse((nas / f"{job_year}_SrcFiles").exists())

    def test_fl_ahca_uses_production_year_for_default_network_root(self):
        module = self.load("flahca", "FL AHCA/flahca_pipeline.py")
        print_dir = self.root / "server"
        print_dir.mkdir()
        with patch.object(module, "date") as clock, \
                patch.object(module, "find_print_folder", return_value=print_dir) as find_folder, \
                contextlib.redirect_stdout(io.StringIO()):
            clock.today.return_value = PRODUCTION_DATE
            result = module.deliver_print(b"test csv", ["12345", "2027", "01"], 1)
        find_folder.assert_called_once_with(Path(TRACHMAR_NETWORK), "12345")
        self.assertEqual(result.parent, print_dir)
        self.assertEqual(result.read_bytes(), b"test csv")

    def test_term_replaces_controller_job_year_and_preserves_custom_network_base(self):
        module = self.load("term", "TERM/02TERMFINALSTEP.py")
        custom_base = str(self.root / "server")
        goji_base = TRACHMAR_NETWORK.replace("2026", "2027")
        with patch.object(module, "datetime") as clock:
            clock.now.return_value = datetime.combine(PRODUCTION_DATE, datetime.min.time())
            self.assertEqual(module.resolve_network_base(goji_base, "2027"), TRACHMAR_NETWORK)
            self.assertEqual(module.resolve_network_base(custom_base, "2027"), custom_base)

    def test_weekly_pc_uses_production_year_for_copy_and_reported_path(self):
        module = self.load("weekly_pc", "WEEKLY PC/04POSTPRINT.py")
        print_dir = self.root / "JOB" / "PRINT"
        print_dir.mkdir(parents=True)
        sample_pdf = print_dir / "WEEKLY PRINT test.pdf"
        sample_pdf.write_bytes(b"%PDF-1.7")
        baseline = self.root / "baseline.json"
        baseline.write_text('{"files":[]}', encoding="utf-8")
        session_start = str(sample_pdf.stat().st_mtime_ns // 1_000_000 - 1_000)
        production_folder = os.path.join(TRACHMAR_NETWORK, "12345", "01.07")
        output = io.StringIO()
        with patch.object(module, "datetime", wraps=datetime) as clock, \
                patch.object(module, "resolve_tm_weekly_base_path", return_value=str(self.root)), \
                patch.object(module, "check_network_availability", return_value=True) as network_check, \
                patch.object(module.os, "makedirs"), \
                patch.object(module, "copy_files_with_verification_and_rename", return_value=[]) as copy, \
                contextlib.redirect_stdout(output):
            clock.now.return_value = datetime.combine(PRODUCTION_DATE, datetime.min.time())
            self.assertTrue(module.post_print_process("12345", "01", "07", "2027", session_start, baseline))
        network_check.assert_called_once_with(TRACHMAR_NETWORK)
        self.assertEqual(copy.call_args.args[1], production_folder)
        self.assertIn(f"=== OUTPUT_PATH ===\n{production_folder}\n=== END_OUTPUT_PATH ===", output.getvalue())


if __name__ == "__main__":
    unittest.main()
