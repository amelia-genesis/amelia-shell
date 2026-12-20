import json
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
VALIDATOR = ROOT / "scripts/validate-hardware-report.py"

CURRENT_COMMIT = "f3b270abecd671f33ffb09153e97af6375044342"
STALE_COMMIT = "1" * 40

MANDATORY_CHECKS = (
    "password-incorrect",
    "password-correct",
    "backend-failure",
    "lock-suspend-resume",
    "repeated-suspend",
    "session-switching",
    "nested-non-interference",
)

FORBIDDEN_VALIDATOR_TOKENS = (
    "subprocess",
    "os.system",
    "popen",
    "systemctl",
    "loginctl",
    "dbus-send",
)


def complete_report(commit):
    return {
        "schema_version": 1,
        "commit": commit,
        "machine_id": "reference-machine-01",
        "gpu": "AMD Radeon RX 7800 XT",
        "driver": "amdgpu 6.12",
        "packages": ["amelia-shell 0.0.1", "systemd 256"],
        "display_manager": "amelia-session",
        "cycles": {"lock_unlock": 10, "suspend_resume": 5},
        "checks": [
            {"id": check, "result": "pass", "evidence": f"{check}.log"}
            for check in MANDATORY_CHECKS
        ],
        "result": "pass",
    }


class HardwareReportTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="amelia-hardware-report-", dir="/tmp")
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)

    def run_validator(self, report, commit, raw=None):
        path = self.root / "report.json"
        if raw is None:
            path.write_text(json.dumps(report))
        else:
            path.write_text(raw)
        return subprocess.run(
            ["python3", str(VALIDATOR), "--report", str(path), "--commit", commit],
            cwd=ROOT,
            text=True,
            capture_output=True,
            timeout=30,
        )

    def test_stale_commit_rejected(self):
        report = complete_report(STALE_COMMIT)
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("stale", (result.stdout + result.stderr).lower())

    def test_missing_suspend_or_lock_evidence_rejected(self):
        report = complete_report(CURRENT_COMMIT)
        report["checks"] = [
            entry
            for entry in report["checks"]
            if entry["id"] not in {"lock-suspend-resume", "repeated-suspend"}
        ]
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("missing", (result.stdout + result.stderr).lower())

        report = complete_report(CURRENT_COMMIT)
        report["cycles"]["suspend_resume"] = 4
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("missing", (result.stdout + result.stderr).lower())

    def test_current_commit_complete_report_accepted(self):
        report = complete_report(CURRENT_COMMIT)
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(CURRENT_COMMIT, result.stdout)

    def test_pending_result_rejected(self):
        report = complete_report(CURRENT_COMMIT)
        report["result"] = "pending"
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_non_passing_check_rejected(self):
        report = complete_report(CURRENT_COMMIT)
        report["checks"][0]["result"] = "pending"
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(report["checks"][0]["id"], result.stdout + result.stderr)

    def test_missing_required_field_rejected(self):
        report = complete_report(CURRENT_COMMIT)
        del report["machine_id"]
        result = self.run_validator(report, CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("machine_id", result.stdout + result.stderr)

    def test_invalid_json_rejected(self):
        result = self.run_validator(None, CURRENT_COMMIT, raw="{not json")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_validator_never_triggers_suspend_or_lock(self):
        self.assertTrue(VALIDATOR.exists(), "validator script is missing")
        source = VALIDATOR.read_text()
        for token in FORBIDDEN_VALIDATOR_TOKENS:
            self.assertNotIn(token, source, token)


if __name__ == "__main__":
    unittest.main()
