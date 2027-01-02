import os
import pathlib
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
import urllib.parse

ROOT = pathlib.Path(__file__).resolve().parents[2]
PORTAL_DIR = ROOT / "third_party" / "xdg-desktop-portal-ash"
PORTAL_SOURCES = (
    "Makefile",
    "portal.cpp",
    "portal.h",
    "daemon.cpp",
    "daemon.h",
    "screencast_session.cpp",
    "screencast_session.h",
    "xdg-desktop-portal-ash.cpp",
)
BUS_NAME = "org.freedesktop.impl.portal.desktop.ash"
PORTAL_PATH = "/org/freedesktop/portal/desktop"
SCREENSHOT_INTERFACE = "org.freedesktop.impl.portal.Screenshot"
REQUEST_INTERFACE = "org.freedesktop.impl.portal.Request"
TIMEOUT_ENV = "AMELIA_PORTAL_REQUEST_TIMEOUT_MS"


class PrerequisiteError(RuntimeError):
    pass


def short_temp_dir(prefix):
    bases = ["/tmp", tempfile.gettempdir()]
    for base in bases:
        if not os.path.isdir(base) or not os.access(base, os.W_OK):
            continue
        path = tempfile.mkdtemp(prefix=prefix, dir=base)
        if len(path) + len("/session/capture.sock") < 100:
            return path
        shutil.rmtree(path, ignore_errors=True)
    raise PrerequisiteError(
        "no short temporary directory is available for Unix domain sockets"
    )


def build_portal_daemon():
    temp = short_temp_dir("amelia-portal-build-")
    try:
        source = pathlib.Path(temp) / "source"
        source.mkdir(mode=0o700)
        for name in PORTAL_SOURCES:
            origin = PORTAL_DIR / name
            if not origin.is_file():
                raise PrerequisiteError(f"portal source {origin} is missing")
            shutil.copy2(origin, source / name)
        make = shutil.which("make")
        if make is None:
            raise PrerequisiteError("make is unavailable")
        try:
            result = subprocess.run(
                [
                    make,
                    "-C",
                    str(source),
                    "-j2",
                    "CXXFLAGS=-std=c++17 -O2 -Wall -Wextra -DAMELIA_PORTAL_TESTING",
                ],
                capture_output=True,
                text=True,
                timeout=180,
            )
        except subprocess.TimeoutExpired:
            raise PrerequisiteError("portal daemon build exceeded 180 seconds")
        binary = source / "xdg-desktop-portal-ash"
        if result.returncode != 0 or not binary.is_file():
            output = (result.stdout + result.stderr).strip()
            tail = output[-2000:] if output else "no build output"
            raise PrerequisiteError(
                "portal daemon build failed; libdbus-1 development headers, "
                "pkg-config and a C++17 compiler are required:\n" + tail
            )
        return temp, binary
    except Exception:
        shutil.rmtree(temp, ignore_errors=True)
        raise


class CapturePeer:
    def __init__(self, socket_path, responder=None):
        self.path = pathlib.Path(socket_path)
        self.responder = responder
        self.capture_received = threading.Event()
        self.closed_by_remote = threading.Event()
        self._stop = threading.Event()
        self._failure = None
        self._server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._server.bind(str(self.path))
        os.chmod(self.path, 0o600)
        self._server.listen(8)
        self._server.settimeout(0.05)
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    @property
    def failure(self):
        return self._failure

    def _run(self):
        try:
            while not self._stop.is_set():
                try:
                    connection, _ = self._server.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                connection.settimeout(0.05)
                try:
                    received = b""
                    responded = False
                    while not self._stop.is_set():
                        try:
                            chunk = connection.recv(64)
                        except socket.timeout:
                            continue
                        except OSError:
                            break
                        if not chunk:
                            self.closed_by_remote.set()
                            break
                        received += chunk
                        if b"capture\n" in received:
                            self.capture_received.set()
                            if self.responder is not None and not responded:
                                responded = True
                                self.responder(connection)
                finally:
                    connection.close()
        except Exception as error:
            self._failure = repr(error)
        finally:
            try:
                self._server.close()
            except OSError:
                pass

    def stop(self):
        self._stop.set()
        self._thread.join(timeout=2)
        try:
            self._server.close()
        except OSError:
            pass
        try:
            if self.path.exists():
                self.path.unlink()
        except OSError:
            pass


def send_image_reply(connection, payload, width=1, height=1):
    fd = os.memfd_create(
        "amelia-test-capture", os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING
    )
    try:
        os.write(fd, payload)
        os.lseek(fd, 0, os.SEEK_SET)
        header = f"OK {width} {height} {len(payload)}\n".encode()
        connection.sendmsg(
            [header],
            [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", fd))],
        )
    finally:
        os.close(fd)


class PortalContractTest(unittest.TestCase):
    _build_error = None
    _build_temp = None
    _portal_binary = None

    @classmethod
    def setUpClass(cls):
        try:
            cls._build_temp, cls._portal_binary = build_portal_daemon()
        except Exception as error:
            cls._build_error = str(error)

    @classmethod
    def tearDownClass(cls):
        if cls._build_temp:
            shutil.rmtree(cls._build_temp, ignore_errors=True)

    def setUp(self):
        if self._build_error:
            self.fail("missing prerequisite: " + self._build_error)
        try:
            import dbus
            import dbus.bus
            import dbus.mainloop.glib
            from gi.repository import GLib
        except Exception as error:
            self.fail(
                "missing prerequisite: dbus-python and PyGObject GLib are "
                f"required for the portal contract tests: {error}"
            )
        self.dbus = dbus
        self.GLib = GLib
        dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
        self.dbus_daemon = shutil.which("dbus-daemon")
        if self.dbus_daemon is None:
            self.fail("missing prerequisite: dbus-daemon is unavailable")
        self.temp = short_temp_dir("amelia-portal-test-")
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.base = pathlib.Path(self.temp)
        self.session_dir = self.base / "session"
        self.session_dir.mkdir(mode=0o700)
        self.runtime_dir = self.base / "run"
        self.runtime_dir.mkdir(mode=0o700)
        self.home_dir = self.base / "home"
        self.home_dir.mkdir(mode=0o700)
        self.portal_log_path = self.base / "portal.log"
        self.portal = None
        self.peer = None
        self.bus = None

    def start_harness(self, timeout_ms, extra_env=None, include_session_dir=True):
        bus_path = self.base / "bus"
        config_path = self.base / "bus.conf"
        config_path.write_text(
            "<!DOCTYPE busconfig PUBLIC "
            '"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN" '
            '"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">\n'
            "<busconfig>\n"
            "  <type>session</type>\n"
            f"  <listen>unix:path={bus_path}</listen>\n"
            "  <auth>EXTERNAL</auth>\n"
            '  <policy context="default">\n'
            '    <allow send_destination="*" eavesdrop="true"/>\n'
            '    <allow eavesdrop="true"/>\n'
            '    <allow own="*"/>\n'
            "  </policy>\n"
            "</busconfig>\n"
        )
        bus_log_path = self.base / "dbus.log"
        bus_log = open(bus_log_path, "wb")
        try:
            bus_process = subprocess.Popen(
                [self.dbus_daemon, "--config-file", str(config_path), "--nofork"],
                stdout=subprocess.DEVNULL,
                stderr=bus_log,
                start_new_session=True,
            )
        finally:
            bus_log.close()
        self.addCleanup(self.terminate, bus_process)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if bus_process.poll() is not None:
                self.fail(
                    "private dbus-daemon exited during startup:\n"
                    + bus_log_path.read_text(errors="replace")
                )
            if bus_path.exists():
                break
            time.sleep(0.02)
        if not bus_path.exists():
            self.fail("private dbus-daemon did not create its socket")

        address = f"unix:path={bus_path}"
        self.bus_address = address
        env = os.environ.copy()
        env.pop("AMELIA_PORTAL_CAPTURE_SOCKET", None)
        env["DBUS_SESSION_BUS_ADDRESS"] = address
        if include_session_dir:
            env["AMELIA_SESSION_DIR"] = str(self.session_dir)
        else:
            env.pop("AMELIA_SESSION_DIR", None)
        env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        env["HOME"] = str(self.home_dir)
        env[TIMEOUT_ENV] = str(timeout_ms)
        if extra_env:
            env.update(extra_env)
        log = open(self.portal_log_path, "wb")
        try:
            self.portal = subprocess.Popen(
                [str(self._portal_binary)],
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=log,
                start_new_session=True,
            )
        finally:
            log.close()
        self.addCleanup(self.terminate, self.portal)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if self.portal.poll() is not None:
                self.fail(
                    "portal daemon exited during startup:\n" + self.portal_log()
                )
            if "serving" in self.portal_log():
                break
            time.sleep(0.02)
        if "serving" not in self.portal_log():
            self.fail("portal daemon did not report that it is serving")

        self.bus = self.dbus.bus.BusConnection(
            address, mainloop=self.dbus.mainloop.glib.DBusGMainLoop()
        )
        self.addCleanup(self.close_connection, self.bus)
        self.wait_until(
            lambda: self.bus.name_has_owner(BUS_NAME),
            5,
            "portal daemon did not acquire its bus name",
        )

    def start_peer(self, responder=None):
        self.peer = CapturePeer(
            self.session_dir / "capture.sock", responder=responder
        )
        self.addCleanup(self.peer.stop)
        if self.peer.failure:
            self.fail(f"capture peer failed: {self.peer.failure}")

    def terminate(self, process):
        if process is None or process.poll() is not None:
            return
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=2)

    def close_connection(self, connection):
        try:
            connection.close()
        except Exception:
            pass

    def portal_log(self):
        try:
            return self.portal_log_path.read_text(errors="replace")
        except OSError:
            return ""

    def completion_lines(self, handle):
        marker = f"request {handle} completed"
        return [line for line in self.portal_log().splitlines() if marker in line]

    def pump(self):
        context = self.GLib.MainContext.default()
        while context.pending():
            context.iteration(False)

    def wait_until(self, condition, timeout, message):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.pump()
            if condition():
                return
            time.sleep(0.01)
        self.pump()
        if not condition():
            self.fail(message)

    def settle(self, seconds=0.3):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.pump()
            time.sleep(0.01)

    def open_connection(self):
        connection = self.dbus.bus.BusConnection(
            self.bus_address,
            mainloop=self.dbus.mainloop.glib.DBusGMainLoop(),
        )
        self.addCleanup(self.close_connection, connection)
        return connection

    def start_screenshot(self, connection, handle):
        state = {"done": False, "replies": 0, "errors": 0}
        proxy = connection.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
        interface = self.dbus.Interface(proxy, SCREENSHOT_INTERFACE)

        def on_reply(*args):
            state["replies"] += 1
            state["done"] = True
            state["args"] = args

        def on_error(error):
            state["errors"] += 1
            state["done"] = True
            state["error"] = error

        interface.Screenshot(
            self.dbus.ObjectPath(handle),
            "org.freedesktop.PortalContractTest",
            "",
            self.dbus.Dictionary({}, signature="sv"),
            reply_handler=on_reply,
            error_handler=on_error,
            timeout=10,
        )
        return state

    def close_request(self, connection, handle):
        state = {"done": False, "replies": 0, "errors": 0}
        proxy = connection.get_object(BUS_NAME, handle, introspect=False)
        interface = self.dbus.Interface(proxy, REQUEST_INTERFACE)

        def on_reply(*args):
            state["replies"] += 1
            state["done"] = True
            state["args"] = args

        def on_error(error):
            state["errors"] += 1
            state["done"] = True
            state["error"] = error

        interface.Close(
            reply_handler=on_reply,
            error_handler=on_error,
            timeout=5,
        )
        return state

    def assert_response(self, state, expected, expected_results=None):
        self.assertTrue(state["done"], "request did not reach a terminal state")
        self.assertEqual(state["errors"], 0, f"request failed: {state.get('error')}")
        self.assertEqual(state["replies"], 1)
        response, results = state["args"]
        self.assertEqual(int(response), expected)
        if expected_results is not None:
            self.assertEqual(len(results), expected_results)
        return results

    def test_close_completes_once(self):
        self.start_harness(5000)
        self.start_peer()
        handle = "/org/freedesktop/portal/desktop/request/test/close_1"
        state = self.start_screenshot(self.bus, handle)
        self.wait_until(
            lambda: self.peer.capture_received.is_set(),
            3,
            "portal did not send the capture request to the session socket",
        )
        self.assertFalse(state["done"], "screenshot completed before Close")
        close_state = self.close_request(self.bus, handle)
        self.wait_until(lambda: close_state["done"], 3, "Close did not return")
        self.assertEqual(close_state["errors"], 0, str(close_state.get("error")))
        self.wait_until(lambda: state["done"], 3, "Screenshot did not complete")
        self.assert_response(state, 1, 0)
        self.wait_until(
            lambda: self.peer.closed_by_remote.is_set(),
            3,
            "portal did not close the capture peer connection",
        )
        self.wait_until(
            lambda: len(self.completion_lines(handle)) == 1,
            3,
            "portal did not log exactly one completion",
        )
        second = self.close_request(self.bus, handle)
        self.wait_until(lambda: second["done"], 2, "second Close received no reply")
        self.assertIn(
            "error",
            second,
            "Close succeeded again after the request had completed",
        )
        self.settle()
        lines = self.completion_lines(handle)
        self.assertEqual(len(lines), 1, lines)
        self.assertIn("response=1", lines[0])
        self.assertEqual(state["replies"], 1)

    def test_foreign_sender_cannot_close_request(self):
        self.start_harness(5000)
        self.start_peer()
        handle = "/org/freedesktop/portal/desktop/request/test/foreign_1"
        state = self.start_screenshot(self.bus, handle)
        self.wait_until(
            lambda: self.peer.capture_received.is_set(),
            3,
            "portal did not send the capture request to the session socket",
        )
        foreign = self.open_connection()
        close_state = self.close_request(foreign, handle)
        self.wait_until(lambda: close_state["done"], 3, "foreign Close did not return")
        self.assertEqual(close_state["replies"], 0)
        self.assertEqual(close_state["errors"], 1)
        self.assertEqual(
            close_state["error"].get_dbus_name(),
            "org.freedesktop.DBus.Error.AccessDenied",
        )
        self.assertFalse(state["done"], "foreign Close completed the request")
        self.assertFalse(
            self.peer.closed_by_remote.is_set(),
            "foreign Close closed the capture peer connection",
        )
        self.settle(0.2)
        self.assertEqual(self.completion_lines(handle), [])
        owner_close = self.close_request(self.bus, handle)
        self.wait_until(lambda: owner_close["done"], 3, "owner Close did not return")
        self.assertEqual(owner_close["errors"], 0, str(owner_close.get("error")))
        self.wait_until(lambda: state["done"], 3, "owner Close did not complete")
        self.assert_response(state, 1, 0)
        self.wait_until(
            lambda: self.peer.closed_by_remote.is_set(),
            3,
            "portal did not close the capture peer connection",
        )
        self.wait_until(
            lambda: len(self.completion_lines(handle)) == 1,
            3,
            "portal did not log exactly one completion",
        )
        self.settle()
        lines = self.completion_lines(handle)
        self.assertEqual(len(lines), 1, lines)
        self.assertIn("response=1", lines[0])

    def test_timeout_reports_failure(self):
        self.start_harness(300)
        self.start_peer()
        handle = "/org/freedesktop/portal/desktop/request/test/timeout_1"
        started = time.monotonic()
        state = self.start_screenshot(self.bus, handle)
        self.wait_until(
            lambda: self.peer.capture_received.is_set(),
            3,
            "portal did not send the capture request to the session socket",
        )
        self.wait_until(lambda: state["done"], 4, "timed out request did not complete")
        elapsed = time.monotonic() - started
        self.assert_response(state, 2, 0)
        self.assertGreaterEqual(elapsed, 0.2)
        self.assertLess(elapsed, 3.0)
        self.wait_until(
            lambda: self.peer.closed_by_remote.is_set(),
            3,
            "portal did not close the capture peer connection",
        )
        self.wait_until(
            lambda: len(self.completion_lines(handle)) == 1,
            3,
            "portal did not log exactly one completion",
        )
        self.settle()
        lines = self.completion_lines(handle)
        self.assertEqual(len(lines), 1, lines)
        self.assertIn("response=2", lines[0])
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_cancelled_result_reports_cancelled(self):
        self.start_harness(5000)
        self.start_peer(
            responder=lambda connection: connection.sendall(b"ERR cancelled\n")
        )
        handle = "/org/freedesktop/portal/desktop/request/test/cancel_reply_1"
        state = self.start_screenshot(self.bus, handle)
        self.wait_until(
            lambda: state["done"], 3, "cancelled capture did not complete"
        )
        self.assert_response(state, 1, 0)
        self.wait_until(
            lambda: self.peer.closed_by_remote.is_set(),
            3,
            "portal did not close the capture peer connection",
        )
        self.wait_until(
            lambda: len(self.completion_lines(handle)) == 1,
            3,
            "portal did not log exactly one completion",
        )
        self.settle()
        lines = self.completion_lines(handle)
        self.assertEqual(len(lines), 1, lines)
        self.assertIn("response=1", lines[0])
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_slow_consent_succeeds_with_configured_timeout(self):
        self.start_harness(20000)
        payload = b"\x89PNG\r\n\x1a\nslow"

        def responder(connection):
            time.sleep(5.5)
            send_image_reply(connection, payload)

        self.start_peer(responder)
        handle = "/org/freedesktop/portal/desktop/request/test/slow_1"
        started = time.monotonic()
        state = self.start_screenshot(self.bus, handle)
        self.wait_until(
            lambda: self.peer.capture_received.is_set(),
            3,
            "portal did not send the capture request to the session socket",
        )
        self.wait_until(lambda: state["done"], 8, "slow capture did not complete")
        elapsed = time.monotonic() - started
        self.assertGreaterEqual(elapsed, 5.0)
        results = self.assert_response(state, 0, 1)
        uri = str(results["uri"])
        self.assertTrue(uri.startswith("file://"), uri)
        self.assertTrue(uri.endswith(".png"), uri)
        path = pathlib.Path(urllib.parse.unquote(uri[len("file://") :]))
        self.assertTrue(path.is_file(), path)
        self.assertEqual(path.stat().st_mode & 0o777, 0o600)
        self.assertEqual(path.read_bytes(), payload)
        self.wait_until(
            lambda: len(self.completion_lines(handle)) == 1,
            3,
            "portal did not log exactly one completion",
        )
        self.settle()
        lines = self.completion_lines(handle)
        self.assertEqual(len(lines), 1, lines)
        self.assertIn("response=0", lines[0])
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_sender_disconnect_completes_once(self):
        self.start_harness(5000)
        self.start_peer()
        handle = "/org/freedesktop/portal/desktop/request/test/disconnect_1"
        caller = self.open_connection()
        state = self.start_screenshot(caller, handle)
        self.wait_until(
            lambda: self.peer.capture_received.is_set(),
            3,
            "portal did not send the capture request to the session socket",
        )
        caller.close()
        self.wait_until(
            lambda: len(self.completion_lines(handle)) == 1,
            4,
            "sender disconnect did not complete the request exactly once",
        )
        self.wait_until(
            lambda: self.peer.closed_by_remote.is_set(),
            3,
            "portal did not close the capture peer connection",
        )
        self.settle()
        lines = self.completion_lines(handle)
        self.assertEqual(len(lines), 1, lines)
        self.assertIn("response=1", lines[0])
        self.assertIsNone(self.portal.poll(), self.portal_log())
        self.assertTrue(self.bus.name_has_owner(BUS_NAME))
        peer = self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
        self.dbus.Interface(peer, "org.freedesktop.DBus.Peer").Ping(timeout=2)

    def start_extra_bus(self, name="sysbus"):
        bus_path = self.base / name
        config_path = self.base / f"{name}.conf"
        config_path.write_text(
            "<!DOCTYPE busconfig PUBLIC "
            '"-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN" '
            '"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">\n'
            "<busconfig>\n"
            "  <type>session</type>\n"
            f"  <listen>unix:path={bus_path}</listen>\n"
            "  <auth>EXTERNAL</auth>\n"
            '  <policy context="default">\n'
            '    <allow send_destination="*" eavesdrop="true"/>\n'
            '    <allow eavesdrop="true"/>\n'
            '    <allow own="*"/>\n'
            "  </policy>\n"
            "</busconfig>\n"
        )
        bus_log = open(self.base / f"{name}.log", "wb")
        try:
            proc = subprocess.Popen(
                [self.dbus_daemon, "--config-file", str(config_path), "--nofork"],
                stdout=subprocess.DEVNULL,
                stderr=bus_log,
                start_new_session=True,
            )
        finally:
            bus_log.close()
        self.addCleanup(self.terminate, proc)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                self.fail(f"extra dbus-daemon {name} exited early")
            if bus_path.exists():
                break
            time.sleep(0.02)
        if not bus_path.exists():
            self.fail(f"extra dbus-daemon {name} did not create socket")
        return f"unix:path={bus_path}"

    def start_mock_bridge(self, auto_reply=True):
        dbus = self.dbus
        import dbus.service
        conn = self.open_connection()
        state = {"cancelled": [], "wallpaper_calls": [], "pick_calls": [], "obj": None, "name": None}
        state["name"] = dbus.service.BusName("org.amelia.Shell.PortalBridge", conn)

        class MockBridge(dbus.service.Object):
            def __init__(self):
                super().__init__(conn, "/org/amelia/Shell/PortalBridge")
                self.color_scheme = dbus.UInt32(1)
                self.accent = (0.2, 0.4, 0.8)
                self.contrast = dbus.UInt32(1)

            @dbus.service.method("org.amelia.Shell.PortalBridge", in_signature="", out_signature="udddu")
            def GetAppearance(self):
                return (
                    self.color_scheme,
                    dbus.Double(self.accent[0]),
                    dbus.Double(self.accent[1]),
                    dbus.Double(self.accent[2]),
                    self.contrast,
                )

            @dbus.service.method(
                "org.amelia.Shell.PortalBridge",
                in_signature="ss",
                out_signature="uddd",
                async_callbacks=("reply_cb", "error_cb"),
            )
            def PickColor(self, handle, app_id, reply_cb, error_cb):
                state["pick_calls"].append((str(handle), str(app_id)))
                if auto_reply:
                    reply_cb(dbus.UInt32(0), dbus.Double(0.25), dbus.Double(0.5), dbus.Double(0.75))
                else:
                    state.setdefault("pending", []).append((str(handle), reply_cb))

            @dbus.service.method(
                "org.amelia.Shell.PortalBridge",
                in_signature="ssssb",
                out_signature="u",
                async_callbacks=("reply_cb", "error_cb"),
            )
            def SetWallpaper(self, handle, app_id, uri, set_on, show_preview, reply_cb, error_cb):
                state["wallpaper_calls"].append((str(handle), str(app_id), str(uri), str(set_on), bool(show_preview)))
                if auto_reply:
                    reply_cb(dbus.UInt32(0))
                else:
                    state.setdefault("pending", []).append((str(handle), reply_cb))

            @dbus.service.method("org.amelia.Shell.PortalBridge", in_signature="s", out_signature="")
            def CancelRequest(self, handle):
                state["cancelled"].append(str(handle))

            @dbus.service.signal("org.amelia.Shell.PortalBridge", signature="udddu")
            def AppearanceChanged(self, scheme, r, g, b, contrast):
                pass

        state["obj"] = MockBridge()
        self.addCleanup(lambda: state.update({"obj": None, "name": None}))
        self.wait_until(lambda: conn.name_has_owner("org.amelia.Shell.PortalBridge"), 3, "mock bridge failed to register")
        return state

    def test_settings_properties_and_live_signal(self):
        self.start_harness(5000)
        bridge = self.start_mock_bridge()
        self.wait_until(
            lambda: int(
                self.dbus.Interface(
                    self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False),
                    "org.freedesktop.impl.portal.Settings",
                ).Read("org.freedesktop.appearance", "color-scheme", timeout=2)
            )
            == 1,
            4,
            "settings did not sync initial color-scheme from bridge",
        )
        props = self.dbus.Interface(
            self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False),
            "org.freedesktop.DBus.Properties",
        )
        self.assertEqual(int(props.Get("org.freedesktop.impl.portal.Settings", "version", timeout=2)), 2)
        settings = self.dbus.Interface(
            self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False),
            "org.freedesktop.impl.portal.Settings",
        )
        accent = settings.ReadOne("org.freedesktop.appearance", "accent-color", timeout=2)
        self.assertEqual(len(accent), 3)
        self.assertAlmostEqual(float(accent[0]), 0.2, places=3)
        all_vals = settings.ReadAll(["org.freedesktop.*"], timeout=2)
        self.assertIn("org.freedesktop.appearance", all_vals)
        self.assertEqual(int(all_vals["org.freedesktop.appearance"]["contrast"]), 1)
        with self.assertRaises(self.dbus.exceptions.DBusException) as ctx:
            settings.Read("org.freedesktop.appearance", "missing-key", timeout=2)
        self.assertEqual(ctx.exception.get_dbus_name(), "org.freedesktop.portal.Error.NotFound")
        changed = []
        self.bus.add_signal_receiver(
            lambda ns, key, val: changed.append((str(ns), str(key), int(val))),
            signal_name="SettingChanged",
            dbus_interface="org.freedesktop.impl.portal.Settings",
            path=PORTAL_PATH,
        )
        self.dbus.Interface(
            self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False),
            "org.freedesktop.DBus.Peer",
        ).Ping(timeout=2)
        bridge["obj"].AppearanceChanged(
            self.dbus.UInt32(2), self.dbus.Double(0.2), self.dbus.Double(0.4), self.dbus.Double(0.8), self.dbus.UInt32(1)
        )
        self.wait_until(lambda: len(changed) == 1, 3, "SettingChanged was not emitted")
        self.assertEqual(changed[0], ("org.freedesktop.appearance", "color-scheme", 2))

    def test_pick_color_and_wallpaper_contracts(self):
        self.start_harness(5000)
        bridge = self.start_mock_bridge(auto_reply=True)
        proxy = self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
        shot = self.dbus.Interface(proxy, SCREENSHOT_INTERFACE)
        pick_state = {"done": False}
        shot.PickColor(
            self.dbus.ObjectPath("/org/freedesktop/portal/desktop/request/test/pick_1"),
            "org.example.App",
            "",
            self.dbus.Dictionary({}, signature="sv"),
            reply_handler=lambda *args: pick_state.update({"done": True, "args": args}),
            error_handler=lambda err: pick_state.update({"done": True, "error": err}),
            timeout=5,
        )
        self.wait_until(lambda: pick_state["done"], 5, "PickColor did not reply")
        self.assertNotIn("error", pick_state, str(pick_state.get("error")))
        res, results = pick_state["args"]
        self.assertEqual(int(res), 0)
        color = results["color"]
        self.assertEqual(len(color), 3)
        self.assertEqual(tuple(round(float(c), 2) for c in color), (0.25, 0.5, 0.75))
        wallpaper = self.dbus.Interface(proxy, "org.freedesktop.impl.portal.Wallpaper")
        wp_state = {"done": False}
        wallpaper.SetWallpaperURI(
            self.dbus.ObjectPath("/org/freedesktop/portal/desktop/request/test/wp_1"),
            "org.example.App",
            "",
            "file:///tmp/test.png",
            self.dbus.Dictionary({"set-on": "lockscreen", "show-preview": True}, signature="sv"),
            reply_handler=lambda *args: wp_state.update({"done": True, "args": args}),
            error_handler=lambda err: wp_state.update({"done": True, "error": err}),
            timeout=5,
        )
        self.wait_until(lambda: wp_state["done"], 5, "SetWallpaperURI did not reply")
        self.assertNotIn("error", wp_state, str(wp_state.get("error")))
        wp_res = wp_state["args"][0]
        self.assertEqual(int(wp_res), 0)
        self.assertEqual(bridge["wallpaper_calls"][0][3], "lockscreen")

    def test_inhibit_refcount_multiplex_and_caps(self):
        import select
        import dbus.service
        sys_addr = self.start_extra_bus("sysbus")
        sys_conn = self.dbus.bus.BusConnection(sys_addr, mainloop=self.dbus.mainloop.glib.DBusGMainLoop())
        self.addCleanup(self.close_connection, sys_conn)
        inhibit_fds = []
        bus_name = dbus.service.BusName("org.freedesktop.login1", sys_conn)

        class MockLogind(dbus.service.Object):
            @dbus.service.method("org.freedesktop.login1.Manager", in_signature="ssss", out_signature="h")
            def Inhibit(self, what, who, why, mode):
                r, w = os.pipe()
                os.set_blocking(r, False)
                inhibit_fds.append((str(what), r))
                try:
                    return self.dbus_fd(w)
                finally:
                    os.close(w)

            def dbus_fd(self, fd):
                return dbus.types.UnixFd(fd)

        mock_logind = MockLogind(sys_conn, "/org/freedesktop/login1")
        self._mock_logind = (bus_name, mock_logind)
        self.addCleanup(lambda: setattr(self, "_mock_logind", None))
        self.addCleanup(lambda: [os.close(r) for _, r in inhibit_fds])
        self.wait_until(lambda: sys_conn.name_has_owner("org.freedesktop.login1"), 3, "mock logind did not register")

        self.start_harness(
            5000, extra_env={"AMELIA_PORTAL_SYSTEM_BUS_ADDRESS": sys_addr}
        )

        proxy = self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
        inhibit = self.dbus.Interface(proxy, "org.freedesktop.impl.portal.Inhibit")
        h1 = "/org/freedesktop/portal/desktop/request/test/inh_1"
        h2 = "/org/freedesktop/portal/desktop/request/test/inh_2"
        inhibit.Inhibit(self.dbus.ObjectPath(h1), "app.one", "", self.dbus.UInt32(4), self.dbus.Dictionary({"reason": "video"}, signature="sv"), timeout=5)
        self.wait_until(lambda: len(inhibit_fds) == 1, 4, "portal did not acquire logind fd")
        self.assertEqual(inhibit_fds[0][0], "sleep")
        inhibit.Inhibit(self.dbus.ObjectPath(h2), "app.two", "", self.dbus.UInt32(4), self.dbus.Dictionary({"reason": "game"}, signature="sv"), timeout=5)
        self.settle(0.2)
        self.assertEqual(len(inhibit_fds), 1)

        rfd = inhibit_fds[0][1]
        c1 = self.close_request(self.bus, h1)
        self.wait_until(lambda: c1["done"], 3, "first Close did not finish")
        self.settle(0.2)
        readable, _, _ = select.select([rfd], [], [], 0.0)
        self.assertEqual(readable, [])

        c2 = self.close_request(self.bus, h2)
        self.wait_until(lambda: c2["done"], 3, "second Close did not finish")
        self.wait_until(lambda: bool(select.select([rfd], [], [], 0.0)[0]) and os.read(rfd, 1) == b"", 3, "logind fd was not closed after refcount reached 0")

        for i in range(16):
            inhibit.Inhibit(
                self.dbus.ObjectPath(f"/org/freedesktop/portal/desktop/request/test/cap_{i}"),
                "cap.app",
                "",
                self.dbus.UInt32(8),
                self.dbus.Dictionary({}, signature="sv"),
                timeout=5,
            )
        with self.assertRaises(self.dbus.exceptions.DBusException) as ctx:
            inhibit.Inhibit(
                self.dbus.ObjectPath("/org/freedesktop/portal/desktop/request/test/cap_overflow"),
                "cap.app",
                "",
                self.dbus.UInt32(8),
                self.dbus.Dictionary({}, signature="sv"),
                timeout=5,
            )
        self.assertEqual(ctx.exception.get_dbus_name(), "org.freedesktop.DBus.Error.LimitsExceeded")

        inhibit.Inhibit(
            self.dbus.ObjectPath("/org/freedesktop/portal/desktop/request/test/user_switch"),
            "switch.app",
            "",
            self.dbus.UInt32(2),
            self.dbus.Dictionary({}, signature="sv"),
            timeout=5,
        )
        for bad_flag in (0, 0x80000001):
            with self.assertRaises(self.dbus.exceptions.DBusException) as ctx:
                inhibit.Inhibit(
                    self.dbus.ObjectPath(f"/org/freedesktop/portal/desktop/request/test/bad_{bad_flag}"),
                    "bad.app",
                    "",
                    self.dbus.UInt32(bad_flag),
                    self.dbus.Dictionary({}, signature="sv"),
                    timeout=5,
                )
            self.assertEqual(ctx.exception.get_dbus_name(), "org.freedesktop.DBus.Error.InvalidArgs")

        other = self.open_connection()
        inh_other = self.dbus.Interface(
            other.get_object(BUS_NAME, PORTAL_PATH, introspect=False),
            "org.freedesktop.impl.portal.Inhibit",
        )
        h_disc = "/org/freedesktop/portal/desktop/request/test/disc_1"
        inh_other.Inhibit(
            self.dbus.ObjectPath(h_disc),
            "disc.app",
            "",
            self.dbus.UInt32(1),
            self.dbus.Dictionary({}, signature="sv"),
            timeout=5,
        )
        self.wait_until(lambda: any(w == "shutdown" for w, _ in inhibit_fds), 4, "shutdown lock missing")
        with self.assertRaises(self.dbus.exceptions.DBusException) as ctx:
            self.dbus.Interface(
                self.bus.get_object(BUS_NAME, h_disc, introspect=False),
                REQUEST_INTERFACE,
            ).Close(timeout=2)
        self.assertEqual(ctx.exception.get_dbus_name(), "org.freedesktop.DBus.Error.AccessDenied")
        self.close_connection(other)
        shutdown_rfd = next(r for w, r in inhibit_fds if w == "shutdown")
        self.wait_until(
            lambda: bool(select.select([shutdown_rfd], [], [], 0.0)[0]) and os.read(shutdown_rfd, 1) == b"",
            3,
            "shutdown logind fd was not closed on caller disconnect",
        )

    def test_settings_glob_and_properties_set(self):
        self.start_harness(5000)
        bridge = self.start_mock_bridge()
        proxy = self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
        settings = self.dbus.Interface(proxy, "org.freedesktop.impl.portal.Settings")
        self.wait_until(
            lambda: int(
                settings.Read("org.freedesktop.appearance", "color-scheme", timeout=2)
            )
            == 1,
            4,
            "settings did not sync initial color-scheme from bridge",
        )
        bad_glob = settings.ReadAll(["org.freedesktop.app*"], timeout=2)
        self.assertNotIn("org.freedesktop.appearance", bad_glob)
        props = self.dbus.Interface(proxy, "org.freedesktop.DBus.Properties")
        with self.assertRaises(self.dbus.exceptions.DBusException) as ctx:
            props.Set("org.freedesktop.impl.portal.Settings", "version", self.dbus.UInt32(9), timeout=2)
        self.assertEqual(ctx.exception.get_dbus_name(), "org.freedesktop.DBus.Error.PropertyReadOnly")
        changes = []
        self.bus.add_signal_receiver(
            lambda ns, key, val: changes.append((str(ns), str(key))),
            signal_name="SettingChanged",
            dbus_interface="org.freedesktop.impl.portal.Settings",
            path=PORTAL_PATH,
        )
        self.dbus.Interface(proxy, "org.freedesktop.DBus.Peer").Ping(timeout=2)
        bridge["obj"].AppearanceChanged(
            self.dbus.UInt32(1), self.dbus.Double(0.9), self.dbus.Double(0.4), self.dbus.Double(0.8), self.dbus.UInt32(0)
        )
        self.wait_until(lambda: len(changes) == 2, 3, "accent-color and contrast SettingChanged missing")
        self.assertEqual(
            {c for c in changes},
            {("org.freedesktop.appearance", "accent-color"), ("org.freedesktop.appearance", "contrast")},
        )

    def test_bridge_cancel_access_denied_and_missing_bridge(self):
        self.start_harness(5000)
        proxy = self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
        shot = self.dbus.Interface(proxy, SCREENSHOT_INTERFACE)
        res, _ = shot.PickColor(
            self.dbus.ObjectPath("/org/freedesktop/portal/desktop/request/test/pick_missing"),
            "org.example.App",
            "",
            self.dbus.Dictionary({}, signature="sv"),
            timeout=5,
        )
        self.assertEqual(int(res), 2)

        bridge = self.start_mock_bridge(auto_reply=False)
        h_pick = "/org/freedesktop/portal/desktop/request/test/pick_cancel"
        result = {}
        error = {}

        def on_reply(code, payload):
            result["code"] = int(code)

        def on_error(err):
            error["name"] = err.get_dbus_name()

        shot.PickColor(
            self.dbus.ObjectPath(h_pick),
            "org.example.App",
            "",
            self.dbus.Dictionary({}, signature="sv"),
            reply_handler=on_reply,
            error_handler=on_error,
            timeout=5,
        )
        self.wait_until(lambda: len(bridge["pick_calls"]) == 1, 3, "mock bridge did not receive PickColor")
        other = self.open_connection()
        with self.assertRaises(self.dbus.exceptions.DBusException) as ctx:
            self.dbus.Interface(
                other.get_object(BUS_NAME, h_pick, introspect=False),
                REQUEST_INTERFACE,
            ).Close(timeout=2)
        self.assertEqual(ctx.exception.get_dbus_name(), "org.freedesktop.DBus.Error.AccessDenied")
        closer = self.close_request(self.bus, h_pick)
        self.wait_until(lambda: closer["done"] and "code" in result, 3, "PickColor did not cancel cleanly")
        self.assertEqual(result["code"], 1)
        self.assertIn(h_pick, bridge["cancelled"])

    def test_screenshot_without_session_dir_returns_failure_code(self):
        self.start_harness(5000, include_session_dir=False)
        shot = self.dbus.Interface(
            self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False),
            SCREENSHOT_INTERFACE,
        )
        res, results = shot.Screenshot(
            self.dbus.ObjectPath("/org/freedesktop/portal/desktop/request/test/shot_nodir"),
            "org.example.App",
            "",
            self.dbus.Dictionary({}, signature="sv"),
            timeout=5,
        )
        self.assertEqual(int(res), 2)
        self.assertEqual(dict(results), {})



if __name__ == "__main__":
    unittest.main()