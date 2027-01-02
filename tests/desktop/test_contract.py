import ctypes
import json
import os
import signal
import sys
import time
import pathlib
import shutil
import shlex
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def stop_process(process):
    process.terminate()
    try:
        process.wait(timeout=1)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=1)


def run_owned(command, timeout):
    libc = ctypes.CDLL(None, use_errno=True)
    previous = ctypes.c_int()
    if libc.prctl(37, ctypes.byref(previous), 0, 0, 0) != 0:
        raise OSError(ctypes.get_errno(), "cannot read child subreaper state")
    if libc.prctl(36, 1, 0, 0, 0) != 0:
        raise OSError(ctypes.get_errno(), "cannot enable child subreaper")
    process = None
    try:
        process = subprocess.Popen(command, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, start_new_session=True)
        try:
            stdout, stderr = process.communicate(timeout=timeout)
            return subprocess.CompletedProcess(command, process.returncode, stdout, stderr)
        finally:
            deadline = time.monotonic() + 4
            for sig, grace in ((signal.SIGTERM, 1), (signal.SIGKILL, 2)):
                try:
                    os.killpg(process.pid, sig)
                except ProcessLookupError:
                    pass
                try:
                    process.communicate(timeout=grace)
                except subprocess.TimeoutExpired:
                    pass
            while True:
                try:
                    child, status = os.waitpid(-process.pid, os.WNOHANG)
                except ChildProcessError:
                    break
                if child == 0:
                    if time.monotonic() >= deadline:
                        raise TimeoutError("owned descendants were not reaped within four seconds")
                    time.sleep(0.01)
            process.wait(timeout=max(0.01, deadline - time.monotonic()))
    finally:
        libc.prctl(36, previous.value, 0, 0, 0)


class ContractTest(unittest.TestCase):
    def test_daemon_cleanup_kills_and_reaps_ignored_term(self):
        process = subprocess.Popen([sys.executable, "-c", "import signal,time; signal.signal(signal.SIGTERM, signal.SIG_IGN); print('ready', flush=True); time.sleep(30)"], stdout=subprocess.PIPE, text=True)
        try:
            self.assertEqual(process.stdout.readline().strip(), "ready")
            started = time.monotonic()
            stop_process(process)
            elapsed = time.monotonic() - started
            self.assertEqual(process.returncode, -signal.SIGKILL)
            self.assertLess(elapsed, 5)
            self.assertFalse(pathlib.Path(f"/proc/{process.pid}").exists())
            print(f"TERM-ignoring daemon killed and reaped; cleanup {elapsed:.3f}s")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=1)
            process.stdout.close()

    def test_timeout_reaps_term_ignoring_descendants(self):
        sentinel = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"], start_new_session=True)
        try:
            with tempfile.TemporaryDirectory() as temp:
                ready = pathlib.Path(temp) / "ready.json"
                script = r'''import json
import os
import pathlib
import signal
import subprocess
import sys
import time

signal.signal(signal.SIGTERM, signal.SIG_IGN)
child = subprocess.Popen([sys.executable, "-c", "import signal,time; signal.signal(signal.SIGTERM, signal.SIG_IGN); print('ready', flush=True); time.sleep(30)"], stdout=subprocess.PIPE, text=True)
assert child.stdout.readline().strip() == "ready"
pathlib.Path(sys.argv[1]).write_text(json.dumps([os.getpid(), child.pid]))
time.sleep(30)
'''
                started = time.monotonic()
                with self.assertRaises(subprocess.TimeoutExpired):
                    run_owned([sys.executable, "-c", script, str(ready)], timeout=1)
                elapsed = time.monotonic() - started
                self.assertTrue(ready.exists(), "fixture failed to start before timeout")
                self.assertLess(elapsed - 1, 5)
                for pid in json.loads(ready.read_text()):
                    self.assertFalse(pathlib.Path(f"/proc/{pid}").exists(), f"owned process {pid} remains")
                self.assertIsNone(sentinel.poll())
                print(f"owned wrapper and TERM-ignoring descendant reaped; cleanup {elapsed - 1:.3f}s; sentinel alive")
        finally:
            sentinel.terminate()
            try:
                sentinel.wait(timeout=1)
            except subprocess.TimeoutExpired:
                sentinel.kill()
                sentinel.wait(timeout=1)

    def test_portal_advertisement_and_fallback_routes(self):
        portal = (ROOT / "third_party/xdg-desktop-portal-ash/ash.portal").read_text()
        interfaces = set(filter(None, portal.split("Interfaces=", 1)[1].splitlines()[0].rstrip(";").split(";")))
        self.assertEqual(
            interfaces,
            {
                "org.freedesktop.impl.portal.ScreenCast",
                "org.freedesktop.impl.portal.Settings",
                "org.freedesktop.impl.portal.Screenshot",
                "org.freedesktop.impl.portal.Wallpaper",
                "org.freedesktop.impl.portal.Inhibit",
            },
        )
        routes = (ROOT / "third_party/xdg-desktop-portal-ash/ash-portals.conf").read_text()
        self.assertIn("default=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.FileChooser=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.AppChooser=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.ScreenCast=ash", routes)
        self.assertIn("org.freedesktop.impl.portal.Settings=ash;gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.Screenshot=ash", routes)
        self.assertIn("org.freedesktop.impl.portal.Wallpaper=ash", routes)
        self.assertIn("org.freedesktop.impl.portal.Inhibit=ash", routes)
        for unsupported_route in (
            "org.freedesktop.impl.portal.GlobalShortcuts=",
            "org.freedesktop.impl.portal.AppChooser=ash",
        ):
            self.assertNotIn(unsupported_route, routes)
        settings = json.loads((ROOT / "docs/amelia/capabilities.json").read_text())
        self.assertEqual(settings["schema_version"], 1)
        expected_states = {
            "portal.settings": "unverified",
            "portal.screenshot": "unverified",
            "portal.screencast": "unverified",
            "portal.global-shortcuts": "unavailable",
            "portal.inhibit": "unverified",
            "portal.wallpaper": "unverified",
            "portal.file-chooser": "unverified",
            "portal.app-chooser": "unverified",
        }
        for capability_id, state in expected_states.items():
            entry = next(item for item in settings["capabilities"] if item["id"] == capability_id)
            self.assertEqual(entry["state"], state)
        for capability_id in ("portal.screencast", "portal.settings", "portal.screenshot", "portal.wallpaper", "portal.inhibit"):
            item = next(entry for entry in settings["capabilities"] if entry["id"] == capability_id)
            self.assertTrue(item["provider"])
            self.assertTrue(item["evidence"])
            for path in item["evidence"]:
                self.assertTrue((ROOT / path).exists(), path)

    def test_provenance_is_not_guessed(self):
        baseline = json.loads((ROOT / "docs/amelia/upstream-baseline.json").read_text())
        self.assertIsNone(baseline["upstream_commit"])
        self.assertEqual(baseline["provenance_status"], "unresolved")
        command = ["python3", str(ROOT / "scripts/verify-desktop-contract.py")]
        result = subprocess.run(command, cwd=ROOT, text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        with tempfile.TemporaryDirectory() as temp:
            imported = pathlib.Path(temp) / "import"
            result = subprocess.run(command + ["--import", str(imported)], cwd=ROOT, text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(imported.exists())

    def test_unsupported_calls_return_unknown_method(self):
        compiler = shutil.which("g++")
        pkg_config = shutil.which("pkg-config")
        dbus_run = shutil.which("dbus-run-session")
        gdbus = shutil.which("gdbus")
        if not all((compiler, pkg_config, dbus_run, gdbus)):
            self.fail("required D-Bus integration tools are missing")
        flags = {}
        for kind in ("--cflags", "--libs"):
            result = subprocess.run([pkg_config, kind, "dbus-1", "libpipewire-0.3", "libpng"], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            flags[kind] = shlex.split(result.stdout)
        with tempfile.TemporaryDirectory() as temp:
            binary = pathlib.Path(temp) / "portal"
            sources = [ROOT / "third_party/xdg-desktop-portal-ash" / name for name in ("portal.cpp", "daemon.cpp", "screencast_session.cpp", "xdg-desktop-portal-ash.cpp")]
            build = subprocess.run([compiler, "-std=c++17", *flags["--cflags"], *(str(path) for path in sources), "-o", str(binary), *flags["--libs"]], text=True, capture_output=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            script = r'''import ast
import os
import pathlib
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

sys.path.insert(0, sys.argv[3])
from test_contract import stop_process

binary = sys.argv[1]
base = ["gdbus", "call", "--session", "--dest", "org.freedesktop.impl.portal.desktop.ash", "--object-path", "/org/freedesktop/portal/desktop", "--method"]
env = dict(os.environ)
env.pop("AMELIA_SESSION_DIR", None)
env.pop("AMELIA_PORTAL_CAPTURE_SOCKET", None)
with pathlib.Path(sys.argv[2]).open("w+") as log:
    daemon = subprocess.Popen([binary], stdout=log, stderr=log, env=env)
    try:
        for attempt in range(50):
            introspection = subprocess.run(base + ["org.freedesktop.DBus.Introspectable.Introspect"], text=True, capture_output=True, timeout=2)
            if introspection.returncode == 0:
                break
            if daemon.poll() is not None:
                raise AssertionError("portal exited before readiness")
            time.sleep(0.05)
        assert introspection.returncode == 0, introspection.stderr
        xml = ET.fromstring(ast.literal_eval(introspection.stdout)[0])
        interfaces = {item.attrib["name"] for item in xml.findall("interface")}
        assert interfaces == {
            "org.freedesktop.DBus.Peer",
            "org.freedesktop.DBus.Introspectable",
            "org.freedesktop.DBus.Properties",
            "org.freedesktop.impl.portal.ScreenCast",
            "org.freedesktop.impl.portal.Settings",
            "org.freedesktop.impl.portal.Screenshot",
            "org.freedesktop.impl.portal.Wallpaper",
            "org.freedesktop.impl.portal.Inhibit",
            "org.freedesktop.impl.portal.Session",
            "org.freedesktop.impl.portal.Request",
        }, interfaces
        methods = {
            (iface.attrib["name"], method.attrib["name"])
            for iface in xml.findall("interface")
            for method in iface.findall("method")
        }
        assert methods == {
            ("org.freedesktop.DBus.Peer", "Ping"),
            ("org.freedesktop.DBus.Introspectable", "Introspect"),
            ("org.freedesktop.DBus.Properties", "Get"),
            ("org.freedesktop.DBus.Properties", "GetAll"),
            ("org.freedesktop.DBus.Properties", "Set"),
            ("org.freedesktop.impl.portal.ScreenCast", "CreateSession"),
            ("org.freedesktop.impl.portal.ScreenCast", "SelectSources"),
            ("org.freedesktop.impl.portal.ScreenCast", "Start"),
            ("org.freedesktop.impl.portal.Settings", "Read"),
            ("org.freedesktop.impl.portal.Settings", "ReadOne"),
            ("org.freedesktop.impl.portal.Settings", "ReadAll"),
            ("org.freedesktop.impl.portal.Screenshot", "Screenshot"),
            ("org.freedesktop.impl.portal.Screenshot", "PickColor"),
            ("org.freedesktop.impl.portal.Wallpaper", "SetWallpaperURI"),
            ("org.freedesktop.impl.portal.Inhibit", "Inhibit"),
            ("org.freedesktop.impl.portal.Session", "Close"),
            ("org.freedesktop.impl.portal.Request", "Close"),
        }, methods
        assert "org.freedesktop.impl.portal.GlobalShortcuts" not in interfaces
        for iface, expected_ver in (
            ("org.freedesktop.impl.portal.ScreenCast", 6),
            ("org.freedesktop.impl.portal.Settings", 2),
            ("org.freedesktop.impl.portal.Screenshot", 2),
            ("org.freedesktop.impl.portal.Wallpaper", 1),
            ("org.freedesktop.impl.portal.Inhibit", 1),
        ):
            ver = subprocess.run(
                base + ["org.freedesktop.DBus.Properties.Get", iface, "version"],
                text=True,
                capture_output=True,
                timeout=2,
            )
            assert ver.returncode == 0 and f"uint32 {expected_ver}" in ver.stdout, (iface, ver.stdout, ver.stderr)
        created = subprocess.run(
            base + [
                "org.freedesktop.impl.portal.ScreenCast.CreateSession",
                "/org/freedesktop/portal/desktop/request/test/create",
                "/org/freedesktop/portal/desktop/session/test/create",
                "test.app",
                "@a{sv} {}",
            ],
            text=True,
            capture_output=True,
            timeout=2,
        )
        assert created.returncode == 0, (created.stdout, created.stderr)
        calls = {
            "GlobalShortcuts.CreateSession": ["/request", "/session", "test.app", "{}"],
            "GlobalShortcuts.BindShortcuts": ["/request", "/session", "[]", "", "{}"],
            "GlobalShortcuts.ListShortcuts": ["/request", "/session"],
        }
        for method, args in calls.items():
            reply = subprocess.run(base + ["org.freedesktop.impl.portal." + method, *args], text=True, capture_output=True, timeout=2)
            assert reply.returncode != 0 and "org.freedesktop.DBus.Error.UnknownMethod" in reply.stderr, (method, reply.stdout, reply.stderr)
    finally:
        stop_process(daemon)
    log.seek(0)
    text = log.read()
    assert "serving" in text and "warning:" not in text, text
'''
            result = run_owned([dbus_run, "--", "python3", "-c", script, str(binary), str(pathlib.Path(temp) / "portal.log"), str(ROOT / "tests/desktop")], timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
