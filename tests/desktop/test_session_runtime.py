import os
from pathlib import Path
import socket
import stat
import subprocess
import tempfile
import threading
import time
import unittest


ROOT = Path(__file__).resolve().parents[2]
CTL = ROOT / "debian/bin/amelia-shell-ctl"
LAUNCHER = ROOT / "debian/bin/amelia-session"


class SessionRuntimeTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="amelia-test-", dir="/tmp")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.env = dict(os.environ, HOME=str(self.root), XDG_RUNTIME_DIR=str(self.root),
                        XDG_CONFIG_HOME=str(self.root / "config"),
                        XDG_STATE_HOME=str(self.root / "state"),
                        XDG_CACHE_HOME=str(self.root / "cache"),
                        DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                        AMELIA_START_PORTALS="0", AMELIA_ENABLE_XWAYLAND="0",
                        AMELIA_SOMMELIER_BIN="/nonexistent")
        self.env.pop("AMELIA_SESSION_DIR", None)
        self.env.pop("DISPLAY", None)
        self.env.pop("WAYLAND_DISPLAY", None)

    def test_cli_missing_session(self):
        result = subprocess.run([str(CTL), "status"], env=self.env, capture_output=True)
        self.assertEqual(result.returncode, 2)

    def test_cli_response_and_errors(self):
        self.env["AMELIA_SESSION_DIR"] = str(self.root)
        for response, expected in [(b"OK\n", 0), (b"ERR unknown\n", 1),
                                   (b"", 1), (b"garbage\n", 1),
                                   (b'{"schema_version":1,"ready":false,"mandatory_helpers_ready":false,"degraded":[]}\n', 0)]:
            with socket.socket(socket.AF_UNIX) as server:
                path = self.root / "control.sock"
                server.bind(str(path))
                server.listen()
                server.settimeout(3)
                def serve():
                    with server.accept()[0] as peer:
                        peer.recv(512)
                        peer.sendall(response)
                worker = threading.Thread(target=serve)
                worker.start()
                result = subprocess.run([str(CTL), "status"], env=self.env,
                                        capture_output=True, timeout=4)
                worker.join(3)
                path.unlink()
                self.assertEqual(result.returncode, expected, result.stderr)

    def test_cli_rejects_malformed_and_oversized_commands(self):
        self.env["AMELIA_SESSION_DIR"] = str(self.root)
        for command in ("bad\ncommand", "x" * 512):
            result = subprocess.run([str(CTL), command], env=self.env,
                                    capture_output=True, timeout=3)
            self.assertEqual(result.returncode, 2)

    def test_missing_runtime_dir(self):
        self.env.pop("XDG_RUNTIME_DIR")
        self.env["AMELIA_SHELL_BIN"] = "/bin/true"
        result = subprocess.run([str(LAUNCHER), "--amelia-dbus-started"],
                                env=self.env, capture_output=True, timeout=5)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"XDG_RUNTIME_DIR", result.stderr)

    def test_cleanup_reaps_term_ignoring_descendants_and_preserves_sentinel(self):
        self.check_owned_cleanup(["--amelia-dbus-started"])

    def test_cleanup_owns_private_dbus_session(self):
        self.check_owned_cleanup([])

    def test_cleanup_removes_directory_during_foreground_command(self):
        foreground = self.root / "foreground"
        foreground.write_text('''#!/usr/bin/env python3
import os, pathlib, signal, time
signal.signal(signal.SIGTERM, signal.SIG_IGN)
pathlib.Path(os.environ["HOME"], "foreground.pid").write_text(str(os.getpid()))
while True:
    time.sleep(0.05)
''')
        foreground.chmod(0o700)
        self.env["AMELIA_SESSION_EXEC"] = str(foreground)
        self.check_owned_cleanup(["--amelia-dbus-started"], foreground=True)

    def check_owned_cleanup(self, flags, foreground=False):
        fixture = self.root / "stubborn-shell"
        fixture.write_text('''#!/usr/bin/env python3
import json, os, pathlib, signal, socket, subprocess, sys, time
signal.signal(signal.SIGTERM, signal.SIG_IGN)
child = subprocess.Popen([sys.executable, "-c", "import signal,time; signal.signal(signal.SIGTERM, signal.SIG_IGN); print('ready', flush=True); time.sleep(60)"], stdout=subprocess.PIPE, text=True, start_new_session=True)
assert child.stdout.readline().strip() == "ready"
pathlib.Path(os.environ["HOME"], "owned.json").write_text(json.dumps([os.getpid(), child.pid]))
control = socket.socket(socket.AF_UNIX)
control.bind(str(pathlib.Path(os.environ["AMELIA_SESSION_DIR"]) / "control.sock"))
exo = next(arg.split("=", 1)[1] for arg in sys.argv if arg.startswith("--wayland-server-socket="))
peer = socket.socket(socket.AF_UNIX)
peer.bind(str(pathlib.Path(os.environ["XDG_RUNTIME_DIR"]) / exo))
while True:
    time.sleep(0.05)
''')
        fixture.chmod(0o700)
        self.env["AMELIA_SHELL_BIN"] = str(fixture)
        sentinel = subprocess.Popen(["sleep", "60"], start_new_session=True)
        def reap(process):
            if process.poll() is None:
                process.kill()
            process.wait(timeout=2)
        self.addCleanup(reap, sentinel)
        launcher = subprocess.Popen([str(LAUNCHER), *flags], env=self.env,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.addCleanup(reap, launcher)
        ready = self.root / "owned.json"
        deadline = time.monotonic() + 4
        while not ready.exists() and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertTrue(ready.exists())
        import json
        pids = json.loads(ready.read_text())
        if foreground:
            foreground_pid = self.root / "foreground.pid"
            while not foreground_pid.exists() and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(foreground_pid.exists())
            pids.append(int(foreground_pid.read_text()))
        session_paths = list(self.root.glob("amelia-session.*"))
        self.assertEqual(len(session_paths), 1)
        socket_path = session_paths[0] / "control.sock"
        while not socket_path.exists() and time.monotonic() < deadline:
            time.sleep(0.02)
        self.assertTrue(socket_path.is_socket())
        started = time.monotonic()
        launcher.terminate()
        launcher.wait(timeout=5)
        self.assertLess(time.monotonic() - started, 5)
        for pid in pids:
            self.assertFalse(Path(f"/proc/{pid}").exists(), f"owned process {pid} remains")
        self.assertIsNone(sentinel.poll())
        self.assertEqual(list(self.root.glob("amelia-session.*")), [])
        self.assertFalse(socket_path.exists())
        sentinel.terminate()
        sentinel.wait(timeout=2)

    def test_two_sessions_have_distinct_control_and_settings_paths(self):
        fixture = self.root / "shell"
        fixture.write_text('''#!/usr/bin/env python3
import os, pathlib, signal, socket, sys, time
session = pathlib.Path(os.environ["AMELIA_SESSION_DIR"])
sockets = []
for name in ("control.sock", "settings.sock"):
    peer = socket.socket(socket.AF_UNIX)
    peer.bind(str(session / name))
    sockets.append(peer)
exo = next(arg.split("=", 1)[1] for arg in sys.argv if arg.startswith("--wayland-server-socket="))
peer = socket.socket(socket.AF_UNIX)
peer.bind(str(pathlib.Path(os.environ["XDG_RUNTIME_DIR"]) / exo))
signal.signal(signal.SIGTERM, lambda *args: sys.exit(0))
while True:
    time.sleep(0.05)
''')
        fixture.chmod(0o700)
        self.env["AMELIA_SHELL_BIN"] = str(fixture)
        old = self.root / "cache/amelia-shell/control.sock"
        old.parent.mkdir(parents=True)
        old.write_text("preserve")
        original_mode = stat.S_IMODE(self.root.stat().st_mode)
        processes = []
        def stop(process):
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
        for index in range(2):
            process = subprocess.Popen([str(LAUNCHER), "--amelia-dbus-started"],
                                       env=self.env, stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL)
            processes.append(process)
            self.addCleanup(stop, process)
            deadline = time.monotonic() + 4
            while time.monotonic() < deadline:
                sessions = sorted(self.root.glob("amelia-session.*"))
                if len(sessions) == index + 1 and all((p / "settings.sock").is_socket() for p in sessions):
                    break
                if process.poll() is not None:
                    break
                time.sleep(0.02)
            self.assertIsNone(process.poll(), "launcher fixture exited before session sockets")
            self.assertEqual(len(sessions), index + 1)
        first, second = sessions
        self.assertNotEqual(first, second)
        for directory in sessions:
            self.assertEqual(stat.S_IMODE(directory.stat().st_mode), 0o700)
            self.assertTrue((directory / "control.sock").is_socket())
        stop(processes[1])
        remaining = [p for p in sessions if p.exists()]
        self.assertEqual(len(remaining), 1)
        self.assertTrue((remaining[0] / "control.sock").is_socket())
        self.assertTrue((remaining[0] / "settings.sock").is_socket())
        stop(processes[0])
        self.assertEqual(old.read_text(), "preserve")
        self.assertEqual(stat.S_IMODE(self.root.stat().st_mode), original_mode)


if __name__ == "__main__":
    unittest.main()
