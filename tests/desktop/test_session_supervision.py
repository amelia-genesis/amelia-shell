import json
import os
import pathlib
import subprocess
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
LAUNCHER = ROOT / "debian/bin/amelia-session"


def stop_process(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=2)


def shell_fixture(exo=True, control=True, children=0, ignore_term=False, lifetime=None):
    lines = [
        "import json, os, pathlib, signal, socket, subprocess, sys, time",
        'home = pathlib.Path(os.environ["HOME"])',
        'session = pathlib.Path(os.environ["AMELIA_SESSION_DIR"])',
        'runtime = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])',
        'exo = next(arg.split("=", 1)[1] for arg in sys.argv if arg.startswith("--wayland-server-socket="))',
    ]
    if exo:
        lines.append('socket.socket(socket.AF_UNIX).bind(str(runtime / exo))')
    if control:
        lines.append('socket.socket(socket.AF_UNIX).bind(str(session / "control.sock"))')
    lines.append("children = []")
    for _ in range(children):
        lines.append(
            "child = subprocess.Popen([sys.executable, '-c', 'import signal,time; "
            "signal.signal(signal.SIGTERM, signal.SIG_IGN); print(\"ready\", flush=True); "
            "time.sleep(60)'], stdout=subprocess.PIPE, text=True)"
        )
        lines.append('assert child.stdout.readline().strip() == "ready"')
        lines.append("children.append(child.pid)")
    lines.append('pathlib.Path(home, "shell.json").write_text(json.dumps([os.getpid()] + children))')
    if ignore_term:
        lines.append("signal.signal(signal.SIGTERM, signal.SIG_IGN)")
    if lifetime is None:
        lines.append("while True:")
        lines.append("    time.sleep(0.05)")
    else:
        lines.append("time.sleep(%r)" % lifetime)
        lines.append("sys.exit(0)")
    return "\n".join(lines) + "\n"


def sommelier_fixture(children=0, ignore_term=True):
    lines = [
        "import json, os, pathlib, signal, socket, subprocess, sys, time",
        'home = pathlib.Path(os.environ["HOME"])',
        'runtime = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])',
        'name = next(arg.split("=", 1)[1] for arg in sys.argv if arg.startswith("--socket="))',
        'socket.socket(socket.AF_UNIX).bind(str(runtime / name))',
        "children = []",
    ]
    for _ in range(children):
        lines.append(
            "child = subprocess.Popen([sys.executable, '-c', 'import signal,time; "
            "signal.signal(signal.SIGTERM, signal.SIG_IGN); print(\"ready\", flush=True); "
            "time.sleep(60)'], stdout=subprocess.PIPE, text=True)"
        )
        lines.append('assert child.stdout.readline().strip() == "ready"')
        lines.append("children.append(child.pid)")
    lines.append('pathlib.Path(home, "sommelier.json").write_text(json.dumps([os.getpid()] + children))')
    if ignore_term:
        lines.append("signal.signal(signal.SIGTERM, signal.SIG_IGN)")
    lines.append("while True:")
    lines.append("    time.sleep(0.05)")
    return "\n".join(lines) + "\n"


def exiting_fixture(delay=0.05, code=1):
    return "import sys, time\ntime.sleep(%r)\nsys.exit(%d)\n" % (delay, code)


class SessionSupervisionTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="amelia-supervision-", dir="/tmp")
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)
        self.env = dict(
            os.environ,
            HOME=str(self.root),
            XDG_RUNTIME_DIR=str(self.root),
            XDG_CONFIG_HOME=str(self.root / "config"),
            XDG_STATE_HOME=str(self.root / "state"),
            XDG_CACHE_HOME=str(self.root / "cache"),
            DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
            AMELIA_START_PORTALS="0",
            AMELIA_ENABLE_XWAYLAND="0",
            AMELIA_SOMMELIER_BIN="/nonexistent",
        )
        for key in ("AMELIA_SESSION_DIR", "AMELIA_SESSION_TOKEN", "DISPLAY", "WAYLAND_DISPLAY"):
            self.env.pop(key, None)

    def fixture(self, name, body):
        path = self.root / name
        path.write_text("#!/usr/bin/env python3\n" + body)
        path.chmod(0o700)
        return str(path)

    def run_launcher(self, timeout=25):
        return subprocess.run(
            [str(LAUNCHER), "--amelia-dbus-started"],
            env=self.env,
            text=True,
            capture_output=True,
            timeout=timeout,
        )

    def wait_for(self, path, process=None, deadline=4.0):
        end = time.monotonic() + deadline
        while not path.exists() and time.monotonic() < end:
            if process is not None and process.poll() is not None:
                break
            time.sleep(0.02)
        return path.exists()

    def test_mandatory_helper_exit_fails_startup(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture())
        self.env["AMELIA_SOMMELIER_BIN"] = self.fixture("sommelier", exiting_fixture())
        started = time.monotonic()
        result = self.run_launcher()
        elapsed = time.monotonic() - started
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertLess(elapsed, 20)
        self.assertIn("mandatory helper failed: sommelier", result.stderr, result.stderr)

    def test_missing_socket_times_out(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(exo=False))
        started = time.monotonic()
        result = self.run_launcher()
        elapsed = time.monotonic() - started
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertLess(elapsed, 20)
        self.assertIn("timed out waiting for Exo Wayland socket", result.stderr, result.stderr)

    def test_cleanup_kills_descendants_only(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture(
            "shell", shell_fixture(children=1, ignore_term=True)
        )
        self.env["AMELIA_SOMMELIER_BIN"] = self.fixture(
            "sommelier", sommelier_fixture(children=1)
        )
        sentinel = subprocess.Popen(["sleep", "60"], start_new_session=True)
        self.addCleanup(stop_process, sentinel)
        launcher = subprocess.Popen(
            [str(LAUNCHER), "--amelia-dbus-started"],
            env=self.env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.addCleanup(stop_process, launcher)
        shell_state = self.root / "shell.json"
        sommelier_state = self.root / "sommelier.json"
        self.assertTrue(self.wait_for(shell_state, launcher), "shell fixture did not start")
        self.assertTrue(self.wait_for(sommelier_state, launcher), "sommelier fixture did not start")
        owned = json.loads(shell_state.read_text()) + json.loads(sommelier_state.read_text())
        sessions = list(self.root.glob("amelia-session.*"))
        self.assertEqual(len(sessions), 1)
        control = sessions[0] / "control.sock"
        self.assertTrue(self.wait_for(control, launcher), "control socket never appeared")
        started = time.monotonic()
        launcher.terminate()
        launcher.wait(timeout=5)
        elapsed = time.monotonic() - started
        self.assertLess(elapsed, 5)
        for pid in owned:
            self.assertFalse(pathlib.Path(f"/proc/{pid}").exists(), f"owned process {pid} remains")
        self.assertIsNone(sentinel.poll(), "unrelated sentinel was killed")
        self.assertEqual(list(self.root.glob("amelia-session.*")), [])

    def test_optional_portal_failure_is_reported(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=1.5))
        self.env["AMELIA_PORTAL_BIN"] = self.fixture("portal", exiting_fixture())
        self.env["AMELIA_START_PORTALS"] = "1"
        started = time.monotonic()
        result = self.run_launcher()
        elapsed = time.monotonic() - started
        self.assertLess(elapsed, 20)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("degraded: portal", result.stderr, result.stderr)
        self.assertNotIn("mandatory helper failed", result.stderr, result.stderr)


if __name__ == "__main__":
    unittest.main()
