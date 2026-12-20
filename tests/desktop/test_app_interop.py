import inspect
import json
import os
import pathlib
import shutil
import socket
import subprocess
import tempfile
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
LAUNCHER = ROOT / "debian/bin/amelia-session"
MATRIX = ROOT / "docs/amelia/application-matrix.json"
DESKTOP_ENTRY_SOURCE = ROOT / "ash/amelia_shell/amelia_desktop_entry.cc"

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

SHELL_OUT_PATTERNS = (
    "/bin/sh",
    "sh -c",
    "system(",
    "popen(",
    "execl(",
    "execvp",
    "wordexp",
)

DUMP_ENV = """import json
import os
import pathlib
import sys

keys = %r
pathlib.Path(sys.argv[1]).write_text(
    json.dumps({key: os.environ.get(key) for key in keys})
)
""" % (SESSION_ENV_KEYS,)

DISPLAY_PROBE = """import json
import os
import pathlib
import socket
import sys

keys = %r
entry = {key: os.environ.get(key) for key in keys}
runtime = pathlib.Path(entry["XDG_RUNTIME_DIR"])
display = entry.get("WAYLAND_DISPLAY") or ""
connected = False
if display:
    try:
        peer = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        peer.settimeout(2.0)
        peer.connect(str(runtime / display))
        connected = True
        peer.close()
    except OSError:
        connected = False
entry["client_connected"] = connected
pathlib.Path(sys.argv[1]).write_text(json.dumps(entry))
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
    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    return None


def display_socket_connects(runtime, display):
    if not display:
        return False
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as peer:
            peer.settimeout(2.0)
            peer.connect(str(pathlib.Path(runtime) / display))
        return True
    except OSError:
        return False


def start_nested_display(case, root):
    xvfb = shutil.which("Xvfb")
    if xvfb is None:
        case.fail(
            "missing prerequisite: nested display server (Xvfb) is unavailable; "
            "refusing to launch the shell without an isolated nested display "
            "instead of falling back to the host session"
        )
    display_env = {
        "HOME": str(root / "home"),
        "PATH": "/usr/local/bin:/usr/bin:/bin",
    }
    for number in range(90, 190):
        socket_path = pathlib.Path("/tmp/.X11-unix") / f"X{number}"
        lock_path = pathlib.Path(f"/tmp/.X{number}-lock")
        if socket_path.exists() or lock_path.exists():
            continue
        process = subprocess.Popen(
            [xvfb, f":{number}", "-nolisten", "tcp", "-screen", "0", "1280x720x24"],
            env=display_env,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if process.poll() is not None:
                break
            if socket_path.exists():
                return process, f":{number}"
            time.sleep(0.05)
        process.terminate()
        try:
            process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=2)
    case.fail(
        "missing prerequisite: nested display server (Xvfb) could not start an "
        "isolated nested display"
    )


def stop_nested_display(process):
    process.terminate()
    try:
        process.wait(timeout=2)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=2)


def run_session(case, root, shell_bin, exec_command, share_dir=None, timeout=45, runtime_dir=None):
    if runtime_dir is None:
        runtime_dir = root / "runtime"
        runtime_dir.mkdir(mode=0o700)
    env = {
        "HOME": str(root / "home"),
        "PATH": "/usr/local/bin:/usr/bin:/bin",
        "XDG_RUNTIME_DIR": str(runtime_dir),
        "XDG_CONFIG_HOME": str(root / "config"),
        "XDG_STATE_HOME": str(root / "state"),
        "XDG_CACHE_HOME": str(root / "cache"),
        "AMELIA_SHELL_BIN": str(shell_bin),
        "AMELIA_SOMMELIER_BIN": "/nonexistent",
        "AMELIA_START_PORTALS": "0",
        "AMELIA_ENABLE_XWAYLAND": "0",
        "AMELIA_ENABLE_FCITX5": "0",
        "AMELIA_NESTED": "1",
        "AMELIA_SESSION_EXEC": exec_command,
    }
    if share_dir is not None:
        env["XDG_DATA_DIRS"] = f"{share_dir}:/usr/local/share:/usr/share"
    display_process, display = start_nested_display(case, root)
    env["DISPLAY"] = display
    try:
        return subprocess.run(
            [str(LAUNCHER), "--ozone-platform=x11", "--ash-host-window-bounds=1280x720"],
            env=env,
            capture_output=True,
            text=True,
            timeout=timeout,
        ), runtime_dir
    finally:
        stop_nested_display(display_process)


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
        probes = matrix.get("automated_probes", [])
        self.assertTrue(probes, "matrix records no automated probes")
        for probe in probes:
            self.assertIn(probe["result"], KNOWN_RESULTS, f"{probe['id']} result is invalid")
        argv_probe = [probe for probe in probes if probe["id"] == "desktop-exec-argument-boundaries"]
        self.assertEqual(len(argv_probe), 1, "argv-boundary probe row must exist")
        self.assertIn("amelia-shell", argv_probe[0]["gated_on"])
        self.assertIn("launch verb", argv_probe[0]["deferred_work"])
        reconnect_probe = [probe for probe in probes if "reconnect" in probe["id"]]
        self.assertTrue(reconnect_probe, "matrix has no display reconnect probe row")
        focus = matrix.get("review_focus", [])
        focus_ids = {entry["id"] for entry in focus}
        self.assertIn("desktop-exec-argv-boundaries", focus_ids)
        self.assertIn("dbus-activation-owning-session-display", focus_ids)
        for entry in focus:
            self.assertIs(entry["runtime_verified"], False, f"{entry['id']} cannot claim runtime verification")
        corrections = matrix.get("code_corrections", [])
        self.assertEqual(len(corrections), 3, "all three launch-path corrections must be recorded")
        for entry in corrections:
            self.assertIs(entry["verified"], False, f"{entry['file']} cannot claim verification")
            self.assertIs(entry["compiled"], False, f"{entry['file']} cannot claim compilation")
        reconnect_only = [row for row in matrix.get("hardware_only", []) if "reconnect" in row["id"]]
        self.assertTrue(reconnect_only, "matrix has no hardware-only display reconnect record")

    def test_run_session_always_launches_in_nested_mode(self):
        source = inspect.getsource(run_session)
        self.assertIn(
            '"--ozone-platform=x11"',
            source,
            "run_session must pass --ozone-platform=x11 so the launcher sets IS_NESTED=1",
        )
        self.assertIn(
            '"AMELIA_NESTED": "1"',
            source,
            "run_session must set AMELIA_NESTED=1 in the session environment",
        )
        self.assertIn(
            "start_nested_display(case, root)",
            source,
            "run_session must supply an isolated nested display for the shell",
        )
        drm_flag = "--ozone-platform" + "=drm"
        self.assertNotIn(drm_flag, source)
        full_source = pathlib.Path(__file__).read_text()
        self.assertNotIn(
            drm_flag,
            full_source,
            "no test in this suite may request bare-metal DRM mode",
        )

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

    def test_desktop_exec_source_preserves_argv_boundaries(self):
        self.assertTrue(DESKTOP_ENTRY_SOURCE.is_file(), "amelia_desktop_entry.cc is missing")
        source = DESKTOP_ENTRY_SOURCE.read_text()
        self.assertIn(
            "std::vector<std::string> argv = BuildLaunchCommand(entry, path_env);",
            source,
            "the launch path must build an argv vector",
        )
        self.assertIn(
            "base::LaunchProcess(argv, options)",
            source,
            "the launch path must hand the argv vector to LaunchProcess",
        )
        self.assertIn(
            "ResolveProgramForLaunch(&argv, path_env)",
            source,
            "the argv[0] resolution must be applied to the built command",
        )
        self.assertIn(
            "(*argv)[0] = std::move(*resolved);",
            source,
            "only argv[0] may be rewritten",
        )
        for pattern in SHELL_OUT_PATTERNS:
            self.assertNotIn(pattern, source, f"the launch path must not reference {pattern!r}")

    @unittest.skip(
        "deferred product work: no programmatic desktop-entry launch verb "
        "exists yet through amelia-shell control.sock"
    )
    def test_desktop_exec_argument_boundaries(self):
        shell = find_real_shell()
        if shell is None:
            self.fail("missing prerequisite: built amelia-shell binary")
        self.fail(
            "missing prerequisite: no programmatic desktop-entry launch verb exists yet "
            f"through {shell} (deferred product work: an amelia-shell control.sock launch "
            "verb); the desktop-Exec argv-boundary Review Focus is not runtime-verified"
        )

    def test_dbus_activation_targets_child_display(self):
        shell = find_real_shell()
        if shell is None:
            self.fail("missing prerequisite: built amelia-shell binary")
        missing = dbus_tools_missing()
        if missing:
            self.fail("missing prerequisite: " + ", ".join(missing) + " required for D-Bus activation")
        with tempfile.TemporaryDirectory(prefix="amelia-interop-", dir="/tmp") as temp:
            root = pathlib.Path(temp)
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
            result, runtime = run_session(self, root, shell, command, share_dir=root / "share")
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
        shell = find_real_shell()
        if shell is None:
            self.fail("missing prerequisite: built amelia-shell binary")
        missing = dbus_tools_missing()
        if missing:
            self.fail("missing prerequisite: " + ", ".join(missing) + " required for isolated sessions")
        with tempfile.TemporaryDirectory(prefix="amelia-interop-a-", dir="/tmp") as first:
            with tempfile.TemporaryDirectory(prefix="amelia-interop-b-", dir="/tmp") as second:
                observed = []
                for temp in (first, second):
                    root = pathlib.Path(temp)
                    output = root / "launch-env.json"
                    dump = write_executable(root / "dump-env", DUMP_ENV)
                    result, runtime = run_session(self, root, shell, f"python3 {dump} {output}")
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

    def test_display_reconnect_uses_new_display_socket(self):
        shell = find_real_shell()
        if shell is None:
            self.fail("missing prerequisite: built amelia-shell binary")
        with tempfile.TemporaryDirectory(prefix="amelia-reconnect-", dir="/tmp") as temp:
            root = pathlib.Path(temp)
            runtime = root / "runtime"
            runtime.mkdir(mode=0o700)
            observed = []
            for label in ("first", "second"):
                probe = write_executable(root / f"display-probe-{label}", DISPLAY_PROBE)
                env_file = root / f"display-{label}.json"
                result, _ = run_session(self, root, shell, f"python3 {probe} {env_file}", runtime_dir=runtime)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertTrue(env_file.exists(), "session display environment was not captured")
                observed.append(json.loads(env_file.read_text()))
            first, second = observed
            self.assertTrue(first.get("WAYLAND_DISPLAY"), first)
            self.assertTrue(second.get("WAYLAND_DISPLAY"), second)
            self.assertTrue(first.get("client_connected"), "no client could connect to the first display socket")
            self.assertTrue(second.get("client_connected"), "no client could connect to the restarted display socket")
            self.assertNotEqual(
                first["WAYLAND_DISPLAY"],
                second["WAYLAND_DISPLAY"],
                "the restarted session reused the prior display socket",
            )
            self.assertFalse(
                display_socket_connects(runtime, first["WAYLAND_DISPLAY"]),
                "the prior display socket still accepts clients after the session restart",
            )

    def test_clipboard_wayland_x11_roundtrip(self):
        shell = find_real_shell()
        if shell is None:
            self.fail("missing prerequisite: built amelia-shell binary")
        required = ["wl-copy", "wl-paste"]
        if not (shutil.which("xclip") or shutil.which("xsel")):
            required.append("xclip-or-xsel")
        absent = [tool for tool in required if not shutil.which(tool)]
        if absent:
            self.fail("missing prerequisite: " + ", ".join(absent))
        with tempfile.TemporaryDirectory(prefix="amelia-clip-", dir="/tmp") as temp:
            root = pathlib.Path(temp)
            output = root / "clipboard.txt"
            script = root / "clipboard-roundtrip.sh"
            script.write_text(CLIPBOARD_SCRIPT)
            script.chmod(0o700)
            payload = "amelia clipboard payload"
            command = f"sh {script} '{payload}' > {output}"
            result, _ = run_session(self, root, shell, command)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            lines = output.read_text().splitlines() if output.exists() else []
            self.assertEqual(lines, [payload, payload])


if __name__ == "__main__":
    unittest.main()
