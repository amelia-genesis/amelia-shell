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


def main(argv):
    parser = argparse.ArgumentParser()
    parser.add_argument("--report", required=True)
    parser.add_argument("--commit", required=True)
    args = parser.parse_args(argv)
    if not is_commit(args.commit):
        return reject("commit argument is not a 40-character hexadecimal sha")
    commit = args.commit.lower()
    path = pathlib.Path(args.report)
    try:
        raw = path.read_text()
    except OSError as error:
        return reject(f"cannot read report: {error}")
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as error:
        return reject(f"report is not valid json: {error}")
    return validate(data, commit)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
