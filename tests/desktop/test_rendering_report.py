import json
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
COLLECTOR = ROOT / "scripts/collect-rendering-report.py"

CURRENT_COMMIT = "b9d91f9df6be361c1ea8a78d0988f301a48e1125"
STALE_COMMIT = "1" * 40
EXTRACTION_COMMIT = "f0c3f90983c157b8e6da0cbd3396c3edba14c5e6"

REFRESH_HZ = 60
BUDGET_MS = 16.7
REQUIRED_SCENARIOS = ("drag", "scroll")
RUNTIME_CASES = (
    "resize",
    "video",
    "popup",
    "alpha",
    "buffer-release",
    "scaling",
    "gpu-loss",
)

FORBIDDEN_COLLECTOR_TOKENS = (
    "gpu_benchmark",
    "benchmark_frames",
    "vblank_probe",
    "drmModeSetCrtc",
    "/dev/dri",
    "vkQueuePresentKHR",
)


def frame_times(deltas):
    stamps = [0]
    for delta in deltas:
        stamps.append(stamps[-1] + delta)
    return stamps


def deltas_for(seconds, refresh_hz, missed_every=None, missed_delta=33334):
    interval = int(round(1_000_000 / refresh_hz))
    count = int(round(seconds * refresh_hz))
    deltas = []
    for index in range(count):
        if missed_every and (index + 1) % missed_every == 0:
            deltas.append(missed_delta)
        else:
            deltas.append(interval)
    return deltas


def scenario_summary(refresh_hz, scale, cpu_percent, rss_bytes, duration_us):
    return {
        "refresh_hz": refresh_hz,
        "scale": scale,
        "cpu_percent": cpu_percent,
        "rss_bytes": rss_bytes,
        "duration_us": duration_us,
    }


def build_trace(drag_deltas, scroll_deltas, runtime_present=(), extraction_commit=EXTRACTION_COMMIT):
    events = []
    for scenario, deltas in (("drag", drag_deltas), ("scroll", scroll_deltas)):
        for token, stamp in enumerate(frame_times(deltas), start=1):
            events.append(
                {
                    "ph": "i",
                    "cat": "amelia,rendering",
                    "name": "AmeliaPresentedFrame",
                    "ts": stamp,
                    "args": {"scenario": scenario, "frame_token": token, "scale": 1.0},
                }
            )
    scenarios = {}
    for scenario, deltas in (("drag", drag_deltas), ("scroll", scroll_deltas)):
        span = frame_times(deltas)[-1]
        scenarios[scenario] = scenario_summary(
            REFRESH_HZ, 1.0, 12.5, 268435456, span
        )
    runtime_cases = {}
    for name in runtime_present:
        runtime_cases[name] = scenario_summary(REFRESH_HZ, 1.0, 9.0, 134217728, 5_000_000)
        for token, stamp in enumerate(frame_times(deltas_for(5, REFRESH_HZ)), start=1):
            events.append(
                {
                    "ph": "i",
                    "cat": "amelia,rendering",
                    "name": "AmeliaPresentedFrame",
                    "ts": stamp,
                    "args": {"scenario": name, "frame_token": token, "scale": 1.0},
                }
            )
    return {
        "schema_version": 1,
        "extraction_commit": extraction_commit,
        "backend": "ash-software-viz",
        "driver": "amdgpu 6.12",
        "scale": 1.0,
        "refresh_hz": REFRESH_HZ,
        "scenarios": scenarios,
        "runtime_cases": runtime_cases,
        "traceEvents": events,
    }


def complete_trace():
    return build_trace(
        deltas_for(60, REFRESH_HZ, missed_every=None),
        deltas_for(60, REFRESH_HZ, missed_every=None),
        runtime_present=("resize", "buffer-release", "scaling"),
    )


def missed_trace():
    return build_trace(
        deltas_for(60, REFRESH_HZ, missed_every=10),
        deltas_for(60, REFRESH_HZ, missed_every=10),
    )


def duplicate_diluted_trace():
    events = []
    for scenario in REQUIRED_SCENARIOS:
        stamps = [0.0, 30_000_000.0] + [30_000_000.0] * 100 + [60_000_000.0]
        for token, stamp in enumerate(stamps, start=1):
            events.append(
                {
                    "ph": "i",
                    "cat": "amelia,rendering",
                    "name": "AmeliaPresentedFrame",
                    "ts": stamp,
                    "args": {"scenario": scenario, "frame_token": token, "scale": 1.0},
                }
            )
    scenarios = {
        scenario: scenario_summary(REFRESH_HZ, 1.0, 12.5, 268435456, 60_000_000)
        for scenario in REQUIRED_SCENARIOS
    }
    return {
        "schema_version": 1,
        "extraction_commit": EXTRACTION_COMMIT,
        "backend": "ash-software-viz",
        "driver": "amdgpu 6.12",
        "scale": 1.0,
        "refresh_hz": REFRESH_HZ,
        "scenarios": scenarios,
        "runtime_cases": {},
        "traceEvents": events,
    }


def raw_unlabeled_trace():
    events = []
    for scenario, offset in (("drag", 0), ("scroll", 70_000_000)):
        for token, stamp in enumerate(frame_times(deltas_for(60, REFRESH_HZ)), start=1):
            events.append(
                {
                    "ph": "i",
                    "cat": "amelia,rendering",
                    "name": "AmeliaPresentedFrame",
                    "ts": stamp + offset,
                    "args": {"frame_token": token, "frame_time_ms": 16.667},
                }
            )
    return {
        "schema_version": 1,
        "extraction_commit": EXTRACTION_COMMIT,
        "backend": "ash-software-viz",
        "driver": "amdgpu 6.12",
        "traceEvents": events,
    }


def single_stall_trace(refresh_hz, small_delta, stall_delta):
    events = []
    for scenario in REQUIRED_SCENARIOS:
        stamps = [0.0]
        value = 0.0
        for _ in range(29):
            value += small_delta
            stamps.append(value)
        stamps.append(value + stall_delta)
        for token, stamp in enumerate(stamps, start=1):
            events.append(
                {
                    "ph": "i",
                    "cat": "amelia,rendering",
                    "name": "AmeliaPresentedFrame",
                    "ts": stamp,
                    "args": {"scenario": scenario, "frame_token": token, "scale": 1.0},
                }
            )
    span = 29 * small_delta + stall_delta
    scenarios = {
        scenario: scenario_summary(refresh_hz, 1.0, 12.5, 268435456, span)
        for scenario in REQUIRED_SCENARIOS
    }
    return {
        "schema_version": 1,
        "extraction_commit": EXTRACTION_COMMIT,
        "backend": "ash-software-viz",
        "driver": "amdgpu 6.12",
        "scale": 1.0,
        "refresh_hz": refresh_hz,
        "scenarios": scenarios,
        "runtime_cases": {},
        "traceEvents": events,
    }


def dense_stall_trace():
    deltas = [16667] * 3600
    deltas[1800] = 60_000_000
    return build_trace(deltas, list(deltas))


def burst_stall_trace(refresh_hz, burst_count, burst_gap_us, final_ts_us):
    events = []
    for scenario in REQUIRED_SCENARIOS:
        stamps = [index * burst_gap_us for index in range(burst_count)]
        stamps.append(final_ts_us)
        for token, stamp in enumerate(stamps, start=1):
            events.append(
                {
                    "ph": "i",
                    "cat": "amelia,rendering",
                    "name": "AmeliaPresentedFrame",
                    "ts": float(stamp),
                    "args": {"scenario": scenario, "frame_token": token, "scale": 1.0},
                }
            )
    span = final_ts_us
    scenarios = {
        scenario: scenario_summary(refresh_hz, 1.0, 12.5, 268435456, span)
        for scenario in REQUIRED_SCENARIOS
    }
    return {
        "schema_version": 1,
        "extraction_commit": EXTRACTION_COMMIT,
        "backend": "ash-software-viz",
        "driver": "amdgpu 6.12",
        "scale": 1.0,
        "refresh_hz": refresh_hz,
        "scenarios": scenarios,
        "runtime_cases": {},
        "traceEvents": events,
    }


def single_interval_trace(replaced_delta):
    deltas = deltas_for(60, REFRESH_HZ)
    deltas[100] = replaced_delta
    return build_trace(deltas, list(deltas))


def over_dense_trace():
    deltas = deltas_for(60, REFRESH_HZ)
    trace = build_trace(deltas, list(deltas))
    trace["refresh_hz"] = 10
    for name in REQUIRED_SCENARIOS:
        trace["scenarios"][name]["refresh_hz"] = 10
    return trace


def label_manifest():
    return {
        "extraction_commit": EXTRACTION_COMMIT,
        "backend": "ash-software-viz",
        "driver": "amdgpu 6.12",
        "scale": 1.0,
        "refresh_hz": REFRESH_HZ,
        "windows": [
            {"scenario": "drag", "start_us": 0, "end_us": 65_000_000},
            {"scenario": "scroll", "start_us": 65_000_000, "end_us": 200_000_000},
        ],
    }


class RenderingReportTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="amelia-rendering-", dir="/tmp")
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)

    def write_trace(self, trace):
        path = self.root / "trace.json"
        path.write_text(json.dumps(trace))
        return path

    def run_collector(self, *args):
        return subprocess.run(
            ["python3", str(COLLECTOR), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            timeout=120,
        )

    def collect(self, trace, commit=CURRENT_COMMIT):
        trace_path = self.write_trace(trace)
        output = self.root / "report.json"
        return subprocess.run(
            [
                "python3",
                str(COLLECTOR),
                "collect",
                "--trace",
                str(trace_path),
                "--commit",
                commit,
                "--output",
                str(output),
            ],
            cwd=ROOT,
            text=True,
            capture_output=True,
            timeout=120,
        ), output

    def load_report(self, output):
        if not output.exists():
            self.fail("collector did not produce a report")
        return json.loads(output.read_text())

    def validate(self, report, commit=CURRENT_COMMIT):
        path = self.root / "report.json"
        path.write_text(json.dumps(report))
        return subprocess.run(
            [
                "python3",
                str(COLLECTOR),
                "validate",
                "--report",
                str(path),
                "--commit",
                commit,
            ],
            cwd=ROOT,
            text=True,
            capture_output=True,
            timeout=60,
        )

    def test_sixty_hz_budget(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["refresh_hz"], REFRESH_HZ)
        self.assertEqual(report["budget_ms"], BUDGET_MS)
        self.assertEqual(report["status"], "verified")
        self.assertEqual(report["total_frames"], len(frame_times(deltas_for(60, REFRESH_HZ))))
        self.assertEqual(report["missed_frames"], 0)
        self.assertAlmostEqual(report["frame_time_ms_p50"], 16.667, places=2)
        self.assertAlmostEqual(report["frame_time_ms_p95"], 16.667, places=2)
        self.assertAlmostEqual(report["frame_time_ms_p99"], 16.667, places=2)

    def test_missing_frame_data_is_unverified(self):
        trace = complete_trace()
        trace["traceEvents"] = [
            event
            for event in trace["traceEvents"]
            if event["args"]["scenario"] != "scroll"
        ]
        result, output = self.collect(trace)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "unverified")
        self.assertIsNone(report["frame_time_ms_p50"])
        self.assertIn("scroll", report["unverified_reason"])

    def test_missed_frames_above_threshold_requires_investigation(self):
        result, output = self.collect(missed_trace())
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "investigate")
        self.assertGreater(report["missed_frame_ratio"], 0.05)
        self.assertGreater(report["missed_frames"], 0)

    def test_wall_clock_only_trace_is_unverified(self):
        trace = complete_trace()
        trace["traceEvents"] = []
        result, output = self.collect(trace)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "unverified")
        self.assertIsNone(report["frame_time_ms_p99"])
        self.assertEqual(report["total_frames"], 0)

    def test_short_scenario_is_unverified(self):
        trace = build_trace(
            deltas_for(30, REFRESH_HZ),
            deltas_for(60, REFRESH_HZ),
        )
        result, output = self.collect(trace)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "unverified")

    def test_stale_extraction_commit_rejected(self):
        trace = complete_trace()
        trace["extraction_commit"] = "2" * 40
        result, _ = self.collect(trace)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("extraction", (result.stdout + result.stderr).lower())

    def test_runtime_cases_are_recorded_without_fabrication(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        for case in RUNTIME_CASES:
            self.assertIn(case, report["runtime_cases"])
        self.assertEqual(report["runtime_cases"]["resize"]["status"], "verified")
        self.assertEqual(report["runtime_cases"]["gpu-loss"]["status"], "unverified")
        self.assertIsNone(report["runtime_cases"]["gpu-loss"]["missed_frames"])

    def test_validate_rejects_missing_frame_data(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        report["frame_time_ms_p50"] = None
        report["status"] = "verified"
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_validate_rejects_budget_mismatch(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        report["budget_ms"] = 12.0
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)
        self.assertIn("budget", (check.stdout + check.stderr).lower())

    def test_validate_rejects_stale_commit(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        report["commit"] = STALE_COMMIT
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)
        self.assertIn("stale", (check.stdout + check.stderr).lower())

    def test_imports_blocked_while_provenance_unresolved(self):
        trace = complete_trace()
        trace["imported_upstream_commit"] = "3" * 40
        result, _ = self.collect(trace)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("provenance", (result.stdout + result.stderr).lower())

    def test_duplicate_diluted_samples_cannot_reach_verified(self):
        result, output = self.collect(duplicate_diluted_trace())
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertEqual(report["status"], "unverified")

    def test_implausible_refresh_hz_cannot_reach_verified(self):
        trace = complete_trace()
        for name in REQUIRED_SCENARIOS:
            trace["scenarios"][name]["refresh_hz"] = 0.0166
        result, output = self.collect(trace)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "unverified")

    def test_validate_rejects_duplicate_diluted_report(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        for name in REQUIRED_SCENARIOS:
            summary = report["scenarios"][name]
            summary["sample_count"] = summary["unique_sample_count"] + 100
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_validate_rejects_implausible_refresh_hz_report(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["refresh_hz"] = 0.0166
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_labeler_bridges_unlabeled_compositor_events(self):
        raw_path = self.root / "raw.json"
        raw_path.write_text(json.dumps(raw_unlabeled_trace()))
        manifest_path = self.root / "windows.json"
        manifest_path.write_text(json.dumps(label_manifest()))
        labeled_path = self.root / "labeled.json"
        label = self.run_collector(
            "label",
            "--trace",
            str(raw_path),
            "--windows",
            str(manifest_path),
            "--output",
            str(labeled_path),
        )
        self.assertEqual(label.returncode, 0, label.stdout + label.stderr)
        labeled = json.loads(labeled_path.read_text())
        scenarios = {
            event["args"].get("scenario") for event in labeled["traceEvents"]
        }
        self.assertEqual(scenarios, set(REQUIRED_SCENARIOS))
        result, output = self.collect(labeled)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "verified")

    def test_sparse_single_stall_cannot_reach_verified_at_60hz(self):
        result, output = self.collect(single_stall_trace(60, 3450, 59_999_950))
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreater(report["missed_frame_ratio"], 0.05)

    def test_sparse_single_stall_cannot_reach_verified_at_10hz(self):
        result, output = self.collect(single_stall_trace(10, 100000, 59_000_000))
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreater(report["missed_frame_ratio"], 0.05)

    def test_sparse_single_stall_cannot_reach_verified_at_1000hz(self):
        result, output = self.collect(single_stall_trace(1000, 1000, 59_971_000))
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreater(report["missed_frame_ratio"], 0.05)

    def test_dense_single_stall_cannot_reach_verified(self):
        result, output = self.collect(dense_stall_trace())
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertGreater(report["missed_frame_ratio"], 0.05)

    def test_validate_rejects_hand_edited_sparse_stall_report(self):
        result, output = self.collect(single_stall_trace(60, 3450, 59_999_950))
        report = self.load_report(output)
        report["status"] = "verified"
        report["missed_frames"] = 0
        report["missed_frame_ratio"] = 0.0
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["status"] = "verified"
            report["scenarios"][name]["missed_frames"] = 0
            report["scenarios"][name]["missed_frame_ratio"] = 0.0
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_validate_rejects_hand_edited_dense_stall_report(self):
        result, output = self.collect(dense_stall_trace())
        report = self.load_report(output)
        report["status"] = "verified"
        report["missed_frames"] = 0
        report["missed_frame_ratio"] = 0.0
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["status"] = "verified"
            report["scenarios"][name]["missed_frames"] = 0
            report["scenarios"][name]["missed_frame_ratio"] = 0.0
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_burst_single_stall_cannot_reach_verified_at_10hz(self):
        result, output = self.collect(burst_stall_trace(10, 572, 1, 60_000_000))
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        summary = report["scenarios"]["drag"]
        self.assertGreater(summary["max_interval_ms"], summary["interval_budget_ms"])

    def test_burst_single_stall_cannot_reach_verified_at_60hz(self):
        result, output = self.collect(burst_stall_trace(60, 3421, 250, 60_000_000))
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        summary = report["scenarios"]["drag"]
        self.assertGreater(summary["max_interval_ms"], summary["interval_budget_ms"])

    def test_validate_rejects_hand_edited_burst_stall_report(self):
        result, output = self.collect(burst_stall_trace(10, 572, 1, 60_000_000))
        report = self.load_report(output)
        report["status"] = "verified"
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["status"] = "verified"
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_validate_rejects_hand_edited_burst_stall_report_at_60hz(self):
        result, output = self.collect(burst_stall_trace(60, 3421, 250, 60_000_000))
        report = self.load_report(output)
        report["status"] = "verified"
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["status"] = "verified"
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_over_dense_samples_cannot_reach_verified(self):
        result, output = self.collect(over_dense_trace())
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_interval_within_bound_stays_verified(self):
        result, output = self.collect(single_interval_trace(50_000))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        self.assertEqual(report["status"], "verified")

    def test_interval_above_bound_requires_investigation(self):
        result, output = self.collect(single_interval_trace(70_000))
        report = self.load_report(output)
        self.assertNotEqual(report["status"], "verified")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_validate_rejects_verified_report_with_oversized_interval(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        report["max_interval_ms"] = 60000.0
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["max_interval_ms"] = 60000.0
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_validate_rejects_verified_report_with_implausible_density(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        report["sample_density"] = 6.0
        for name in REQUIRED_SCENARIOS:
            report["scenarios"][name]["sample_density"] = 6.0
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_validate_rejects_wrong_expected_frames(self):
        result, output = self.collect(complete_trace())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        report = self.load_report(output)
        report["expected_frames"] = 1.0
        check = self.validate(report)
        self.assertNotEqual(check.returncode, 0, check.stdout + check.stderr)

    def test_collector_never_runs_gpu_benchmark(self):
        self.assertTrue(COLLECTOR.exists(), "collector script is missing")
        source = COLLECTOR.read_text()
        for token in FORBIDDEN_COLLECTOR_TOKENS:
            self.assertNotIn(token, source, token)


if __name__ == "__main__":
    unittest.main()
