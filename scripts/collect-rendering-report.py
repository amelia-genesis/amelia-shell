#!/usr/bin/env python3
import argparse
import json
import math
import pathlib
import sys

SCHEMA_VERSION = 1
REQUIRED_SCENARIOS = ("drag", "scroll")
REQUIRED_SCENARIO_SECONDS = 60.0
MISSED_FRAME_RATIO_LIMIT = 0.05
INTERVAL_BUDGET_MULTIPLE = 4.0
SAMPLE_DENSITY_MIN = 0.5
SAMPLE_DENSITY_MAX = 1.5
MIN_SCENARIO_SAMPLES = 31
MIN_SCENARIO_INTERVALS = 30
REFRESH_HZ_MIN = 10.0
REFRESH_HZ_MAX = 1000.0
PRESENTED_FRAME_EVENT = "AmeliaPresentedFrame"
RUNTIME_CASES = (
    "resize",
    "video",
    "popup",
    "alpha",
    "buffer-release",
    "scaling",
    "gpu-loss",
)
REPORT_FIELDS = (
    "commit",
    "backend",
    "driver",
    "scale",
    "refresh_hz",
    "scenario_seconds",
    "frame_time_ms_p50",
    "frame_time_ms_p95",
    "frame_time_ms_p99",
    "missed_frames",
    "total_frames",
    "cpu_percent",
    "rss_bytes",
)

ROOT = pathlib.Path(__file__).resolve().parents[1]
BASELINE_PATH = ROOT / "docs/amelia/upstream-baseline.json"

EXIT_VERIFIED = 0
EXIT_REJECTED = 1
EXIT_INVESTIGATE = 2
EXIT_UNVERIFIED = 3


def fail(message):
    print(f"reject: {message}", file=sys.stderr)
    return EXIT_REJECTED


def is_commit(value):
    return (
        isinstance(value, str)
        and len(value) == 40
        and set(value.lower()) <= frozenset("0123456789abcdef")
    )


def is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def percentile(values, percent):
    if not values:
        return None
    ordered = sorted(values)
    rank = (len(ordered) - 1) * (percent / 100.0)
    lower = int(math.floor(rank))
    upper = int(math.ceil(rank))
    if lower == upper:
        return ordered[lower]
    weight = rank - lower
    return ordered[lower] * (1.0 - weight) + ordered[upper] * weight


def read_baseline():
    try:
        return json.loads(BASELINE_PATH.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise SystemExit(fail(f"cannot read upstream baseline: {error}"))


def check_provenance(trace, baseline):
    extraction = baseline.get("extraction_commit")
    status = baseline.get("provenance_status")
    if status not in {"resolved", "unresolved"}:
        return fail("invalid provenance_status in upstream baseline")
    if status == "unresolved" and baseline.get("upstream_commit") is not None:
        return fail("unresolved provenance must retain a null upstream_commit")
    if not is_commit(extraction):
        return fail("upstream baseline extraction_commit is not a sha")
    if trace.get("extraction_commit") != extraction:
        return fail(
            f"trace extraction_commit {trace.get('extraction_commit')!r} does not "
            f"match baseline extraction_commit {extraction}"
        )
    if status == "unresolved" and trace.get("imported_upstream_commit") is not None:
        return fail(
            "imports are blocked while upstream provenance is unresolved; trace "
            "declares imported_upstream_commit"
        )
    return None


def presented_frames(events):
    grouped = {}
    for event in events:
        if not isinstance(event, dict):
            continue
        if event.get("name") != PRESENTED_FRAME_EVENT or event.get("ph") != "i":
            continue
        args = event.get("args") or {}
        scenario = args.get("scenario")
        stamp = event.get("ts")
        if not isinstance(scenario, str) or not is_number(stamp):
            continue
        grouped.setdefault(scenario, []).append(float(stamp))
    samples = {}
    for scenario, stamps in grouped.items():
        ordered = sorted(stamps)
        unique = []
        for stamp in ordered:
            if not unique or stamp > unique[-1]:
                unique.append(stamp)
        samples[scenario] = {
            "stamps": unique,
            "sample_count": len(stamps),
            "unique_sample_count": len(unique),
        }
    return samples


def summarize_scenario(sample, summary):
    summary = summary if isinstance(summary, dict) else {}
    sample = sample if isinstance(sample, dict) else {}
    stamps = sample.get("stamps") or []
    sample_count = sample.get("sample_count", len(stamps))
    unique_count = sample.get("unique_sample_count", len(stamps))
    refresh_hz = summary.get("refresh_hz")
    plausible_rate = (
        is_number(refresh_hz) and REFRESH_HZ_MIN <= refresh_hz <= REFRESH_HZ_MAX
    )
    budget_ms = round(1000.0 / refresh_hz, 1) if plausible_rate else None
    intervals = [
        (stamps[index] - stamps[index - 1]) / 1000.0
        for index in range(1, len(stamps))
    ]
    scenario_seconds = (
        (stamps[-1] - stamps[0]) / 1_000_000.0 if len(stamps) >= 2 else 0.0
    )
    result = {
        "refresh_hz": refresh_hz,
        "budget_ms": budget_ms,
        "scale": summary.get("scale"),
        "cpu_percent": summary.get("cpu_percent"),
        "rss_bytes": summary.get("rss_bytes"),
        "scenario_seconds": scenario_seconds,
        "frame_time_ms_p50": percentile(intervals, 50) if intervals else None,
        "frame_time_ms_p95": percentile(intervals, 95) if intervals else None,
        "frame_time_ms_p99": percentile(intervals, 99) if intervals else None,
        "sample_count": sample_count,
        "unique_sample_count": unique_count,
        "interval_count": len(intervals),
        "total_frames": unique_count,
        "expected_frames": None,
        "missed_frames": None,
        "missed_frame_ratio": None,
        "max_interval_ms": max(intervals) if intervals else None,
        "min_interval_ms": min(intervals) if intervals else None,
        "interval_budget_ms": None,
        "sample_density": None,
        "status": "unverified",
        "reason": "",
    }
    if sample_count != unique_count:
        result["reason"] = "duplicate presentation timestamps"
        return result
    if not plausible_rate:
        result["reason"] = f"implausible refresh_hz {refresh_hz!r}"
        return result
    if unique_count < MIN_SCENARIO_SAMPLES or len(intervals) < MIN_SCENARIO_INTERVALS:
        result["reason"] = "insufficient distinct presentation samples"
        return result
    expected_frames = refresh_hz * scenario_seconds
    missed = max(0, int(round(expected_frames - unique_count)))
    result["expected_frames"] = expected_frames
    result["missed_frames"] = missed
    result["missed_frame_ratio"] = (
        missed / expected_frames if expected_frames > 0 else 0.0
    )
    result["interval_budget_ms"] = round(INTERVAL_BUDGET_MULTIPLE * budget_ms, 3)
    result["sample_density"] = (
        unique_count / expected_frames if expected_frames > 0 else 0.0
    )
    if scenario_seconds < REQUIRED_SCENARIO_SECONDS:
        result["reason"] = (
            f"scenario {scenario_seconds:.3f}s below required "
            f"{REQUIRED_SCENARIO_SECONDS:.0f}s"
        )
    elif result["max_interval_ms"] > result["interval_budget_ms"]:
        result["status"] = "investigate"
        result["reason"] = (
            f"interval {result['max_interval_ms']:.1f} ms exceeds "
            f"{result['interval_budget_ms']:.1f} ms budget bound"
        )
    elif not SAMPLE_DENSITY_MIN <= result["sample_density"] <= SAMPLE_DENSITY_MAX:
        result["reason"] = (
            f"sample density {result['sample_density']:.3f} inconsistent with "
            f"refresh_hz {refresh_hz}"
        )
    elif result["missed_frame_ratio"] > MISSED_FRAME_RATIO_LIMIT:
        result["status"] = "investigate"
    else:
        result["status"] = "verified"
    return result


def summarize_runtime_case(stamps, summary):
    summary = summary if isinstance(summary, dict) else {}
    refresh_hz = summary.get("refresh_hz")
    budget_ms = (
        round(1000.0 / refresh_hz, 1) if is_number(refresh_hz) and refresh_hz > 0 else None
    )
    intervals = [
        (stamps[index] - stamps[index - 1]) / 1000.0
        for index in range(1, len(stamps))
    ]
    if len(stamps) < 2 or budget_ms is None:
        return {"status": "unverified", "missed_frames": None, "total_frames": len(stamps)}
    missed = sum(1 for interval in intervals if interval > budget_ms)
    return {
        "status": "verified" if missed == 0 else "investigate",
        "missed_frames": missed,
        "total_frames": len(stamps),
    }


def build_report(trace, commit, required_scenarios):
    baseline = read_baseline()
    rejection = check_provenance(trace, baseline)
    if rejection is not None:
        return None, rejection

    events = trace.get("traceEvents")
    if not isinstance(events, list):
        return None, fail("trace traceEvents must be a list")
    grouped = presented_frames(events)
    scenario_meta = trace.get("scenarios") or {}
    if not isinstance(scenario_meta, dict):
        return None, fail("trace scenarios must be an object")

    summaries = {}
    for name in set(list(scenario_meta.keys()) + list(grouped.keys())):
        summaries[name] = summarize_scenario(
            grouped.get(name, {}), scenario_meta.get(name)
        )

    reasons = []
    for name in required_scenarios:
        summary = summaries.get(name)
        if summary is None or summary["status"] == "unverified":
            detail = summary["reason"] if summary else "scenario missing from trace"
            reasons.append(f"{name}: {detail}")

    required_summaries = [
        summaries[name] for name in required_scenarios if name in summaries
    ]
    evaluated = [
        summary
        for summary in required_summaries
        if summary["status"] in {"verified", "investigate"}
    ]
    if reasons or not evaluated:
        status = "unverified"
    elif any(summary["status"] == "investigate" for summary in evaluated):
        status = "investigate"
    else:
        status = "verified"

    if evaluated:
        investigated = [
            summary for summary in evaluated if summary["status"] == "investigate"
        ]
        pool = investigated or evaluated
        primary = max(pool, key=lambda item: item["missed_frame_ratio"] or 0.0)
    elif required_summaries:
        primary = required_summaries[0]
    else:
        primary = summarize_scenario({}, None)

    frame_p50 = primary.get("frame_time_ms_p50")
    frame_p95 = primary.get("frame_time_ms_p95")
    frame_p99 = primary.get("frame_time_ms_p99")
    missed_frames = primary.get("missed_frames")
    missed_ratio = primary.get("missed_frame_ratio")
    max_interval_ms = primary.get("max_interval_ms")
    min_interval_ms = primary.get("min_interval_ms")
    interval_budget_ms = primary.get("interval_budget_ms")
    sample_density = primary.get("sample_density")
    if status == "unverified":
        frame_p50 = frame_p95 = frame_p99 = None
        missed_frames = missed_ratio = None
        max_interval_ms = min_interval_ms = None
        interval_budget_ms = sample_density = None

    runtime_cases = {}
    for case in RUNTIME_CASES:
        case_sample = grouped.get(case) or {}
        runtime_cases[case] = summarize_runtime_case(
            case_sample.get("stamps") or [],
            (trace.get("runtime_cases") or {}).get(case),
        )

    report = {
        "schema_version": SCHEMA_VERSION,
        "commit": commit,
        "backend": trace.get("backend"),
        "driver": trace.get("driver"),
        "scale": trace.get("scale"),
        "refresh_hz": primary.get("refresh_hz"),
        "budget_ms": primary.get("budget_ms"),
        "scenario_seconds": primary.get("scenario_seconds"),
        "frame_time_ms_p50": frame_p50,
        "frame_time_ms_p95": frame_p95,
        "frame_time_ms_p99": frame_p99,
        "missed_frames": missed_frames,
        "total_frames": primary.get("total_frames"),
        "expected_frames": primary.get("expected_frames"),
        "missed_frame_ratio": missed_ratio,
        "max_interval_ms": max_interval_ms,
        "min_interval_ms": min_interval_ms,
        "interval_budget_ms": interval_budget_ms,
        "sample_density": sample_density,
        "cpu_percent": primary.get("cpu_percent"),
        "rss_bytes": primary.get("rss_bytes"),
        "status": status,
        "unverified_reason": "; ".join(reasons),
        "required_scenarios": list(required_scenarios),
        "scenarios": summaries,
        "runtime_cases": runtime_cases,
        "evidence": {
            "source": "compositor-trace",
            "trace_event": PRESENTED_FRAME_EVENT,
            "extraction_commit": trace.get("extraction_commit"),
            "provenance_status": baseline.get("provenance_status"),
        },
    }
    return report, None


def validate_report(report, commit):
    if not isinstance(report, dict):
        return fail("report root must be an object")
    if report.get("schema_version") != SCHEMA_VERSION:
        return fail("report schema_version must be 1")
    if not is_commit(report.get("commit")):
        return fail("report commit is not a 40-character hexadecimal sha")
    if report["commit"].lower() != commit:
        return fail(
            f"stale commit: report records {report['commit']}, current commit is {commit}"
        )
    for field in REPORT_FIELDS:
        if field not in report:
            return fail(f"report is missing required field: {field}")
    status = report.get("status")
    if status not in {"verified", "investigate", "unverified"}:
        return fail(f"invalid report status: {status}")
    if status == "unverified":
        print(
            f"report is unverified: {report.get('unverified_reason') or 'no samples'}",
            file=sys.stderr,
        )
        return EXIT_UNVERIFIED
    refresh_hz = report["refresh_hz"]
    if not is_number(refresh_hz) or refresh_hz <= 0:
        return fail("report refresh_hz must be a positive number")
    expected_budget = round(1000.0 / refresh_hz, 1)
    if not is_number(report["budget_ms"]) or abs(report["budget_ms"] - expected_budget) > 0.05:
        return fail(
            f"budget mismatch: refresh {refresh_hz} Hz requires {expected_budget} ms, "
            f"report records {report['budget_ms']}"
        )
    for field in ("frame_time_ms_p50", "frame_time_ms_p95", "frame_time_ms_p99"):
        if not is_number(report[field]):
            return fail(f"missing frame timing: {field}")
    if not is_number(report["scenario_seconds"]) or report["scenario_seconds"] < REQUIRED_SCENARIO_SECONDS:
        return fail("report scenario_seconds below required 60 second window")
    ratio = report["missed_frame_ratio"]
    if not is_number(ratio) or not 0.0 <= ratio <= 1.0:
        return fail("report missed_frame_ratio out of range")
    if not is_number(report["total_frames"]):
        return fail("report total_frames must be a number")
    top_expected = refresh_hz * report["scenario_seconds"]
    top_missed = max(0, int(round(top_expected - report["total_frames"])))
    if report["missed_frames"] != top_missed:
        return fail("report missed_frames inconsistent with expected frame count")
    top_ratio = top_missed / top_expected if top_expected > 0 else 0.0
    if abs(ratio - top_ratio) > 1e-9:
        return fail("report missed_frame_ratio inconsistent with expected frame count")
    if (
        not is_number(report["expected_frames"])
        or abs(report["expected_frames"] - top_expected) > 0.5
    ):
        return fail(
            "report expected_frames inconsistent with refresh_hz and scenario_seconds"
        )
    top_max_interval = report["max_interval_ms"]
    top_min_interval = report["min_interval_ms"]
    top_interval_budget = report["interval_budget_ms"]
    top_density = report["sample_density"]
    if not all(
        is_number(value)
        for value in (top_max_interval, top_min_interval, top_interval_budget, top_density)
    ):
        return fail("report lacks interval or density evidence")
    if top_min_interval < 0 or top_max_interval < top_min_interval:
        return fail("report interval evidence is inconsistent")
    expected_interval_budget = round(INTERVAL_BUDGET_MULTIPLE * expected_budget, 3)
    if abs(top_interval_budget - expected_interval_budget) > 0.05:
        return fail("report interval budget bound inconsistent with refresh_hz")
    recomputed_density = (
        report["total_frames"] / top_expected if top_expected > 0 else 0.0
    )
    if abs(top_density - recomputed_density) > 1e-6:
        return fail(
            "report sample_density inconsistent with refresh_hz and scenario_seconds"
        )
    if status == "investigate":
        if top_ratio <= MISSED_FRAME_RATIO_LIMIT and top_max_interval <= top_interval_budget:
            return fail(
                "investigate status requires a missed frame ratio above 5 percent "
                "or an interval above the budget bound"
            )
    if status == "verified":
        if top_ratio > MISSED_FRAME_RATIO_LIMIT:
            return fail("verified status contradicts missed frame ratio above 5 percent")
        if top_max_interval > top_interval_budget:
            return fail(
                "verified status contradicts an interval above the budget bound"
            )
    scenarios = report.get("scenarios")
    if not isinstance(scenarios, dict):
        return fail("report scenarios must be an object")
    required = report.get("required_scenarios")
    if not isinstance(required, list) or not required:
        return fail("report required_scenarios must be a non-empty list")
    for name in required:
        summary = scenarios.get(name)
        if not isinstance(summary, dict):
            return fail(f"required scenario missing from report: {name}")
        scenario_status = summary.get("status")
        if scenario_status not in {"verified", "investigate"}:
            return fail(f"required scenario {name} is not evaluated")
        scenario_rate = summary.get("refresh_hz")
        if (
            not is_number(scenario_rate)
            or not REFRESH_HZ_MIN <= scenario_rate <= REFRESH_HZ_MAX
        ):
            return fail(f"required scenario {name} has implausible refresh_hz")
        counts = (
            summary.get("sample_count"),
            summary.get("unique_sample_count"),
            summary.get("interval_count"),
        )
        if not all(is_number(value) for value in counts):
            return fail(f"required scenario {name} lacks sample accounting")
        sample_count, unique_count, interval_count = counts
        if sample_count != unique_count:
            return fail(
                f"required scenario {name} has duplicate presentation timestamps"
            )
        if unique_count < MIN_SCENARIO_SAMPLES or interval_count < MIN_SCENARIO_INTERVALS:
            return fail(f"required scenario {name} has too few distinct samples")
        scenario_ratio = summary.get("missed_frame_ratio")
        if not is_number(scenario_ratio) or not 0.0 <= scenario_ratio <= 1.0:
            return fail(f"required scenario {name} missed_frame_ratio out of range")
        scenario_seconds = summary.get("scenario_seconds")
        if (
            not is_number(scenario_seconds)
            or scenario_seconds < REQUIRED_SCENARIO_SECONDS
        ):
            return fail(
                f"required scenario {name} scenario_seconds below required window"
            )
        recomputed_expected = scenario_rate * scenario_seconds
        expected_frames = summary.get("expected_frames")
        if (
            not is_number(expected_frames)
            or abs(expected_frames - recomputed_expected) > 0.5
        ):
            return fail(
                f"required scenario {name} expected_frames inconsistent with "
                f"refresh_hz and scenario_seconds"
            )
        derived_missed = max(0, int(round(recomputed_expected - unique_count)))
        if (
            not is_number(summary.get("missed_frames"))
            or summary["missed_frames"] != derived_missed
        ):
            return fail(
                f"required scenario {name} missed_frames inconsistent with "
                f"expected frame count"
            )
        derived_ratio = (
            derived_missed / recomputed_expected if recomputed_expected > 0 else 0.0
        )
        if abs(scenario_ratio - derived_ratio) > 1e-9:
            return fail(
                f"required scenario {name} missed_frame_ratio inconsistent with "
                f"expected frame count"
            )
        scenario_max_interval = summary.get("max_interval_ms")
        scenario_min_interval = summary.get("min_interval_ms")
        scenario_interval_budget = summary.get("interval_budget_ms")
        scenario_density = summary.get("sample_density")
        if not all(
            is_number(value)
            for value in (
                scenario_max_interval,
                scenario_min_interval,
                scenario_interval_budget,
                scenario_density,
            )
        ):
            return fail(
                f"required scenario {name} lacks interval or density evidence"
            )
        if scenario_min_interval < 0 or scenario_max_interval < scenario_min_interval:
            return fail(
                f"required scenario {name} interval evidence is inconsistent"
            )
        scenario_budget = round(1000.0 / scenario_rate, 1)
        scenario_bound = round(INTERVAL_BUDGET_MULTIPLE * scenario_budget, 3)
        if abs(scenario_interval_budget - scenario_bound) > 0.05:
            return fail(
                f"required scenario {name} interval budget bound inconsistent "
                f"with refresh_hz"
            )
        mean_interval = scenario_seconds * 1000.0 / interval_count
        if scenario_max_interval < mean_interval - 1e-6:
            return fail(
                f"required scenario {name} maximum interval below the mean interval"
            )
        if scenario_min_interval > mean_interval + 1e-6:
            return fail(
                f"required scenario {name} minimum interval above the mean interval"
            )
        scenario_density_recomputed = (
            unique_count / recomputed_expected if recomputed_expected > 0 else 0.0
        )
        if abs(scenario_density - scenario_density_recomputed) > 1e-6:
            return fail(
                f"required scenario {name} sample_density inconsistent with "
                f"refresh_hz and scenario_seconds"
            )
        if scenario_max_interval > scenario_interval_budget:
            derived_status = "investigate"
        elif not SAMPLE_DENSITY_MIN <= scenario_density <= SAMPLE_DENSITY_MAX:
            derived_status = "unverified"
        elif scenario_ratio > MISSED_FRAME_RATIO_LIMIT:
            derived_status = "investigate"
        else:
            derived_status = "verified"
        if scenario_status != derived_status:
            return fail(
                f"required scenario {name} status {scenario_status} contradicts "
                f"its interval, density and missed-frame evidence "
                f"({derived_status})"
            )
    if status == "verified":
        for name in required:
            if scenarios[name]["status"] != "verified":
                return fail(
                    f"verified report has a non-verified required scenario: {name}"
                )
    if status == "investigate" and not any(
        scenarios[name]["status"] == "investigate" for name in required
    ):
        return fail("investigate report has no investigating required scenario")
    print(f"rendering report accepted for commit {commit} with status {status}")
    return EXIT_INVESTIGATE if status == "investigate" else EXIT_VERIFIED


def label_trace(trace, manifest):
    if not isinstance(trace, dict):
        raise SystemExit(fail("raw trace root must be an object"))
    events = trace.get("traceEvents")
    if not isinstance(events, list):
        raise SystemExit(fail("raw trace traceEvents must be a list"))
    windows = manifest.get("windows")
    if not isinstance(windows, list) or not windows:
        raise SystemExit(fail("label manifest must list at least one window"))
    normalized = []
    for window in windows:
        if not isinstance(window, dict):
            raise SystemExit(fail("each label window must be an object"))
        scenario = window.get("scenario")
        start = window.get("start_us")
        end = window.get("end_us")
        if not isinstance(scenario, str) or not scenario:
            raise SystemExit(fail("each label window needs a scenario name"))
        if not is_number(start) or not is_number(end) or end <= start:
            raise SystemExit(fail(f"window {scenario} needs start_us below end_us"))
        normalized.append(window)
    labeled = []
    for event in events:
        if (
            isinstance(event, dict)
            and event.get("name") == PRESENTED_FRAME_EVENT
            and event.get("ph") == "i"
        ):
            stamp = event.get("ts")
            match = None
            if is_number(stamp):
                for window in normalized:
                    if window["start_us"] <= stamp < window["end_us"]:
                        match = window
                        break
            if match is not None:
                event = dict(event)
                args = dict(event.get("args") or {})
                args["scenario"] = match["scenario"]
                event["args"] = args
        labeled.append(event)
    scenarios = {}
    runtime_cases = {}
    for window in normalized:
        meta = {
            "refresh_hz": window.get("refresh_hz", manifest.get("refresh_hz")),
            "scale": window.get("scale", manifest.get("scale")),
            "cpu_percent": window.get("cpu_percent"),
            "rss_bytes": window.get("rss_bytes"),
            "duration_us": window["end_us"] - window["start_us"],
        }
        target = runtime_cases if window.get("runtime") else scenarios
        target[window["scenario"]] = meta
    return {
        "schema_version": SCHEMA_VERSION,
        "extraction_commit": manifest.get("extraction_commit", trace.get("extraction_commit")),
        "imported_upstream_commit": manifest.get("imported_upstream_commit"),
        "backend": manifest.get("backend", trace.get("backend")),
        "driver": manifest.get("driver", trace.get("driver")),
        "scale": manifest.get("scale", trace.get("scale")),
        "refresh_hz": manifest.get("refresh_hz", trace.get("refresh_hz")),
        "scenarios": scenarios,
        "runtime_cases": runtime_cases,
        "traceEvents": labeled,
    }


def load_json(path, label):
    try:
        return json.loads(pathlib.Path(path).read_text())
    except OSError as error:
        raise SystemExit(fail(f"cannot read {label}: {error}"))
    except json.JSONDecodeError as error:
        raise SystemExit(fail(f"{label} is not valid json: {error}"))


def parse_scenarios(value):
    names = tuple(name.strip() for name in value.split(",") if name.strip())
    return names or REQUIRED_SCENARIOS


def main(argv):
    parser = argparse.ArgumentParser()
    subparsers = parser.add_subparsers(dest="command", required=True)

    collect = subparsers.add_parser("collect")
    collect.add_argument("--trace", required=True)
    collect.add_argument("--commit", required=True)
    collect.add_argument("--output", required=True)
    collect.add_argument("--required-scenarios", default=",".join(REQUIRED_SCENARIOS))

    validate = subparsers.add_parser("validate")
    validate.add_argument("--report", required=True)
    validate.add_argument("--commit", required=True)

    label = subparsers.add_parser("label")
    label.add_argument("--trace", required=True)
    label.add_argument("--windows", required=True)
    label.add_argument("--output", required=True)

    args = parser.parse_args(argv)

    if args.command == "label":
        trace = load_json(args.trace, "trace")
        manifest = load_json(args.windows, "label manifest")
        if not isinstance(manifest, dict):
            return fail("label manifest root must be an object")
        labeled = label_trace(trace, manifest)
        pathlib.Path(args.output).write_text(
            json.dumps(labeled, indent=2, sort_keys=True) + "\n"
        )
        print(f"labeled trace written to {args.output}")
        return EXIT_VERIFIED

    if not is_commit(args.commit):
        return fail("commit argument is not a 40-character hexadecimal sha")
    commit = args.commit.lower()

    if args.command == "collect":
        trace = load_json(args.trace, "trace")
        if not isinstance(trace, dict):
            return fail("trace root must be an object")
        report, rejection = build_report(
            trace, commit, parse_scenarios(args.required_scenarios)
        )
        if rejection is not None:
            return rejection
        output = pathlib.Path(args.output)
        output.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
        if report["status"] == "unverified":
            print(
                f"rendering report unverified: {report['unverified_reason']}",
                file=sys.stderr,
            )
            return EXIT_UNVERIFIED
        if report["status"] == "investigate":
            print(
                f"rendering report requires investigation: "
                f"{report['missed_frame_ratio']:.4f} missed frames",
                file=sys.stderr,
            )
            return EXIT_INVESTIGATE
        print(f"rendering report verified for commit {commit}")
        return EXIT_VERIFIED

    report = load_json(args.report, "report")
    return validate_report(report, commit)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
