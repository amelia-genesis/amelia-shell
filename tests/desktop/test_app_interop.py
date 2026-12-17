import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
LAUNCHER = ROOT / "debian/bin/amelia-session"
MATRIX = ROOT / "docs/amelia/application-matrix.json"
BUILD_DIR = ROOT / "out/desktop-tests/app-interop"

REQUIRED_ROW_FIELDS = (
    "executable",
    "version",
    "backend",
    "launch_route",
    "clipboard",
    "input",
    "scale",
    "result",
)
KNOWN_RESULTS = {"pass", "fail", "NOT RUN", "blocked"}

SESSION_ENV_KEYS = (
    "WAYLAND_DISPLAY",
    "DISPLAY",
    "XDG_RUNTIME_DIR",
    "DBUS_SESSION_BUS_ADDRESS",
    "AMELIA_CHILD_WAYLAND_DISPLAY",
    "AMELIA_CHILD_DISPLAY",
)

FIXTURE_SHELL = """#!/usr/bin/env python3
import os
import pathlib
import signal
import socket
import sys
import time

session = pathlib.Path(os.environ["AMELIA_SESSION_DIR"])
sockets = []
for name in ("control.sock", "settings.sock"):
    peer = socket.socket(socket.AF_UNIX)
    peer.bind(str(session / name))
    sockets.append(peer)
exo = next(arg.split("=", 1)[1] for arg in sys.argv
           if arg.startswith("--wayland-server-socket="))
peer = socket.socket(socket.AF_UNIX)
peer.bind(str(pathlib.Path(os.environ["XDG_RUNTIME_DIR"]) / exo))
signal.signal(signal.SIGTERM, lambda *args: sys.exit(0))
while True:
    time.sleep(0.05)
"""

DUMP_ENV = """import json
import os
import pathlib
import sys

keys = %r
pathlib.Path(sys.argv[1]).write_text(
    json.dumps({key: os.environ.get(key) for key in keys})
)
""" % (SESSION_ENV_KEYS,)

ACTIVATION_PROBE = """import json
import os
import pathlib
import subprocess
import sys
import time

activated = pathlib.Path(sys.argv[1])
keys = ("WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS")
pathlib.Path(sys.argv[2]).write_text(
    json.dumps({key: os.environ.get(key) for key in keys})
)
try:
    subprocess.run(
        [
            "dbus-send",
            "--session",
            "--print-reply",
            "--dest=org.freedesktop.DBus",
            "/org/freedesktop/DBus",
            "org.freedesktop.DBus.StartServiceByName",
            "string:org.amelia.InteropProbe",
            "uint32:0",
        ],
        capture_output=True,
        timeout=5,
    )
except subprocess.TimeoutExpired:
    pass
deadline = time.monotonic() + 5
while time.monotonic() < deadline:
    if activated.exists():
        break
    time.sleep(0.02)
sys.exit(0 if activated.exists() else 3)
"""

ACTIVATED_CLIENT = """#!/usr/bin/env python3
import json
import os
import pathlib

pathlib.Path(%r).write_text(
    json.dumps(
        {
            "WAYLAND_DISPLAY": os.environ.get("WAYLAND_DISPLAY"),
            "DISPLAY": os.environ.get("DISPLAY"),
            "DBUS_SESSION_BUS_ADDRESS": os.environ.get("DBUS_SESSION_BUS_ADDRESS"),
        }
    )
)
"""

ARGV_ECHO_CLIENT = """#include <stdio.h>

int main(int argc, char** argv) {
  if (argc < 2) {
    return 2;
  }
  FILE* sink = fopen(argv[1], "w");
  if (!sink) {
    return 3;
  }
  for (int index = 2; index < argc; ++index) {
    fprintf(sink, "%%s\\n", argv[index]);
  }
  fclose(sink);
  return 0;
}
"""

CLIPBOARD_SCRIPT = """set -e
printf '%s' "$1" | wl-copy
first="$(wl-paste)"
printf '%s' "$1" | xclip -selection clipboard
second="$(xclip -o -selection clipboard)"
printf '%s\\n%s\\n' "$first" "$second"
"""


def write_executable(path, content):
    path.write_text(content)
    path.chmod(0o700)
    return path


def dbus_tools_missing():
    return [tool for tool in ("dbus-run-session", "dbus-send") if not shutil.which(tool)]


def find_real_shell():
    candidates = []
    configured = os.environ.get("AMELIA_SHELL_BIN")
    if configured:
        candidates.append(pathlib.Path(configured))
    candidates.append(ROOT / "out/Amelia/amelia-shell")
    candidates.append(ROOT / "out/Default/amelia-shell")
    discovered = shutil.which("amelia-shell")
    if discovered:
        candidates.append(pathlib.Path(discovered))
    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    return None


def launch_trigger():
    configured = os.environ.get("AMELIA_LAUNCH_TRIGGER")
    if configured:
        candidate = pathlib.Path(configured)
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    return None


def run_session(root, shell_bin, exec_command, share_dir=None, timeout=45):
    runtime = root / "runtime"
    runtime.mkdir(mode=0o700)
    env = {
        "HOME": str(root / "home"),
        "PATH": "/usr/local/bin:/usr/bin:/bin",
        "XDG_RUNTIME_DIR": str(runtime),
        "XDG_CONFIG_HOME": str(root / "config"),
        "XDG_STATE_HOME": str(root / "state"),
        "XDG_CACHE_HOME": str(root / "cache"),
        "AMELIA_SHELL_BIN": str(shell_bin),
        "AMELIA_SOMMELIER_BIN": "/nonexistent",
        "AMELIA_START_PORTALS": "0",
        "AMELIA_ENABLE_XWAYLAND": "0",
        "AMELIA_ENABLE_FCITX5": "0",
        "AMELIA_SESSION_EXEC": exec_command,
    }
    if share_dir is not None:
        env["XDG_DATA_DIRS"] = f"{share_dir}:/usr/local/share:/usr/share"
    return subprocess.run(
        [str(LAUNCHER)],
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    ), runtime


class AppInteropTest(unittest.TestCase):
    def test_application_matrix_matches_schema(self):
        self.assertTrue(MATRIX.is_file(), "docs/amelia/application-matrix.json is missing")
        matrix = json.loads(MATRIX.read_text())
        self.assertEqual(matrix["schema_version"], 1)
        applications = matrix["applications"]
        self.assertIsInstance(applications, list)
        self.assertGreaterEqual(len(applications), 5, "all backend rows must be present")
        ids = set()
        for row in applications:
            missing = [field for field in REQUIRED_ROW_FIELDS if field not in row]
            self.assertEqual(missing, [], f"{row.get('id')} misses {missing}")
            for field in ("id", "client", "backend"):
                self.assertTrue(str(row.get(field, "")).strip(), f"{row.get('id')} lacks {field}")
            self.assertNotIn(row["id"], ids, "application ids must be unique")
            ids.add(row["id"])
            for field in ("clipboard", "input", "result"):
                self.assertIn(row[field], KNOWN_RESULTS, f"{row['id']}.{field} is invalid")
        self.assertTrue({"gtk3-wayland", "gtk4-wayland", "qt-wayland", "x11-xwayland", "native-ash"} <= ids)

    def test_manual_results_are_separated_from_probes(self):
        matrix = json.loads(MATRIX.read_text())
        manual_by_id = {}
        for entry in matrix.get("manual_results", []):
            self.assertIn("application_id", entry)
            self.assertIn("transcript", entry)
            manual_by_id[entry["application_id"]] = entry
        for row in matrix["applications"]:
            if row["result"] == "pass":
                self.assertIn(
                    row["id"],
                    manual_by_id,
                    f"{row['id']} claims pass without a genuine manual transcript",
                )
                entry = manual_by_id[row["id"]]
                self.assertTrue(str(entry.get("commit", "")).strip(), "manual result lacks commit")
                self.assertTrue(str(entry.get("transcript", "")).strip(), "manual result lacks transcript")
        for probe in matrix.get("automated_probes", []):
            self.assertIn(probe["result"], KNOWN_RESULTS)
            if probe["result"] == "pass":
                self.assertTrue(probe.get("evidence"), f"{probe['id']} passed without evidence")

    def test_dbus_activation_targets_child_display(self):
        missing = dbus_tools_missing()
        if missing:
            self.fail("missing prerequisite: " + ", ".join(missing) + " required for D-Bus activation")
        with tempfile.TemporaryDirectory(prefix="amelia-interop-", dir="/tmp") as temp:
            root = pathlib.Path(temp)
            shell = write_executable(root / "session-shell", FIXTURE_SHELL)
            activated = root / "activated.json"
            session_env = root / "session-env.json"
            services = root / "share" / "dbus-1" / "services"
            services.mkdir(parents=True)
            client = write_executable(root / "activated-client", ACTIVATED_CLIENT % str(activated))
            (services / "org.amelia.InteropProbe.service").write_text(
                "[D-BUS Service]\nName=org.amelia.InteropProbe\nExec=%s\n" % client
            )
            probe = write_executable(root / "activate-probe", ACTIVATION_PROBE)
            command = f"python3 {probe} {activated} {session_env}"
            result, runtime = run_session(root, shell, command, share_dir=root / "share")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertTrue(activated.exists(), "D-Bus activation never started the client")
            session = json.loads(session_env.read_text())
            client_env = json.loads(activated.read_text())
            self.assertTrue(session.get("WAYLAND_DISPLAY"), session)
            self.assertEqual(client_env.get("WAYLAND_DISPLAY"), session["WAYLAND_DISPLAY"])
            self.assertEqual(client_env.get("DISPLAY"), session["DISPLAY"])
            self.assertEqual(client_env.get("DBUS_SESSION_BUS_ADDRESS"), session["DBUS_SESSION_BUS_ADDRESS"])
            self.assertTrue((runtime / session["WAYLAND_DISPLAY"]).exists())

    def test_two_sessions_keep_launches_separate(self):
        missing = dbus_tools_missing()
        if missing:
            self.fail("missing prerequisite: " + ", ".join(missing) + " required for isolated sessions")
        with tempfile.TemporaryDirectory(prefix="amelia-interop-a-", dir="/tmp") as first:
            with tempfile.TemporaryDirectory(prefix="amelia-interop-b-", dir="/tmp") as second:
                observed = []
                for temp in (first, second):
                    root = pathlib.Path(temp)
                    shell = write_executable(root / "session-shell", FIXTURE_SHELL)
                    output = root / "launch-env.json"
                    dump = write_executable(root / "dump-env", DUMP_ENV)
                    result, runtime = run_session(root, shell, f"python3 {dump} {output}")
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertTrue(output.exists(), "launch environment was not captured")
                    env = json.loads(output.read_text())
                    socket = pathlib.Path(env["XDG_RUNTIME_DIR"]) / env["WAYLAND_DISPLAY"]
                    observed.append(
                        {
                            "env": env,
                            "runtime": runtime,
                            "socket_exists": socket.exists(),
                            "listing": sorted(entry.name for entry in runtime.iterdir()),
                        }
                    )
        first_session, second_session = observed
        env_a, runtime_a = first_session["env"], first_session["runtime"]
        env_b, runtime_b = second_session["env"], second_session["runtime"]
        self.assertNotEqual(env_a["XDG_RUNTIME_DIR"], env_b["XDG_RUNTIME_DIR"])
        self.assertNotEqual(env_a["WAYLAND_DISPLAY"], env_b["WAYLAND_DISPLAY"])
        for entry in observed:
            self.assertTrue(entry["env"]["WAYLAND_DISPLAY"], entry["env"])
            self.assertTrue(entry["socket_exists"], entry["listing"])
        self.assertNotIn(env_a["WAYLAND_DISPLAY"], second_session["listing"])
        self.assertNotIn(env_b["WAYLAND_DISPLAY"], first_session["listing"])
        self.assertNotEqual(runtime_a, runtime_b)

    def test_desktop_exec_argument_boundaries(self):
        expected = [
            "with space",
            "single $quote",
            "semi;colon",
            "dollar$HOME",
            "star*glob",
            "back\\slash",
        ]
        compiler = shutil.which("gcc")
        if compiler is None:
            self.fail("missing prerequisite: gcc is required to build the argv-echo client")
        trigger = launch_trigger()
        if trigger is None:
            self.fail(
                "missing prerequisite: no programmatic desktop-entry launch trigger "
                "(set AMELIA_LAUNCH_TRIGGER to an executable that takes a .desktop path)"
            )
        with tempfile.TemporaryDirectory(prefix="amelia-interop-exec-", dir="/tmp") as temp:
            root = pathlib.Path(temp)
            BUILD_DIR.mkdir(parents=True, exist_ok=True)
            source = BUILD_DIR / "argv-echo.c"
            source.write_text(ARGV_ECHO_CLIENT)
            client = BUILD_DIR / "argument target"
            build = subprocess.run(
                [compiler, "-O0", str(source), "-o", str(client)],
                text=True,
                capture_output=True,
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            marker = root / "argv.txt"
            applications = root / "applications"
            applications.mkdir()
            entry = applications / "amelia-argv.desktop"
            entry.write_text(
                "[Desktop Entry]\n"
                "Type=Application\n"
                "Name=Amelia Argument Boundary Probe\n"
                "Exec=\"%s\" %s \"with space\" 'single $quote' \"semi;colon\" "
                "\"dollar$HOME\" \"star*glob\" \"back\\\\slash\"\n"
                % (client, marker)
            )
            launched = subprocess.run(
                [str(trigger), str(entry)],
                text=True,
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(launched.returncode, 0, launched.stdout + launched.stderr)
            self.assertTrue(marker.exists(), "the Exec target never ran")
            self.assertEqual(marker.read_text().splitlines(), expected)
            exit_entry = applications / "amelia-exit.desktop"
            exit_entry.write_text(
                "[Desktop Entry]\n"
                "Type=Application\n"
                "Name=Amelia Exit During Launch\n"
                "Exec=\"%s\" %s exit-during-launch\n" % (client, marker)
            )
            exiting = subprocess.run(
                [str(trigger), str(exit_entry)],
                text=True,
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(exiting.returncode, 0, exiting.stdout + exiting.stderr)
            self.assertTrue((root / "runtime").exists(), "session runtime vanished after app exit")

    def test_clipboard_wayland_x11_roundtrip(self):
        shell = find_real_shell()
        required = ["wl-copy", "wl-paste"]
        if not (shutil.which("xclip") or shutil.which("xsel")):
            required.append("xclip-or-xsel")
        absent = [tool for tool in required if not shutil.which(tool)]
        if shell is None or absent:
            detail = []
            if shell is None:
                detail.append("built amelia-shell binary")
            detail.extend(absent)
            self.fail("missing prerequisite: " + ", ".join(detail))
        with tempfile.TemporaryDirectory(prefix="amelia-clip-", dir="/tmp") as temp:
            root = pathlib.Path(temp)
            output = root / "clipboard.txt"
            BUILD_DIR.mkdir(parents=True, exist_ok=True)
            script = BUILD_DIR / "clipboard-roundtrip.sh"
            script.write_text(CLIPBOARD_SCRIPT)
            script.chmod(0o700)
            payload = "amelia clipboard payload"
            command = f"sh {script} '{payload}' > {output}"
            result, _ = run_session(root, shell, command)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            lines = output.read_text().splitlines() if output.exists() else []
            self.assertEqual(lines, [payload, payload])


if __name__ == "__main__":
    unittest.main()