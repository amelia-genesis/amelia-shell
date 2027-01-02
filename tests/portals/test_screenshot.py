import ctypes
import ctypes.util
import os
import pathlib
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.parse
import zlib

TESTS_DIR = pathlib.Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

from test_portal_contract import (
    BUS_NAME,
    PORTAL_PATH,
    PrerequisiteError,
    SCREENSHOT_INTERFACE,
    build_portal_daemon,
    short_temp_dir,
)

ROOT = TESTS_DIR.parents[1]
SHELL_CANDIDATES = (
    ROOT / "out" / "Amelia" / "amelia-shell",
    ROOT / "out" / "Default" / "amelia-shell",
)
WIDTH = 1280
HEIGHT = 720
FIXTURE_SIZE = 64
QUADRANTS = {
    (FIXTURE_SIZE // 4, FIXTURE_SIZE // 4): (255, 0, 0),
    (FIXTURE_SIZE * 3 // 4, FIXTURE_SIZE // 4): (0, 255, 0),
    (FIXTURE_SIZE // 4, FIXTURE_SIZE * 3 // 4): (0, 0, 255),
    (FIXTURE_SIZE * 3 // 4, FIXTURE_SIZE * 3 // 4): (255, 255, 0),
}
SAMPLES = (
    (WIDTH // 4, HEIGHT // 4, (255, 0, 0)),
    (WIDTH * 3 // 4, HEIGHT // 4, (0, 255, 0)),
    (WIDTH // 4, HEIGHT * 3 // 4, (0, 0, 255)),
    (WIDTH * 3 // 4, HEIGHT * 3 // 4, (255, 255, 0)),
)
COLOR_TOLERANCE = 24


def png_chunk(kind, payload):
    body = kind + payload
    return (
        struct.pack(">I", len(payload))
        + body
        + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
    )


def encode_rgb_png(width, height, rows):
    raw = b"".join(b"\x00" + bytes(row) for row in rows)
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", header)
        + png_chunk(b"IDAT", zlib.compress(raw, 9))
        + png_chunk(b"IEND", b"")
    )


def write_quadrant_fixture(path):
    rows = []
    for y in range(FIXTURE_SIZE):
        row = []
        for x in range(FIXTURE_SIZE):
            key = (
                (FIXTURE_SIZE // 4 if x < FIXTURE_SIZE // 2 else FIXTURE_SIZE * 3 // 4),
                (FIXTURE_SIZE // 4 if y < FIXTURE_SIZE // 2 else FIXTURE_SIZE * 3 // 4),
            )
            row.extend(QUADRANTS[key])
        rows.append(row)
    path.write_bytes(encode_rgb_png(FIXTURE_SIZE, FIXTURE_SIZE, rows))


def paeth(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG stream")
    offset = 8
    width = height = depth = color = interlace = None
    compressed = bytearray()
    while offset + 8 <= len(data):
        length, kind = struct.unpack(">I4s", data[offset : offset + 8])
        payload = data[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(
                ">IIBBBBB", payload
            )
        elif kind == b"IDAT":
            compressed.extend(payload)
        elif kind == b"IEND":
            break
    if width is None or depth != 8 or interlace != 0:
        raise ValueError(
            f"unsupported PNG layout depth={depth} interlace={interlace}"
        )
    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(color)
    if channels is None:
        raise ValueError(f"unsupported PNG color type {color}")
    stride = width * channels
    raw = zlib.decompress(bytes(compressed))
    if len(raw) != height * (stride + 1):
        raise ValueError("PNG data length does not match its header")
    previous = bytearray(stride)
    pixels = bytearray()
    for y in range(height):
        start = y * (stride + 1)
        filter_type = raw[start]
        line = bytearray(raw[start + 1 : start + 1 + stride])
        if filter_type == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif filter_type == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 0xFF
        elif filter_type == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif filter_type == 4:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                upper_left = previous[i - channels] if i >= channels else 0
                line[i] = (
                    line[i] + paeth(left, previous[i], upper_left)
                ) & 0xFF
        elif filter_type != 0:
            raise ValueError(f"unsupported PNG filter {filter_type}")
        pixels.extend(line)
        previous = line
    return width, height, channels, pixels


def sample_rgb(width, height, channels, pixels, x, y):
    index = (y * width + x) * channels
    if channels == 1:
        value = pixels[index]
        return value, value, value
    if channels == 2:
        value = pixels[index]
        return value, value, value
    return pixels[index], pixels[index + 1], pixels[index + 2]


class X11Clicker:
    def __init__(self):
        self.xdotool = shutil.which("xdotool")
        self.x11 = None
        self.xtst = None
        self.display = None
        if self.xdotool is not None:
            return
        self.x11 = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
        self.xtst = ctypes.CDLL(ctypes.util.find_library("Xtst") or "libXtst.so.6")
        self.x11.XOpenDisplay.restype = ctypes.c_void_p
        self.x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        self.x11.XFlush.argtypes = [ctypes.c_void_p]
        self.x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
        self.xtst.XTestFakeMotionEvent.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_int,
            ctypes.c_ulong,
        ]
        self.xtst.XTestFakeButtonEvent.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint,
            ctypes.c_int,
            ctypes.c_ulong,
        ]

    def connect(self):
        if self.xdotool is not None or self.display not in (None, 0):
            return
        self.display = self.x11.XOpenDisplay(None)
        if not self.display:
            raise RuntimeError("cannot open the X11 display for input injection")

    def click(self, x, y, display=None):
        if self.xdotool is not None:
            env = os.environ.copy()
            if display:
                env["DISPLAY"] = display
            subprocess.run(
                [self.xdotool, "mousemove", str(x), str(y), "click", "1"],
                check=True,
                timeout=5,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                env=env,
            )
            return
        self.connect()
        self.xtst.XTestFakeMotionEvent(self.display, -1, x, y, 0)
        self.xtst.XTestFakeButtonEvent(self.display, 1, 1, 0)
        self.xtst.XTestFakeButtonEvent(self.display, 1, 0, 0)
        self.x11.XFlush(self.display)

    def close(self):
        if self.display:
            self.x11.XCloseDisplay(self.display)
            self.display = None


def find_shell_binary():
    configured = os.environ.get("AMELIA_SHELL_BIN")
    if configured:
        path = pathlib.Path(configured)
        if path.is_file() and os.access(path, os.X_OK):
            return path
        return None
    for candidate in SHELL_CANDIDATES:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    return None


def input_prerequisite():
    if shutil.which("xdotool") is not None:
        return None
    x11 = ctypes.util.find_library("X11")
    xtst = ctypes.util.find_library("Xtst")
    if x11 is None or xtst is None:
        return "libX11 and libXtst or xdotool are required for consent clicks"
    return None


class ScreenshotTest(unittest.TestCase):
    _prerequisites = None
    _prerequisite_error = None
    _build_temp = None
    _portal_binary = None

    @classmethod
    def setUpClass(cls):
        missing = []
        friend = find_shell_binary()
        if friend is None:
            missing.append(
                "built amelia-shell binary (set AMELIA_SHELL_BIN or build "
                "out/Amelia/amelia-shell)"
            )
        try:
            cls._build_temp, cls._portal_binary = build_portal_daemon()
        except Exception as error:
            missing.append(str(error))
        xvfb = shutil.which("Xvfb")
        if xvfb is None:
            missing.append("Xvfb is required for an isolated display")
        if shutil.which("dbus-daemon") is None:
            missing.append("dbus-daemon is required for a private message bus")
        try:
            import dbus
            import dbus.mainloop.glib
            from gi.repository import GLib
        except Exception as error:
            missing.append(f"dbus-python and PyGObject GLib: {error}")
        input_error = input_prerequisite()
        if input_error:
            missing.append(input_error)
        if missing:
            if cls._build_temp:
                shutil.rmtree(cls._build_temp, ignore_errors=True)
                cls._build_temp = None
            cls._prerequisite_error = "; ".join(missing)
        cls._prerequisites = {
            "shell": friend,
            "xvfb": xvfb,
        }

    @classmethod
    def tearDownClass(cls):
        if cls._build_temp:
            shutil.rmtree(cls._build_temp, ignore_errors=True)

    def setUp(self):
        if self._prerequisite_error:
            self.fail(
                "missing prerequisite for real screenshot verification: "
                + self._prerequisite_error
            )
        import dbus
        import dbus.bus
        import dbus.mainloop.glib
        from gi.repository import GLib

        self.dbus = dbus
        self.GLib = GLib
        self.dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
        self.temp = short_temp_dir("amelia-screenshot-test-")
        self.base = pathlib.Path(self.temp)
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.session_dir = self.base / "session"
        self.session_dir.mkdir(mode=0o700)
        self.runtime_dir = self.base / "run"
        self.runtime_dir.mkdir(mode=0o700)
        self.home_dir = self.base / "home"
        self.home_dir.mkdir(mode=0o700)
        config_dir = self.home_dir / ".config" / "amelia-shell"
        config_dir.mkdir(parents=True, mode=0o700)
        self.fixture_path = self.base / "fixture.png"
        write_quadrant_fixture(self.fixture_path)
        (config_dir / "wallpaper.conf").write_text(
            f"path={self.fixture_path}\nlayout=stretch\n"
        )
        self.display = None
        self.xvfb = None
        self.bus_process = None
        self.portal = None
        self.shell = None
        self.bus = None
        self.bus_address = None
        self.clicker = X11Clicker()
        self.addCleanup(self.clicker.close)
        self.shell_log_path = self.base / "shell.log"
        self.portal_log_path = self.base / "portal.log"
        self.bus_log_path = self.base / "dbus.log"

    def terminate(self, process):
        if process is None or process.poll() is not None:
            return
        process.send_signal(signal.SIGTERM)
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

    def pick_display(self):
        for number in range(90, 130):
            if not pathlib.Path(f"/tmp/.X11-unix/X{number}").exists():
                return number, f":{number}"
        self.fail("no free X display number is available for Xvfb")

    def start_xvfb(self):
        number, name = self.pick_display()
        control = self.base / f"xvfb-{number}.log"
        handle = open(control, "wb")
        try:
            self.xvfb = subprocess.Popen(
                [self._prerequisites["xvfb"], name, "-screen", "0",
                 f"{WIDTH}x{HEIGHT}x24", "-nolisten", "tcp", "-noreset"],
                stdout=subprocess.DEVNULL,
                stderr=handle,
                start_new_session=True,
            )
        finally:
            handle.close()
        self.addCleanup(self.terminate, self.xvfb)
        socket_path = pathlib.Path(f"/tmp/.X11-unix/X{number}")
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            if self.xvfb.poll() is not None:
                self.fail(
                    "Xvfb exited during startup:\n"
                    + control.read_text(errors="replace")[-2000:]
                )
            if socket_path.exists():
                self.display = name
                return
            time.sleep(0.03)
        self.fail("Xvfb did not create its display socket")

    def start_bus(self):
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
        handle = open(self.bus_log_path, "wb")
        try:
            self.bus_process = subprocess.Popen(
                [shutil.which("dbus-daemon"), "--config-file", str(config_path),
                 "--nofork"],
                stdout=subprocess.DEVNULL,
                stderr=handle,
                start_new_session=True,
            )
        finally:
            handle.close()
        self.addCleanup(self.terminate, self.bus_process)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if self.bus_process.poll() is not None:
                self.fail(
                    "private dbus-daemon exited during startup:\n"
                    + self.bus_log_path.read_text(errors="replace")
                )
            if bus_path.exists():
                self.bus_address = f"unix:path={bus_path}"
                return
            time.sleep(0.02)
        self.fail("private dbus-daemon did not create its socket")

    def start_portal(self):
        env = os.environ.copy()
        env.pop("AMELIA_PORTAL_CAPTURE_SOCKET", None)
        env["DBUS_SESSION_BUS_ADDRESS"] = self.bus_address
        env["AMELIA_SESSION_DIR"] = str(self.session_dir)
        env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        env["HOME"] = str(self.home_dir)
        env["AMELIA_PORTAL_REQUEST_TIMEOUT_MS"] = "20000"
        handle = open(self.portal_log_path, "wb")
        try:
            self.portal = subprocess.Popen(
                [str(self._portal_binary)],
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=handle,
                start_new_session=True,
            )
        finally:
            handle.close()
        self.addCleanup(self.terminate, self.portal)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if self.portal.poll() is not None:
                self.fail(
                    "portal daemon exited during startup:\n" + self.portal_log()
                )
            if "serving" in self.portal_log():
                return
            time.sleep(0.02)
        self.fail("portal daemon did not report that it is serving")

    def start_shell(self):
        env = os.environ.copy()
        env.pop("AMELIA_PORTAL_CAPTURE_SOCKET", None)
        env["DISPLAY"] = self.display
        env["DBUS_SESSION_BUS_ADDRESS"] = self.bus_address
        env["AMELIA_SESSION_DIR"] = str(self.session_dir)
        env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        env["HOME"] = str(self.home_dir)
        env["XDG_CONFIG_HOME"] = str(self.home_dir / ".config")
        env["AMELIA_PORTAL_REQUEST_TIMEOUT_MS"] = "20000"
        handle = open(self.shell_log_path, "wb")
        try:
            self.shell = subprocess.Popen(
                [
                    str(self._prerequisites["shell"]),
                    "--ozone-platform=x11",
                    f"--ash-host-window-bounds={WIDTH}x{HEIGHT}",
                    "--amelia-fake-dbus",
                ],
                env=env,
                stdout=handle,
                stderr=subprocess.STDOUT,
                start_new_session=True,
            )
        finally:
            handle.close()
        self.addCleanup(self.terminate, self.shell)

    def portal_log(self):
        try:
            return self.portal_log_path.read_text(errors="replace")
        except OSError:
            return ""

    def shell_log(self):
        try:
            return self.shell_log_path.read_text(errors="replace")
        except OSError:
            return ""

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

    def test_pixels_match_fixture(self):
        self.start_xvfb()
        self.start_bus()
        self.start_portal()
        self.start_shell()
        socket_path = self.session_dir / "capture.sock"
        deadline = time.monotonic() + 25
        while time.monotonic() < deadline:
            self.pump()
            if self.shell.poll() is not None:
                self.fail(
                    "amelia-shell exited during startup:\n"
                    + self.shell_log()[-3000:]
                )
            if socket_path.exists():
                mode = socket_path.stat().st_mode & 0o777
                self.assertEqual(mode, 0o600, "capture socket permissions")
                break
            time.sleep(0.05)
        else:
            self.fail(
                "amelia-shell did not create the session capture socket:\n"
                + self.shell_log()[-3000:]
            )
        time.sleep(2.0)

        self.bus = self.dbus.bus.BusConnection(
            self.bus_address, mainloop=self.dbus.mainloop.glib.DBusGMainLoop()
        )
        self.addCleanup(self.close_connection, self.bus)
        self.wait_until(
            lambda: self.bus.name_has_owner(BUS_NAME),
            5,
            "portal daemon did not acquire its bus name:\n" + self.portal_log(),
        )
        handle = "/org/freedesktop/portal/desktop/request/test/pixels_1"
        state = {"done": False, "replies": 0, "errors": 0}
        proxy = self.bus.get_object(BUS_NAME, PORTAL_PATH, introspect=False)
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
            "org.freedesktop.ScreenshotTest",
            "",
            self.dbus.Dictionary({}, signature="sv"),
            reply_handler=on_reply,
            error_handler=on_error,
            timeout=30,
        )
        self.wait_until(
            lambda: "Amelia capture consent requested." in self.shell_log(),
            15,
            "shell did not surface the capture consent dialog:\n"
            + self.shell_log()[-3000:],
        )
        self.pump()
        clicked = set()
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline and not state["done"]:
            if self.shell.poll() is not None:
                self.fail(
                    "amelia-shell exited while awaiting consent:\n"
                    + self.shell_log()[-3000:]
                )
            if self.portal.poll() is not None:
                self.fail(
                    "portal daemon exited while awaiting consent:\n"
                    + self.portal_log()
                )
            for y in range(286, 456, 6):
                for x in (818, 830, 804):
                    if (x, y) in clicked:
                        continue
                    clicked.add((x, y))
                    try:
                        self.clicker.click(x, y, self.display)
                    except Exception as error:
                        self.fail(f"could not click the consent Allow button: {error}")
                    end = time.monotonic() + 0.12
                    while time.monotonic() < end:
                        self.pump()
                        if state["done"]:
                            break
                        time.sleep(0.01)
                    if state["done"]:
                        break
                if state["done"]:
                    break
        self.assertTrue(
            state["done"],
            "screenshot request did not complete after consent clicks:\n"
            + self.shell_log()[-3000:],
        )
        self.assertEqual(state["errors"], 0, f"request failed: {state.get('error')}")
        self.assertEqual(state["replies"], 1)
        response, results = state["args"]
        self.assertEqual(
            int(response),
            0,
            "screenshot was not successful; logs:\n"
            + self.shell_log()[-3000:]
            + "\n"
            + self.portal_log(),
        )
        self.assertIn("uri", results, "successful screenshot returned no uri")
        uri = str(results["uri"])
        self.assertTrue(uri.startswith("file://"), uri)
        output = pathlib.Path(urllib.parse.unquote(uri[len("file://") :]))
        self.assertTrue(output.is_file(), f"missing screenshot file {output}")
        self.assertEqual(output.parent, self.session_dir / "screenshots")
        self.assertTrue(output.name.startswith("amelia-screenshot-"), output.name)
        self.assertEqual(output.stat().st_mode & 0o777, 0o600)
        size = output.stat().st_size
        self.assertGreater(size, 1024)
        width, height, channels, pixels = decode_png(output.read_bytes())
        self.assertEqual((width, height), (WIDTH, HEIGHT))
        self.assertGreater(len(set(pixels)), 1, "captured image is uniform")
        for x, y, expected in SAMPLES:
            actual = sample_rgb(width, height, channels, pixels, x, y)
            self.assertTrue(
                all(
                    abs(a - b) <= COLOR_TOLERANCE
                    for a, b in zip(actual, expected)
                ),
                f"pixel at ({x}, {y}) was {actual}, expected {expected}",
            )
        self.assertIsNone(self.portal.poll(), self.portal_log())
        self.assertIsNone(self.shell.poll(), self.shell_log()[-3000:])


if __name__ == "__main__":
    unittest.main()
