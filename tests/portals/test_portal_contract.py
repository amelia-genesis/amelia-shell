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
                [make, "-C", str(source), "-j2"],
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

    def start_harness(self, timeout_ms):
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
        env["AMELIA_SESSION_DIR"] = str(self.session_dir)
        env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        env["HOME"] = str(self.home_dir)
        env[TIMEOUT_ENV] = str(timeout_ms)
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


if __name__ == "__main__":
    unittest.main()