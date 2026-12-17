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
    for stamps in grouped.values():
        stamps.sort()
    return grouped


def summarize_scenario(stamps, summary):
    summary = summary if isinstance(summary, dict) else {}
    refresh_hz = summary.get("refresh_hz")
    budget_ms = (
        round(1000.0 / refresh_hz, 1) if is_number(refresh_hz) and refresh_hz > 0 else None
    )
    intervals = [
        (stamps[index] - stamps[index - 1]) / 1000.0
        for index in range(1, len(stamps))
    ]
    scenario_seconds = (stamps[-1] - stamps[0]) / 1_000_000.0 if len(stamps) >= 2 else 0.0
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
        "total_frames": len(stamps),
        "missed_frames": None,
        "missed_frame_ratio": None,
        "status": "unverified",
        "reason": "",
    }
    if len(stamps) < 2 or budget_ms is None:
        result["reason"] = "no per-frame presentation samples"
        return result
    missed = sum(1 for interval in intervals if interval > budget_ms)
    result["missed_frames"] = missed
    result["missed_frame_ratio"] = missed / len(stamps)
    if scenario_seconds < REQUIRED_SCENARIO_SECONDS:
        result["reason"] = (
            f"scenario {scenario_seconds:.3f}s below required "
            f"{REQUIRED_SCENARIO_SECONDS:.0f}s"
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
            grouped.get(name, []), scenario_meta.get(name)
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
        primary = max(evaluated, key=lambda item: item["missed_frame_ratio"])
    elif required_summaries:
        primary = required_summaries[0]
    else:
        primary = summarize_scenario([], None)

    frame_p50 = primary.get("frame_time_ms_p50")
    frame_p95 = primary.get("frame_time_ms_p95")
    frame_p99 = primary.get("frame_time_ms_p99")
    missed_frames = primary.get("missed_frames")
    missed_ratio = primary.get("missed_frame_ratio")
    if status == "unverified":
        frame_p50 = frame_p95 = frame_p99 = None
        missed_frames = missed_ratio = None

    runtime_cases = {}
    for case in RUNTIME_CASES:
        runtime_cases[case] = summarize_runtime_case(
            grouped.get(case, []), (trace.get("runtime_cases") or {}).get(case)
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
        "missed_frame_ratio": missed_ratio,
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
    if status == "investigate" and ratio <= MISSED_FRAME_RATIO_LIMIT:
        return fail("investigate status requires missing frame ratio above 5 percent")
    if status == "verified" and ratio > MISSED_FRAME_RATIO_LIMIT:
        return fail("verified status contradicts missed frame ratio above 5 percent")
    print(f"rendering report accepted for commit {commit} with status {status}")
    return EXIT_INVESTIGATE if status == "investigate" else EXIT_VERIFIED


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

    args = parser.parse_args(argv)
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
