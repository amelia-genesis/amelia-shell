import json
import os
import pathlib
import subprocess
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
LAUNCHER = ROOT / "debian/bin/amelia-session"


CAPABILITY_KEYS = ("AMELIA_HELPERS_READY", "AMELIA_X11_READY", "AMELIA_PORTAL_READY")

PUSH_RECORDER = '''#!/bin/sh
{
  printf 'helpers=%s\\n' "${AMELIA_HELPERS_READY-unset}"
  printf 'x11=%s\\n' "${AMELIA_X11_READY-unset}"
  printf 'portal=%s\\n' "${AMELIA_PORTAL_READY-unset}"
  printf 'args=%s\\n' "$*"
  printf 'end\\n'
} >> "$HOME/dbus-push.log"
'''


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
    lines.append(
        'pathlib.Path(home, "shell-env.json").write_text(json.dumps('
        '{key: os.environ.get(key) for key in %r}))' % (CAPABILITY_KEYS,)
    )
    if ignore_term:
        lines.append("signal.signal(signal.SIGTERM, signal.SIG_IGN)")
    if lifetime is None:
        lines.append("while True:")
        lines.append("    time.sleep(0.05)")
    else:
        lines.append("time.sleep(%r)" % lifetime)
        lines.append("sys.exit(0)")
    return "\n".join(lines) + "\n"


def sommelier_fixture(children=0, ignore_term=True, create_x11_socket=False):
    lines = [
        "import json, os, pathlib, signal, socket, subprocess, sys, time",
        'home = pathlib.Path(os.environ["HOME"])',
        'runtime = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])',
        'if "-X" in sys.argv:',
        '    pathlib.Path(home, "xwayland-args.json").write_text(json.dumps(sys.argv[1:]))',
    ]
    if create_x11_socket:
        lines.append('    disp = next(arg.split("=", 1)[1] for arg in sys.argv if arg.startswith("--x-display="))')
        lines.append('    sock_path = pathlib.Path(f"/tmp/.X11-unix/X{disp}")')
        lines.append("    sock = socket.socket(socket.AF_UNIX)")
        lines.append("    sock.bind(str(sock_path))")
    lines.extend([
        "    while True:",
        "        time.sleep(0.05)",
        'name = next(arg.split("=", 1)[1] for arg in sys.argv if arg.startswith("--socket="))',
        'pathlib.Path(home, "sommelier-args.json").write_text(json.dumps(sys.argv[1:]))',
        'socket.socket(socket.AF_UNIX).bind(str(runtime / name))',
        "children = []",
    ])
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
        self.bin = self.root / "bin"
        self.bin.mkdir()
        recorder = self.bin / "dbus-update-activation-environment"
        recorder.write_text(PUSH_RECORDER)
        recorder.chmod(0o755)
        self.env["PATH"] = f"{self.bin}:{self.env['PATH']}"
        self.push_log = self.root / "dbus-push.log"

    def push_records(self):
        if not self.push_log.exists():
            return []
        records = []
        current = {}
        for line in self.push_log.read_text().splitlines():
            if line == "end":
                records.append(current)
                current = {}
            elif "=" in line:
                key, value = line.split("=", 1)
                current[key] = value
        return records

    def wait_for_any(self, predicate, process=None, deadline=10.0):
        end = time.monotonic() + deadline
        while time.monotonic() < end:
            found = predicate()
            if found is not None:
                return found
            if process is not None and process.poll() is not None:
                break
            time.sleep(0.05)
        return None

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

    def test_shell_env_has_no_stale_capability_values(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=1.5))
        result = self.run_launcher()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        seen = json.loads((self.root / "shell-env.json").read_text())
        self.assertEqual(sorted(seen), sorted(CAPABILITY_KEYS))
        for key, value in seen.items():
            self.assertIsNone(
                value, f"{key}={value} reached the shell before its value was known"
            )

    def test_bus_capability_push_reports_final_portal_state(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=4))
        self.env["AMELIA_PORTAL_BIN"] = self.fixture(
            "portal", "import time\nwhile True:\n    time.sleep(0.05)\n"
        )
        self.env["AMELIA_START_PORTALS"] = "1"
        launcher = subprocess.Popen(
            [str(LAUNCHER), "--amelia-dbus-started"],
            env=self.env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.addCleanup(stop_process, launcher)
        record = self.wait_for_any(
            lambda: next(reversed(self.push_records()), None), launcher
        )
        self.assertIsNotNone(record, "the session bus capability push never happened")
        self.assertEqual(record.get("helpers"), "1")
        self.assertEqual(
            record.get("portal"),
            "1",
            "the published portal capability does not reflect the running portal",
        )
        self.assertIn("AMELIA_PORTAL_READY", record.get("args", ""))

        def read_capabilities():
            for session_dir in self.root.glob("amelia-session.*"):
                published = session_dir / "capabilities.env"
                if published.exists():
                    return published.read_text()
            return None

        published = self.wait_for_any(read_capabilities, launcher)
        self.assertIsNotNone(published, "capabilities.env was never published")
        values = dict(
            line.split("=", 1) for line in published.splitlines() if "=" in line
        )
        self.assertEqual(values.get("AMELIA_HELPERS_READY"), "1")
        self.assertEqual(values.get("AMELIA_X11_READY"), "0")
        self.assertEqual(values.get("AMELIA_PORTAL_READY"), "1")
        stop_process(launcher)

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
        records = self.push_records()
        self.assertTrue(records, "the session bus capability push never happened")
        self.assertEqual(records[-1].get("helpers"), "1")
        self.assertEqual(
            records[-1].get("portal"),
            "0",
            "a failed portal must be published as unavailable",
        )

    def test_sommelier_enables_linux_dmabuf_and_drm_device(self):
        render_node = self.root / "renderD128"
        render_node.touch()
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=1.5))
        self.env["AMELIA_SOMMELIER_BIN"] = self.fixture("sommelier", sommelier_fixture())
        self.env["AMELIA_DRM_DEVICE"] = str(render_node)
        result = self.run_launcher()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        args = json.loads((self.root / "sommelier-args.json").read_text())
        self.assertIn("--enable-linux-dmabuf", args)
        self.assertIn(f"--force-drm-device={render_node}", args)

    def test_sommelier_omits_drm_device_when_disabled(self):
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=1.5))
        self.env["AMELIA_SOMMELIER_BIN"] = self.fixture("sommelier", sommelier_fixture())
        self.env["AMELIA_DRM_DEVICE"] = ""
        result = self.run_launcher()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        args = json.loads((self.root / "sommelier-args.json").read_text())
        self.assertIn("--enable-linux-dmabuf", args)
        self.assertFalse(any(arg.startswith("--force-drm-device=") for arg in args), args)

    def test_xwayland_sommelier_receives_drm_device_and_glamor(self):
        render_node = self.root / "renderD128"
        render_node.touch()
        xwayland = self.bin / "Xwayland"
        xwayland.write_text("#!/bin/sh\nexit 0\n")
        xwayland.chmod(0o755)
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=10))
        self.env["AMELIA_SOMMELIER_BIN"] = self.fixture("sommelier", sommelier_fixture())
        self.env["AMELIA_ENABLE_XWAYLAND"] = "1"
        self.env["AMELIA_DRM_DEVICE"] = str(render_node)
        launcher = subprocess.Popen(
            [str(LAUNCHER), "--amelia-dbus-started"],
            env=self.env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        self.addCleanup(stop_process, launcher)
        args_file = self.root / "xwayland-args.json"
        self.assertTrue(self.wait_for(args_file, launcher), "xwayland fixture did not start")
        args = json.loads(args_file.read_text())
        self.assertIn("--enable-linux-dmabuf", args)
        self.assertIn(f"--force-drm-device={render_node}", args)
        self.assertIn("--glamor", args)
        stop_process(launcher)

    def test_xwayland_ready_does_not_log_degraded(self):
        display_num = next(
            n
            for n in range(200, 1000)
            if not pathlib.Path(f"/tmp/.X11-unix/X{n}").exists()
            and not pathlib.Path(f"/tmp/.X{n}-lock").exists()
        )
        sock_path = pathlib.Path(f"/tmp/.X11-unix/X{display_num}")
        self.addCleanup(lambda: sock_path.unlink(missing_ok=True))
        xwayland = self.bin / "Xwayland"
        xwayland.write_text("#!/bin/sh\nexit 0\n")
        xwayland.chmod(0o755)
        self.env["AMELIA_SHELL_BIN"] = self.fixture("shell", shell_fixture(lifetime=1.5))
        self.env["AMELIA_SOMMELIER_BIN"] = self.fixture(
            "sommelier", sommelier_fixture(create_x11_socket=True)
        )
        self.env["AMELIA_ENABLE_XWAYLAND"] = "1"
        self.env["AMELIA_X_DISPLAY"] = f":{display_num}"
        result = self.run_launcher()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("degraded: xwayland", result.stderr, result.stderr)
        records = self.push_records()
        self.assertTrue(records, "the session bus capability push never happened")
        self.assertEqual(records[-1].get("x11"), "1")


if __name__ == "__main__":
    unittest.main()
