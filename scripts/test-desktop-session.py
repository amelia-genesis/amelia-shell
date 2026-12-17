#!/usr/bin/env python3
import argparse
import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
LAUNCHER = ROOT / "debian/bin/amelia-session"
DEFAULT_PROBE = ROOT / "out/desktop-tests/wayland_probe"
MATRIX = ROOT / "docs/amelia/application-matrix.json"
EXO_SOCKET = "exo-wayland-desktop-probe"


def git_commit():
    for key in ("AMELIA_COMMIT", "GITHUB_SHA"):
        value = os.environ.get(key)
        if value:
            return value
    try:
        result = subprocess.run(
            ["git", "-C", str(ROOT), "rev-parse", "HEAD"],
            capture_output=True,
            text=True,
            check=True,
        )
        return result.stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def query_status(session_dir, timeout=2.0):
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.settimeout(timeout)
            peer.connect(str(session_dir / "control.sock"))
            peer.sendall(b"status\n")
            response = b""
            while b"\n" not in response and len(response) <= 4096:
                chunk = peer.recv(4097 - len(response))
                if not chunk:
                    break
                response += chunk
    except OSError:
        return None
    try:
        status = json.loads(response.decode())
    except (ValueError, UnicodeError):
        return None
    if type(status) is not dict or status.get("schema_version") != 1:
        return None
    return status


def wait_ready(runtime, deadline):
    while time.monotonic() < deadline:
        for session_dir in sorted(runtime.glob("amelia-session.*")):
            status = query_status(session_dir)
            if status and status.get("ready") is True:
                return session_dir, status
        time.sleep(0.1)
    return None, None


def terminate(process, timeout=5.0):
    started = time.monotonic()
    process.terminate()
    try:
        process.wait(timeout=timeout)
        clean = True
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=timeout)
        clean = False
    return clean, time.monotonic() - started


def write_report(path, report):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")


def load_application_matrix():
    if not MATRIX.is_file():
        return None, f"missing {MATRIX}"
    try:
        matrix = json.loads(MATRIX.read_text())
    except (OSError, ValueError) as error:
        return None, f"unreadable {MATRIX}: {error}"
    if type(matrix) is not dict or matrix.get("schema_version") != 1:
        return None, "application matrix schema_version is not 1"
    applications = matrix.get("applications")
    if type(applications) is not list or not applications:
        return None, "application matrix has no application rows"
    summary = {
        "applications": len(applications),
        "automated_probes": len(matrix.get("automated_probes", [])),
        "manual_results": len(matrix.get("manual_results", [])),
        "code_corrections": len(matrix.get("code_corrections", [])),
        "review_focus": len(matrix.get("review_focus", [])),
        "hardware_only": len(matrix.get("hardware_only", [])),
        "unverified_code_corrections": sum(
            1 for entry in matrix.get("code_corrections", [])
            if entry.get("verified") is not True or entry.get("compiled") is not True
        ),
        "path": str(MATRIX.relative_to(ROOT)),
    }
    return matrix, json.dumps(summary, sort_keys=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description="Run the Amelia desktop session runtime gate.")
    parser.add_argument("--shell", required=True)
    parser.add_argument("--report", required=True)
    parser.add_argument("--probe", default=str(DEFAULT_PROBE))
    parser.add_argument("--mode", default="")
    parser.add_argument("--timeout", type=float, default=20.0)
    args = parser.parse_args(argv)

    shell = pathlib.Path(args.shell).resolve()
    probe = pathlib.Path(args.probe).resolve()
    report_path = pathlib.Path(args.report)
    mode = args.mode or ("nested-x11" if os.environ.get("DISPLAY") else "drm")
    checks = []
    report = {
        "schema_version": 1,
        "commit": git_commit(),
        "mode": mode,
        "checks": checks,
        "degraded": [],
        "application_matrix": {},
        "result": "fail",
    }

    matrix, matrix_detail = load_application_matrix()
    checks.append({"name": "application-matrix",
                   "status": "pass" if matrix else "fail",
                   "detail": matrix_detail})
    if matrix:
        report["application_matrix"] = json.loads(matrix_detail)

    blockers = []
    if not (shell.is_file() and os.access(shell, os.X_OK)):
        checks.append({"name": "shell-binary", "status": "blocked",
                       "detail": f"missing executable {shell}"})
        blockers.append(str(shell))
    if not (probe.is_file() and os.access(probe, os.X_OK)):
        checks.append({"name": "wayland-probe", "status": "blocked",
                       "detail": f"missing executable {probe}; build with cmake -S tests/desktop -B out/desktop-tests"})
        blockers.append(str(probe))
    if blockers:
        report["result"] = "blocked"
        report["blocked"] = blockers
        write_report(report_path, report)
        sys.stderr.write("desktop runtime gate blocked: missing prerequisite(s): "
                         + ", ".join(blockers) + "\n")
        return 3

    with tempfile.TemporaryDirectory(prefix="amelia-desktop-") as temp:
        temp_path = pathlib.Path(temp)
        runtime = temp_path / "runtime"
        runtime.mkdir(mode=0o700)
        env = dict(os.environ)
        env["XDG_RUNTIME_DIR"] = str(runtime)
        env["AMELIA_SHELL_BIN"] = str(shell)
        env["AMELIA_EXO_SOCKET"] = EXO_SOCKET
        env.pop("AMELIA_SESSION_DIR", None)
        env.pop("AMELIA_SESSION_TOKEN", None)
        command = [str(LAUNCHER)]
        if mode == "nested-x11":
            command += ["--ozone-platform=x11", "--ash-host-window-bounds=1280x720"]
        log_path = temp_path / "session.log"
        with log_path.open("w") as log:
            session = subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT)
        started_at = time.monotonic()
        try:
            session_dir, status = wait_ready(runtime, started_at + args.timeout)
            if status is None:
                checks.append({"name": "session-ready", "status": "fail",
                               "detail": f"no ready control socket within {args.timeout:.0f}s"})
            else:
                checks.append({"name": "session-ready", "status": "pass",
                               "detail": f"ready after {time.monotonic() - started_at:.2f}s"})
                checks.append({"name": "mandatory-helpers-ready",
                               "status": "pass" if status.get("mandatory_helpers_ready") else "fail",
                               "detail": json.dumps(status, sort_keys=True)})
                probe_env = {"XDG_RUNTIME_DIR": str(runtime), "WAYLAND_DISPLAY": EXO_SOCKET}
                try:
                    outcome = subprocess.run([str(probe), "5"], env=probe_env,
                                             capture_output=True, text=True, timeout=10)
                    detail = (outcome.stdout + outcome.stderr).strip()
                    checks.append({"name": "wayland-frame-and-buffer-release",
                                   "status": "pass" if outcome.returncode == 0 else "fail",
                                   "detail": detail})
                except subprocess.TimeoutExpired:
                    checks.append({"name": "wayland-frame-and-buffer-release", "status": "fail",
                                   "detail": "probe timed out"})
        finally:
            clean, elapsed = terminate(session)
            checks.append({"name": "clean-session-exit",
                           "status": "pass" if clean and elapsed < 5 else "fail",
                           "detail": f"exit {session.returncode} in {elapsed:.2f}s"})
        remaining = list(runtime.glob("amelia-session.*"))
        checks.append({"name": "session-directory-removed",
                       "status": "pass" if not remaining else "fail",
                       "detail": f"{len(remaining)} session directories remain"})
        text = log_path.read_text(errors="replace")
        prefix = "amelia-session: degraded:"
        report["degraded"] = sorted(
            line.split(prefix, 1)[1].strip() for line in text.splitlines() if prefix in line
        )
        if "amelia-session: mandatory helper failed:" in text:
            checks.append({"name": "no-mandatory-helper-failure", "status": "fail",
                           "detail": "launcher reported a mandatory helper failure"})

    report["result"] = "pass" if all(check["status"] == "pass" for check in checks) else "fail"
    write_report(report_path, report)
    for check in checks:
        sys.stdout.write(f"{check['status']:8} {check['name']}: {check['detail']}\n")
    return 0 if report["result"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
