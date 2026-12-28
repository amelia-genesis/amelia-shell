#!/usr/bin/env python3
import argparse
import json
import pathlib
import sys

SCHEMA_VERSION = 1
HEX_DIGITS = frozenset("0123456789abcdef")
MANDATORY_CHECKS = (
    "password-incorrect",
    "password-correct",
    "backend-failure",
    "lock-suspend-resume",
    "repeated-suspend",
    "session-switching",
    "nested-non-interference",
)
MINIMUM_CYCLES = (
    ("lock_unlock", 10),
    ("suspend_resume", 5),
)
REQUIRED_FIELDS = (
    "schema_version",
    "commit",
    "machine_id",
    "gpu",
    "driver",
    "packages",
    "display_manager",
    "cycles",
    "checks",
    "result",
)
DAILY_USE_REQUIRED_FIELDS = (
    "schema_version",
    "kind",
    "commit",
    "package",
    "environment",
    "sessions",
    "work_session",
    "scenarios",
    "support_claims",
    "result",
)
DAILY_USE_SCENARIOS = (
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
CAPABILITY_SCENARIOS = {
    "desktop.native-wayland": ("native-wayland",),
    "desktop.xwayland": ("xwayland",),
    "desktop.vietnamese-input": ("vietnamese-input",),
    "desktop.clipboard": ("clipboard",),
    "desktop.application-launch": ("shelf-launch", "dbus-activation"),
    "desktop.notifications": ("notifications",),
    "desktop.audio": ("audio",),
    "desktop.wifi": ("wifi",),
    "portal.settings": ("settings-portal",),
    "portal.screenshot": ("screenshot",),
    "portal.screencast": ("screencast",),
    "portal.wallpaper": ("wallpaper-portal",),
    "portal.inhibit": ("inhibit-portal",),
    "desktop.lock": ("screen-lock",),
    "desktop.suspend-resume": ("suspend-resume",),
    "desktop.logout": ("logout",),
    "desktop.rendering": ("rendering",),
}
MINIMUM_SESSION_COUNT = 10
MINIMUM_WORK_SESSION_SECONDS = 7200


def reject(message):
    print(f"reject: {message}", file=sys.stderr)
    return 1


def is_commit(value):
    return (
        isinstance(value, str)
        and len(value) == 40
        and set(value.lower()) <= HEX_DIGITS
    )


def is_text(value):
    return isinstance(value, str) and value.strip() != ""


def is_sha256(value):
    return (
        isinstance(value, str)
        and len(value) == 64
        and set(value.lower()) <= HEX_DIGITS
    )


def validate(data, commit):
    if not isinstance(data, dict):
        return reject("report root must be an object")
    for field in REQUIRED_FIELDS:
        if field not in data:
            return reject(f"report is missing required field: {field}")
    if data["schema_version"] != SCHEMA_VERSION:
        return reject("report schema_version must be 1")
    if not is_commit(data["commit"]):
        return reject("report commit is not a 40-character hexadecimal sha")
    if data["commit"].lower() != commit:
        return reject(
            f"stale commit: report records {data['commit']}, current commit is {commit}"
        )
    for field in ("machine_id", "gpu", "driver", "display_manager"):
        if not is_text(data[field]):
            return reject(f"report field {field} must be a non-empty string")
    packages = data["packages"]
    if (
        not isinstance(packages, list)
        or not packages
        or not all(is_text(item) for item in packages)
    ):
        return reject("report packages must be a non-empty list of strings")
    cycles = data["cycles"]
    if not isinstance(cycles, dict):
        return reject("report cycles must be an object")
    for name, minimum in MINIMUM_CYCLES:
        value = cycles.get(name)
        if isinstance(value, bool) or not isinstance(value, int) or value < minimum:
            return reject(f"missing {name} cycles: {minimum} required")
    checks = data["checks"]
    if not isinstance(checks, list):
        return reject("report checks must be a list")
    recorded = {}
    for entry in checks:
        if not isinstance(entry, dict) or not is_text(entry.get("id")):
            return reject("each check must be an object with a textual id")
        if entry["id"] in recorded:
            return reject(f"duplicate check: {entry['id']}")
        if entry.get("result") != "pass":
            return reject(f"check {entry['id']} did not pass")
        recorded[entry["id"]] = entry
    for check in MANDATORY_CHECKS:
        if check not in recorded:
            return reject(f"missing mandatory check: {check}")
    if data["result"] != "pass":
        return reject(f"report result is {data['result']}, not pass")
    print(f"hardware report accepted for commit {commit}")
    return 0


def validate_daily_use(data, commit, package_sha256):
    if not isinstance(data, dict):
        return reject("daily-use report root must be an object")
    for field in DAILY_USE_REQUIRED_FIELDS:
        if field not in data:
            return reject(f"daily-use report is missing required field: {field}")
    if data["schema_version"] != SCHEMA_VERSION:
        return reject("daily-use report schema_version must be 1")
    if data["kind"] != "daily-use":
        return reject("daily-use report kind must be daily-use")
    if not is_commit(data["commit"]):
        return reject("daily-use report commit is not a 40-character hexadecimal sha")
    if data["commit"].lower() != commit:
        return reject(
            f"stale commit: report records {data['commit']}, current commit is {commit}"
        )
    package = data["package"]
    if not isinstance(package, dict):
        return reject("package must be an object")
    if not is_text(package.get("name")):
        return reject("package name must be a non-empty string")
    recorded_hash = package.get("sha256")
    if not is_sha256(recorded_hash):
        return reject("package sha256 must be a 64-character hexadecimal sha256")
    if recorded_hash.lower() != package_sha256:
        return reject(
            f"wrong package hash: report records {recorded_hash}, expected {package_sha256}"
        )
    environment = data["environment"]
    if not isinstance(environment, dict):
        return reject("environment must be an object")
    for field in ("machine_id", "distro", "kernel", "gpu", "driver", "display_manager"):
        if not is_text(environment.get(field)):
            return reject(f"environment field {field} must be a non-empty string")
    environment_packages = environment.get("packages")
    if (
        not isinstance(environment_packages, list)
        or not environment_packages
        or not all(is_text(item) for item in environment_packages)
    ):
        return reject("environment packages must be a non-empty list of strings")
    sessions = data["sessions"]
    if not isinstance(sessions, dict):
        return reject("sessions must be an object")
    for field in ("starts", "exits"):
        value = sessions.get(field)
        if (
            isinstance(value, bool)
            or not isinstance(value, int)
            or value < MINIMUM_SESSION_COUNT
        ):
            return reject(f"missing {field} session count: {MINIMUM_SESSION_COUNT} required")
    work_session = data["work_session"]
    if not isinstance(work_session, dict):
        return reject("work_session must be an object")
    duration = work_session.get("duration_seconds")
    if (
        isinstance(duration, bool)
        or not isinstance(duration, int)
        or duration < MINIMUM_WORK_SESSION_SECONDS
    ):
        return reject(
            f"work session must last at least {MINIMUM_WORK_SESSION_SECONDS} seconds"
        )
    if work_session.get("uninterrupted") is not True:
        return reject("work session must record uninterrupted: true")
    if not is_text(work_session.get("log")):
        return reject("work session log must be a non-empty string")
    scenarios = data["scenarios"]
    if not isinstance(scenarios, list):
        return reject("scenarios must be a list")
    recorded = {}
    for entry in scenarios:
        if not isinstance(entry, dict) or not is_text(entry.get("id")):
            return reject("each scenario must be an object with a textual id")
        scenario_id = entry["id"]
        if scenario_id in recorded:
            return reject(f"duplicate scenario: {scenario_id}")
        if entry.get("result") not in ("pass", "fail"):
            return reject(f"scenario {scenario_id} result must be pass or fail")
        if not is_text(entry.get("evidence")):
            return reject(f"scenario {scenario_id} evidence log must be a non-empty string")
        recorded[scenario_id] = entry
    claims = data["support_claims"]
    if not isinstance(claims, list):
        return reject("support_claims must be a list")
    seen_claims = set()
    for claim in claims:
        if not is_text(claim):
            return reject("each support claim must be a capability id string")
        if claim in seen_claims:
            return reject(f"duplicate support claim: {claim}")
        seen_claims.add(claim)
        if claim not in CAPABILITY_SCENARIOS:
            return reject(f"unknown support claim capability: {claim}")
        for scenario_id in CAPABILITY_SCENARIOS[claim]:
            entry = recorded.get(scenario_id)
            if entry is None:
                return reject(
                    f"support claim {claim} rejected: missing scenario {scenario_id}"
                )
            if entry["result"] != "pass":
                return reject(
                    f"support claim {claim} rejected: scenario {scenario_id} did not pass"
                )
    for scenario_id in DAILY_USE_SCENARIOS:
        entry = recorded.get(scenario_id)
        if entry is None:
            return reject(f"missing required scenario: {scenario_id}")
        if entry["result"] != "pass":
            return reject(f"required scenario {scenario_id} did not pass")
    if data["result"] != "pass":
        return reject(f"daily-use report result is {data['result']}, not pass")
    print(
        f"daily-use acceptance report accepted for commit {commit} package {package_sha256}"
    )
    return 0


def main(argv):
    parser = argparse.ArgumentParser()
    parser.add_argument("--report", required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument(
        "--kind",
        choices=("hardware", "daily-use"),
        default="hardware",
    )
    parser.add_argument("--package-sha256")
    args = parser.parse_args(argv)
    if not is_commit(args.commit):
        return reject("commit argument is not a 40-character hexadecimal sha")
    commit = args.commit.lower()
    package_sha256 = None
    if args.kind == "daily-use":
        if not is_sha256(args.package_sha256):
            return reject(
                "package sha256 argument is not a 64-character hexadecimal sha256"
            )
        package_sha256 = args.package_sha256.lower()
    path = pathlib.Path(args.report)
    try:
        raw = path.read_text()
    except OSError as error:
        return reject(f"cannot read report: {error}")
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as error:
        return reject(f"report is not valid json: {error}")
    if args.kind == "daily-use":
        return validate_daily_use(data, commit, package_sha256)
    return validate(data, commit)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
