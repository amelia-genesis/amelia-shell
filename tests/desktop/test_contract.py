import json
import pathlib
import shutil
import shlex
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


class ContractTest(unittest.TestCase):
    def test_placeholder_interfaces_are_not_advertised(self):
        portal = (ROOT / "third_party/xdg-desktop-portal-ash/ash.portal").read_text()
        interfaces = portal.split("Interfaces=", 1)[1].splitlines()[0].rstrip(";").split(";")
        self.assertEqual(interfaces, [""])
        routes = (ROOT / "third_party/xdg-desktop-portal-ash/ash-portals.conf").read_text()
        self.assertIn("default=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.FileChooser=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.AppChooser=gtk", routes)
        settings = json.loads((ROOT / "docs/amelia/capabilities.json").read_text())
        self.assertEqual(settings["schema_version"], 1)
        for capability_id in ("portal.settings", "portal.screenshot", "portal.screencast", "portal.global-shortcuts", "portal.inhibit", "portal.wallpaper"):
            entry = next(item for item in settings["capabilities"] if item["id"] == capability_id)
            self.assertEqual(entry["state"], "unavailable")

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
            result = subprocess.run([pkg_config, kind, "dbus-1"], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            flags[kind] = shlex.split(result.stdout)
        with tempfile.TemporaryDirectory() as temp:
            binary = pathlib.Path(temp) / "portal"
            sources = [ROOT / "third_party/xdg-desktop-portal-ash" / name for name in ("portal.cpp", "daemon.cpp", "xdg-desktop-portal-ash.cpp")]
            build = subprocess.run([compiler, "-std=c++17", *flags["--cflags"], *(str(path) for path in sources), "-o", str(binary), *flags["--libs"]], text=True, capture_output=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            script = r'''import ast
import pathlib
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

binary = sys.argv[1]
base = ["gdbus", "call", "--session", "--dest", "org.freedesktop.impl.portal.desktop.ash", "--object-path", "/org/freedesktop/portal/desktop", "--method"]
with pathlib.Path(sys.argv[2]).open("w+") as log:
    daemon = subprocess.Popen([binary], stdout=log, stderr=log)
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
        assert {item.attrib["name"] for item in xml.findall("interface")} == {"org.freedesktop.DBus.Introspectable"}
        calls = {
            "Settings.Read": ["org.freedesktop.appearance", "color-scheme"],
            "Settings.ReadAll": ["['org.freedesktop.appearance']"],
            "Screenshot.Screenshot": ["/request", "test.app", "", "{}"],
            "Screenshot.PickColor": ["/request", "test.app", "", "{}"],
            "ScreenCast.CreateSession": ["/request", "/session", "test.app", "{}"],
            "ScreenCast.SelectSources": ["/request", "/session", "test.app", "{}"],
            "ScreenCast.Start": ["/request", "/session", "test.app", "", "{}"],
            "GlobalShortcuts.CreateSession": ["/request", "/session", "test.app", "{}"],
            "GlobalShortcuts.BindShortcuts": ["/request", "/session", "[]", "", "{}"],
            "GlobalShortcuts.ListShortcuts": ["/request", "/session"],
            "Inhibit.Inhibit": ["/request", "test.app", "", "uint32 1", "{}"],
            "Wallpaper.SetWallpaperURI": ["/request", "test.app", "", "file:///tmp/wallpaper", "{}"],
        }
        for method, args in calls.items():
            reply = subprocess.run(base + ["org.freedesktop.impl.portal." + method, *args], text=True, capture_output=True, timeout=2)
            assert reply.returncode != 0 and "org.freedesktop.DBus.Error.UnknownMethod" in reply.stderr, (method, reply.stdout, reply.stderr)
    finally:
        daemon.terminate()
        daemon.wait(timeout=3)
    log.seek(0)
    text = log.read()
    assert "serving" in text and "warning:" not in text, text
'''
            result = subprocess.run([dbus_run, "--", "python3", "-c", script, str(binary), str(pathlib.Path(temp) / "portal.log")], cwd=ROOT, text=True, capture_output=True, timeout=20)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
