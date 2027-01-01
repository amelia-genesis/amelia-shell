import json
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
VALIDATOR = ROOT / "scripts/validate-hardware-report.py"

CURRENT_COMMIT = "3c4a0c2dd1d34f0f9d5b2f1a7c8e6b4d2a1f0e9d"
STALE_COMMIT = "2" * 40
PACKAGE_SHA256 = "a" * 64
WRONG_PACKAGE_SHA256 = "b" * 64

REQUIRED_SCENARIOS = (
    "native-wayland",
    "xwayland",
    "vietnamese-input",
    "clipboard",
    "shelf-launch",
    "dbus-activation",
    "notifications",
    "audio",
    "wifi",
    "screenshot",
    "screencast",
    "settings-portal",
    "wallpaper-portal",
    "inhibit-portal",
    "screen-lock",
    "suspend-resume",
    "logout",
    "rendering",
)


def complete_report(commit=CURRENT_COMMIT, package_sha256=PACKAGE_SHA256):
    return {
        "schema_version": 1,
        "kind": "daily-use",
        "commit": commit,
        "package": {
            "name": "amelia-shell_0.0.1_amd64.deb",
            "sha256": package_sha256,
        },
        "environment": {
            "machine_id": "reference-machine-01",
            "distro": "Debian Testing amd64",
            "kernel": "7.3.8-cachyos",
            "gpu": "AMD Radeon RX 7800 XT",
            "driver": "amdgpu 6.12",
            "display_manager": "gdm3",
            "packages": [
                "amelia-shell 0.0.1",
                "systemd 256",
                "fcitx5 5.1.25",
            ],
        },
        "sessions": {"starts": 10, "exits": 10},
        "work_session": {
            "duration_seconds": 7200,
            "uninterrupted": True,
            "log": "two-hour-work-session.log",
        },
        "scenarios": [
            {
                "id": scenario_id,
                "result": "pass",
                "evidence": f"{scenario_id}.log",
            }
            for scenario_id in REQUIRED_SCENARIOS
        ],
        "support_claims": [
            "desktop.vietnamese-input",
            "desktop.suspend-resume",
            "portal.screencast",
        ],
        "result": "pass",
    }


def without_scenario(report, scenario_id):
    report["scenarios"] = [
        entry for entry in report["scenarios"] if entry["id"] != scenario_id
    ]


class ReleaseEvidenceTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(
            prefix="amelia-release-evidence-", dir="/tmp"
        )
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)

    def run_validator(
        self,
        report,
        commit=CURRENT_COMMIT,
        package_sha256=PACKAGE_SHA256,
        raw=None,
    ):
        path = self.root / "daily-use-acceptance.json"
        if raw is None:
            path.write_text(json.dumps(report))
        else:
            path.write_text(raw)
        return subprocess.run(
            [
                "python3",
                str(VALIDATOR),
                "--kind",
                "daily-use",
                "--report",
                str(path),
                "--commit",
                commit,
                "--package-sha256",
                package_sha256,
            ],
            cwd=ROOT,
            text=True,
            capture_output=True,
            timeout=30,
        )

    def assert_accepted(self, report):
        result = self.run_validator(report)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_wrong_package_hash_rejected(self):
        self.assert_accepted(complete_report())

        report = complete_report()
        report["package"]["sha256"] = WRONG_PACKAGE_SHA256
        result = self.run_validator(report, package_sha256=PACKAGE_SHA256)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        output = (result.stdout + result.stderr).lower()
        self.assertIn("package", output)
        self.assertIn("hash", output)

        report = complete_report()
        del report["package"]["sha256"]
        result = self.run_validator(report)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("sha256", (result.stdout + result.stderr).lower())

    def test_stale_commit_rejected(self):
        self.assert_accepted(complete_report())

        report = complete_report(commit=STALE_COMMIT)
        result = self.run_validator(report, commit=CURRENT_COMMIT)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("stale", (result.stdout + result.stderr).lower())

    def test_missing_vietnamese_or_resume_rejected(self):
        self.assert_accepted(complete_report())

        for scenario_id, claim in (
            ("vietnamese-input", "desktop.vietnamese-input"),
            ("suspend-resume", "desktop.suspend-resume"),
        ):
            with self.subTest(scenario=scenario_id):
                report = complete_report()
                without_scenario(report, scenario_id)
                result = self.run_validator(report)
                self.assertNotEqual(
                    result.returncode, 0, result.stdout + result.stderr
                )
                self.assertIn(
                    scenario_id, (result.stdout + result.stderr).lower()
                )

                report = complete_report()
                without_scenario(report, scenario_id)
                report["support_claims"] = [
                    entry
                    for entry in report["support_claims"]
                    if entry != claim
                ]
                result = self.run_validator(report)
                self.assertNotEqual(
                    result.returncode, 0, result.stdout + result.stderr
                )
                self.assertIn(
                    scenario_id, (result.stdout + result.stderr).lower()
                )

    def test_failed_screenshare_cannot_be_supported(self):
        self.assert_accepted(complete_report())

        report = complete_report()
        for entry in report["scenarios"]:
            if entry["id"] == "screencast":
                entry["result"] = "fail"
        result = self.run_validator(report)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        output = (result.stdout + result.stderr).lower()
        self.assertIn("portal.screencast", output)
        self.assertIn("screencast", output)

        report = complete_report()
        without_scenario(report, "screencast")
        result = self.run_validator(report)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        output = (result.stdout + result.stderr).lower()
        self.assertIn("portal.screencast", output)
        self.assertIn("screencast", output)

        report = complete_report()
        without_scenario(report, "screencast")
        report["support_claims"] = [
            entry for entry in report["support_claims"] if entry != "portal.screencast"
        ]
        result = self.run_validator(report)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("screencast", (result.stdout + result.stderr).lower())


if __name__ == "__main__":
    unittest.main()
