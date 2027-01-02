import os
import pathlib
import shutil
import subprocess
import sys
import time
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PORTAL_DIR = ROOT / "third_party" / "xdg-desktop-portal-ash"
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from test_screencast import (
    CapturePeer,
    PrerequisiteError,
    build_portal_daemon,
    close_connection,
    pump_main_context,
    pw_dump_objects,
    require_tool,
    short_temp_dir,
    terminate_process,
    wait_until_condition,
)

FRONTEND_CANDIDATES = (
    "/usr/libexec/xdg-desktop-portal",
    "/usr/lib/xdg-desktop-portal",
)
PORTAL_SERVICE = "org.freedesktop.portal.Desktop"
PORTAL_PATH = "/org/freedesktop/portal/desktop"
REQUEST_PREFIX = "/org/freedesktop/portal/desktop/request"
SCREENCAST_FRONTEND = "org.freedesktop.portal.ScreenCast"
FILECHOOSER_FRONTEND = "org.freedesktop.portal.FileChooser"
REQUEST_FRONTEND = "org.freedesktop.portal.Request"
GTK_NAME = "org.freedesktop.impl.portal.desktop.gtk"
ASH_NAME = "org.freedesktop.impl.portal.desktop.ash"
GTK_PORTAL_DESCRIPTOR = (
    "[portal]\n"
    f"DBusName={GTK_NAME}\n"
    "Interfaces=org.freedesktop.impl.portal.FileChooser;"
    "org.freedesktop.impl.portal.AppChooser;"
    "org.freedesktop.impl.portal.Settings;\n"
    "UseIn=gnome\n"
)


def find_frontend():
    for candidate in FRONTEND_CANDIDATES:
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    found = shutil.which("xdg-desktop-portal")
    if found:
        return found
    raise PrerequisiteError("xdg-desktop-portal frontend binary is unavailable")


class PortalRoutingTest(unittest.TestCase):
    _build_error = None
    _build_temp = None
    _portal_binary = None
    _frontend_binary = None

    @classmethod
    def setUpClass(cls):
        try:
            cls._build_temp, cls._portal_binary = build_portal_daemon()
            cls._frontend_binary = find_frontend()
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
            import dbus.service
            from gi.repository import GLib
        except Exception as error:
            self.fail(
                "missing prerequisite: dbus-python and PyGObject GLib are "
                f"required for the routing tests: {error}"
            )
        self.dbus = dbus
        self.GLib = GLib
        dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
        try:
            self.dbus_daemon = require_tool("dbus-daemon")
            self.pipewire_binary = require_tool("pipewire")
            require_tool("pw-dump")
        except PrerequisiteError as error:
            self.fail("missing prerequisite: " + str(error))
        config = pathlib.Path("/usr/share/pipewire/pipewire.conf")
        if not config.is_file():
            self.fail(
                "missing prerequisite: /usr/share/pipewire/pipewire.conf is unavailable"
            )
        self.temp = short_temp_dir("amelia-routing-test-")
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.base = pathlib.Path(self.temp)
        self.session_dir = self.base / "session"
        self.session_dir.mkdir(mode=0o700)
        self.runtime_dir = self.base / "run"
        self.runtime_dir.mkdir(mode=0o700)
        self.home_dir = self.base / "home"
        self.home_dir.mkdir(mode=0o700)
        self.config_home = self.base / "config"
        self.config_home.mkdir(mode=0o700)
        self.config_dirs = self.base / "configdirs"
        self.config_dirs.mkdir(mode=0o700)
        self.data_dir = self.base / "data"
        self.portals_dir = self.data_dir / "xdg-desktop-portal" / "portals"
        self.portals_dir.mkdir(parents=True, mode=0o700)
        self.service_dir = self.base / "services"
        self.service_dir.mkdir(mode=0o700)
        self.env = os.environ.copy()
        self.env.pop("AMELIA_PORTAL_CAPTURE_SOCKET", None)
        self.env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        self.env["PIPEWIRE_RUNTIME_DIR"] = str(self.runtime_dir)
        self.env["HOME"] = str(self.home_dir)
        self.env["AMELIA_SESSION_DIR"] = str(self.session_dir)
        self.env["AMELIA_PORTAL_REQUEST_TIMEOUT_MS"] = "5000"
        self.bus_address = None
        self.ash_process = None
        self.ash_log_path = self.base / "ash.log"
        self.frontend_process = None
        self.frontend_log_path = self.base / "frontend.log"
        self.gtk_calls = []
        self.gtk_name = None
        self.gtk_object = None
        self.gtk_connection = None
        self.app_connection = None
        self.responses = {}
        self.peer = None
        self.start_private_bus()

    def terminate(self, process):
        terminate_process(process)

    def pump(self, seconds=0.05):
        pump_main_context(self.GLib.MainContext.default(), seconds)

    def wait_until(self, condition, timeout, message):
        wait_until_condition(
            self,
            self.GLib.MainContext.default(),
            condition,
            timeout,
            message,
        )

    def start_private_bus(self):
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
            f"  <servicedir>{self.service_dir}</servicedir>\n"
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
        while time.monotonic() < deadline and not bus_path.exists():
            if bus_process.poll() is not None:
                self.fail(
                    "private dbus-daemon exited during startup:\n"
                    + bus_log_path.read_text(errors="replace")
                )
            time.sleep(0.02)
        if not bus_path.exists():
            self.fail("private dbus-daemon did not create its socket")
        self.bus_address = f"unix:path={bus_path}"
        self.env["DBUS_SESSION_BUS_ADDRESS"] = self.bus_address

    def start_pipewire(self):
        pipewire_log_path = self.base / "pipewire.log"
        pipewire_log = open(pipewire_log_path, "wb")
        try:
            pipewire = subprocess.Popen(
                [self.pipewire_binary, "-c", "/usr/share/pipewire/pipewire.conf"],
                env=self.env,
                stdout=subprocess.DEVNULL,
                stderr=pipewire_log,
                start_new_session=True,
            )
        finally:
            pipewire_log.close()
        self.addCleanup(self.terminate, pipewire)
        socket_path = self.runtime_dir / "pipewire-0"
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline and not socket_path.exists():
            if pipewire.poll() is not None:
                self.fail(
                    "private PipeWire exited during startup:\n"
                    + pipewire_log_path.read_text(errors="replace")
                )
            time.sleep(0.02)
        if not socket_path.exists():
            self.fail(
                "private PipeWire did not create its socket:\n"
                + pipewire_log_path.read_text(errors="replace")
            )
        self.wait_until(
            lambda: self.pw_dump(require_success=False) is not None,
            5,
            "private PipeWire did not answer pw-dump:\n"
            + pipewire_log_path.read_text(errors="replace"),
        )

    def start_capture_peer(self):
        self.peer = CapturePeer(self.session_dir / "capture.sock")
        self.addCleanup(self.peer.stop)
        if self.peer.failure:
            self.fail(f"capture peer failed: {self.peer.failure}")

    def start_ash_backend(self):
        log = open(self.ash_log_path, "wb")
        try:
            self.ash_process = subprocess.Popen(
                [str(self._portal_binary)],
                env=self.env,
                stdout=subprocess.DEVNULL,
                stderr=log,
                start_new_session=True,
            )
        finally:
            log.close()
        self.addCleanup(self.terminate, self.ash_process)
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if self.ash_process.poll() is not None:
                self.fail(
                    "Ash portal daemon exited during startup:\n"
                    + self.ash_log_path.read_text(errors="replace")
                )
            if "serving" in self.ash_log():
                break
            time.sleep(0.02)
        if "serving" not in self.ash_log():
            self.fail("Ash portal daemon did not report that it is serving")
        connection = self.new_connection()
        self.wait_until(
            lambda: connection.name_has_owner(ASH_NAME),
            5,
            "Ash portal daemon did not acquire its bus name",
        )

    def ash_log(self):
        try:
            return self.ash_log_path.read_text(errors="replace")
        except OSError:
            return ""

    def frontend_log(self):
        try:
            return self.frontend_log_path.read_text(errors="replace")
        except OSError:
            return ""

    def new_connection(self):
        connection = self.dbus.bus.BusConnection(
            self.bus_address,
            mainloop=self.dbus.mainloop.glib.DBusGMainLoop(),
        )
        self.addCleanup(self.close_connection, connection)
        return connection

    def close_connection(self, connection):
        close_connection(connection)

    def install_portal_config(self):
        shutil.copy2(PORTAL_DIR / "ash.portal", self.portals_dir / "ash.portal")
        (self.portals_dir / "gtk.portal").write_text(GTK_PORTAL_DESCRIPTOR)
        config = PORTAL_DIR / "ash-portals.conf"
        data_config_dir = self.data_dir / "xdg-desktop-portal"
        shutil.copy2(config, data_config_dir / "ash-portals.conf")

    def start_frontend(self):
        self.install_portal_config()
        frontend_env = self.env.copy()
        frontend_env.update(
            {
                "XDG_CURRENT_DESKTOP": "Ash",
                "XDG_CONFIG_HOME": str(self.config_home),
                "XDG_CONFIG_DIRS": str(self.config_dirs),
                "XDG_DATA_DIRS": f"{self.data_dir}:/usr/share",
                "XDG_DESKTOP_PORTAL_DIR": str(self.portals_dir),
            }
        )
        log = open(self.frontend_log_path, "wb")
        try:
            self.frontend_process = subprocess.Popen(
                [self._frontend_binary, "-v"],
                env=frontend_env,
                stdout=subprocess.DEVNULL,
                stderr=log,
                start_new_session=True,
            )
        finally:
            log.close()
        self.addCleanup(self.terminate, self.frontend_process)
        connection = self.new_connection()
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if self.frontend_process.poll() is not None:
                self.fail(
                    "xdg-desktop-portal frontend exited during startup:\n"
                    + self.frontend_log()
                )
            if connection.name_has_owner(PORTAL_SERVICE):
                return connection
            self.pump()
            time.sleep(0.02)
        self.fail(
            "xdg-desktop-portal frontend did not acquire its bus name:\n"
            + self.frontend_log()
        )

    def start_fake_gtk_backend(self):
        dbus = self.dbus
        self.gtk_connection = self.new_connection()
        calls = self.gtk_calls
        connection = self.gtk_connection
        self.gtk_name = dbus.service.BusName(GTK_NAME, connection)

        class FakeGtkBackend(dbus.service.Object):
            @dbus.service.method(
                dbus.PROPERTIES_IFACE,
                in_signature="ss",
                out_signature="v",
            )
            def Get(self, interface, prop):
                if prop == "version":
                    return dbus.UInt32(3)
                raise dbus.exceptions.DBusException(
                    f"No such property {prop}",
                    name="org.freedesktop.DBus.Error.UnknownProperty",
                )

            @dbus.service.method(
                dbus.PROPERTIES_IFACE,
                in_signature="s",
                out_signature="a{sv}",
            )
            def GetAll(self, interface):
                return dbus.Dictionary({"version": dbus.UInt32(3)}, signature="sv")

            @dbus.service.method(
                "org.freedesktop.impl.portal.FileChooser",
                in_signature="osssa{sv}",
                out_signature="ua{sv}",
            )
            def OpenFile(self, handle, app_id, parent_window, title, options):
                calls.append(
                    {
                        "handle": str(handle),
                        "app_id": str(app_id),
                        "parent_window": str(parent_window),
                        "title": str(title),
                        "options": {str(k): v for k, v in options.items()},
                    }
                )
                return dbus.UInt32(0), dbus.Dictionary(
                    {
                        "uris": dbus.Array(
                            ["file:///tmp/amelia-routing-open.txt"], signature="s"
                        )
                    },
                    signature="sv",
                )

            @dbus.service.method(
                "org.freedesktop.impl.portal.Settings",
                in_signature="ss",
                out_signature="v",
            )
            def Read(self, namespace, key):
                if (
                    str(namespace) == "org.gnome.desktop.interface"
                    and str(key) == "font-name"
                ):
                    return dbus.String("Roboto 10")
                raise dbus.exceptions.DBusException(
                    "Not found", name="org.freedesktop.portal.Error.NotFound"
                )

            @dbus.service.method(
                "org.freedesktop.impl.portal.Settings",
                in_signature="ss",
                out_signature="v",
            )
            def ReadOne(self, namespace, key):
                return self.Read(namespace, key)

            @dbus.service.method(
                "org.freedesktop.impl.portal.Settings",
                in_signature="as",
                out_signature="a{sa{sv}}",
            )
            def ReadAll(self, namespaces):
                return dbus.Dictionary(
                    {
                        "org.gnome.desktop.interface": dbus.Dictionary(
                            {"font-name": dbus.String("Roboto 10")},
                            signature="sv",
                        )
                    },
                    signature="sa{sv}",
                )

        self.gtk_object = FakeGtkBackend(connection, PORTAL_PATH)
        self.addCleanup(self.release_gtk_name)
        self.wait_until(
            lambda: connection.name_has_owner(GTK_NAME),
            5,
            "fake GTK backend did not acquire its bus name",
        )

    def release_gtk_name(self):
        self.gtk_name = None
        self.gtk_object = None

    def request_path(self, connection, token):
        sender = connection.get_unique_name().lstrip(":").replace(".", "_")
        return f"{REQUEST_PREFIX}/{sender}/{token}"

    def subscribe_response(self, connection, path):
        responses = {}

        def handler(response, results):
            responses["result"] = (int(response), results)

        connection.add_signal_receiver(
            handler,
            signal_name="Response",
            dbus_interface=REQUEST_FRONTEND,
            path=path,
        )
        return responses

    def call_portal(self, connection, interface, method, *args, path=PORTAL_PATH):
        state = {"done": False}
        proxy = connection.get_object(PORTAL_SERVICE, path, introspect=False)
        proxy_interface = self.dbus.Interface(proxy, interface)

        def on_reply(*reply_args):
            state["args"] = reply_args
            state["done"] = True

        def on_error(error):
            state["error"] = error
            state["done"] = True

        getattr(proxy_interface, method)(
            *args,
            reply_handler=on_reply,
            error_handler=on_error,
            timeout=15,
        )
        return state

    def await_reply(self, state, timeout, message):
        self.wait_until(lambda: state["done"], timeout, message)
        if "error" in state:
            self.fail(f"{message}: {state['error']}")
        return state["args"]

    def await_response(self, responses, timeout, message):
        self.wait_until(
            lambda: "result" in responses,
            timeout,
            message + "\nfrontend log:\n" + self.frontend_log()[-3000:],
        )
        return responses["result"]

    def pw_dump(self, require_success=True):
        return pw_dump_objects(self.env, self.fail, require_success)

    def test_file_chooser_uses_gtk(self):
        self.start_capture_peer()
        self.start_pipewire()
        self.start_ash_backend()
        self.start_fake_gtk_backend()
        connection = self.start_frontend()
        path = self.request_path(connection, "open")
        responses = self.subscribe_response(connection, path)
        state = self.call_portal(
            connection,
            FILECHOOSER_FRONTEND,
            "OpenFile",
            "",
            "Open",
            self.dbus.Dictionary({"handle_token": "open"}, signature="sv"),
        )
        reply = self.await_reply(state, 10, "OpenFile did not reply")
        self.assertEqual(str(reply[0]), path)
        response, results = self.await_response(
            responses, 10, "FileChooser request did not complete"
        )
        self.assertEqual(
            response, 0, f"{results}\nfrontend log:\n{self.frontend_log()[-3000:]}"
        )
        self.assertEqual(len(self.gtk_calls), 1, self.gtk_calls)
        call = self.gtk_calls[0]
        self.assertEqual(call["handle"], path)
        self.assertEqual(call["title"], "Open")
        self.assertIsInstance(call["app_id"], str)

    def test_screen_cast_uses_verified_ash(self):
        self.start_capture_peer()
        self.start_pipewire()
        self.start_ash_backend()
        self.start_fake_gtk_backend()
        connection = self.start_frontend()
        create_path = self.request_path(connection, "create")
        create_responses = self.subscribe_response(connection, create_path)
        create_state = self.call_portal(
            connection,
            SCREENCAST_FRONTEND,
            "CreateSession",
            self.dbus.Dictionary(
                {"handle_token": "create", "session_handle_token": "sess"},
                signature="sv",
            ),
        )
        create_reply = self.await_reply(
            create_state, 10, "CreateSession did not reply"
        )
        self.assertEqual(str(create_reply[0]), create_path)
        response, results = self.await_response(
            create_responses, 10, "CreateSession did not complete"
        )
        self.assertEqual(response, 0, results)
        session_handle = self.dbus.ObjectPath(str(results["session_handle"]))

        select_path = self.request_path(connection, "select")
        select_responses = self.subscribe_response(connection, select_path)
        select_state = self.call_portal(
            connection,
            SCREENCAST_FRONTEND,
            "SelectSources",
            session_handle,
            self.dbus.Dictionary(
                {
                    "handle_token": "select",
                    "types": self.dbus.UInt32(1),
                    "cursor_mode": self.dbus.UInt32(1),
                },
                signature="sv",
            ),
        )
        select_reply = self.await_reply(
            select_state, 10, "SelectSources did not reply"
        )
        self.assertEqual(str(select_reply[0]), select_path)
        response, results = self.await_response(
            select_responses, 10, "SelectSources did not complete"
        )
        self.assertEqual(response, 0, results)

        start_path = self.request_path(connection, "start")
        start_responses = self.subscribe_response(connection, start_path)
        start_state = self.call_portal(
            connection,
            SCREENCAST_FRONTEND,
            "Start",
            session_handle,
            "",
            self.dbus.Dictionary({"handle_token": "start"}, signature="sv"),
        )
        start_reply = self.await_reply(
            start_state, 10, "Start did not reply"
        )
        self.assertEqual(str(start_reply[0]), start_path)
        self.wait_until(
            lambda: self.peer.connection(0) is not None
            and self.peer.connection(0).request_received.is_set(),
            10,
            "Ash screencast session did not reach the capture peer",
        )
        self.peer.connection(0).send_frame(64, 48, (0, 0, 255))
        response, results = self.await_response(
            start_responses, 15, "Start did not complete"
        )
        self.assertEqual(response, 0, results)
        self.assertIn("streams", results)
        streams = results["streams"]
        self.assertEqual(len(streams), 1, streams)
        node_id = int(streams[0][0])
        self.assertGreater(node_id, 0)
        self.assertGreater(int(streams[0][1]["pipewire-serial"]), 0)
        nodes = [
            item
            for item in self.pw_dump()
            if item.get("type") == "PipeWire:Interface:Node"
            and int(item.get("id", -1)) == node_id
        ]
        self.assertEqual(len(nodes), 1, f"node {node_id} is not in private PipeWire")
        props = (nodes[0].get("info") or {}).get("props") or {}
        self.assertTrue(
            str(props.get("node.name", "")).startswith("amelia-screencast-"),
            props,
        )
        self.assertEqual(self.gtk_calls, [])

    def test_missing_backend_returns_error(self):
        self.start_capture_peer()
        self.start_pipewire()
        self.start_fake_gtk_backend()
        connection = self.start_frontend()
        path = self.request_path(connection, "open")
        responses = self.subscribe_response(connection, path)
        state = self.call_portal(
            connection,
            FILECHOOSER_FRONTEND,
            "OpenFile",
            "",
            "Open",
            self.dbus.Dictionary({"handle_token": "open"}, signature="sv"),
        )
        reply = self.await_reply(state, 10, "OpenFile did not reply")
        self.assertEqual(str(reply[0]), path)
        response, results = self.await_response(
            responses, 10, "FileChooser request did not complete"
        )
        self.assertEqual(response, 0, results)
        self.assertEqual(len(self.gtk_calls), 1, self.gtk_calls)

        create_path = self.request_path(connection, "create_missing")
        create_responses = self.subscribe_response(connection, create_path)
        create_state = self.call_portal(
            connection,
            SCREENCAST_FRONTEND,
            "CreateSession",
            self.dbus.Dictionary(
                {
                    "handle_token": "create_missing",
                    "session_handle_token": "missing",
                },
                signature="sv",
            ),
        )
        self.wait_until(
            lambda: "error" in create_state or "result" in create_responses,
            10,
            "missing backend call neither failed nor completed:\n"
            + self.frontend_log()[-3000:],
        )
        if "result" in create_responses:
            response, results = create_responses["result"]
            self.assertNotEqual(response, 0, results)
        else:
            self.assertIn("error", create_state, create_state)
        self.assertEqual(self.gtk_calls[0]["title"], "Open")

    def start_mock_portal_bridge(self):
        dbus = self.dbus
        conn = self.new_connection()
        state = {"pick_calls": [], "wallpaper_calls": [], "cancelled": []}
        bus_name = dbus.service.BusName("org.amelia.Shell.PortalBridge", conn)

        class MockBridge(dbus.service.Object):
            @dbus.service.method("org.amelia.Shell.PortalBridge", in_signature="", out_signature="udddu")
            def GetAppearance(self):
                return (dbus.UInt32(1), dbus.Double(0.2), dbus.Double(0.4), dbus.Double(0.8), dbus.UInt32(1))

            @dbus.service.method("org.amelia.Shell.PortalBridge", in_signature="ss", out_signature="uddd")
            def PickColor(self, handle, app_id):
                state["pick_calls"].append((str(handle), str(app_id)))
                return (dbus.UInt32(0), dbus.Double(0.1), dbus.Double(0.5), dbus.Double(0.9))

            @dbus.service.method("org.amelia.Shell.PortalBridge", in_signature="ssssb", out_signature="u")
            def SetWallpaper(self, handle, app_id, uri, set_on, show_preview):
                state["wallpaper_calls"].append((str(handle), str(app_id), str(uri), str(set_on), bool(show_preview)))
                return dbus.UInt32(0)

            @dbus.service.method("org.amelia.Shell.PortalBridge", in_signature="s", out_signature="")
            def CancelRequest(self, handle):
                state["cancelled"].append(str(handle))

        state["name"] = bus_name
        state["obj"] = MockBridge(conn, "/org/amelia/Shell/PortalBridge")
        self.addCleanup(lambda: state.update({"obj": None, "name": None}))
        self.wait_until(lambda: conn.name_has_owner("org.amelia.Shell.PortalBridge"), 3, "mock bridge failed to register")
        return state

    def test_settings_chains_ash_and_gtk(self):
        self.start_ash_backend()
        self.start_fake_gtk_backend()
        connection = self.start_frontend()
        scheme_state = self.call_portal(
            connection,
            "org.freedesktop.portal.Settings",
            "Read",
            "org.freedesktop.appearance",
            "color-scheme",
        )
        scheme = self.await_reply(
            scheme_state, 5, "Settings.Read color-scheme did not reply"
        )[0]
        self.assertIn(int(scheme), (0, 1, 2))
        all_state = self.call_portal(
            connection,
            "org.freedesktop.portal.Settings",
            "ReadAll",
            self.dbus.Array(["org.freedesktop.*"], signature="s"),
        )
        all_vals = self.await_reply(
            all_state, 5, "Settings.ReadAll did not reply"
        )[0]
        self.assertIn("org.freedesktop.appearance", all_vals)
        font_state = self.call_portal(
            connection,
            "org.freedesktop.portal.Settings",
            "Read",
            "org.gnome.desktop.interface",
            "font-name",
        )
        font_name = self.await_reply(
            font_state, 5, "Settings.Read font-name did not reply"
        )[0]
        self.assertEqual(str(font_name), "Roboto 10")

    def test_wave1_portals_route_through_frontend(self):
        bridge = self.start_mock_portal_bridge()
        self.start_ash_backend()
        self.start_fake_gtk_backend()
        connection = self.start_frontend()

        pick_path = self.request_path(connection, "pick_route")
        pick_responses = self.subscribe_response(connection, pick_path)
        pick_state = self.call_portal(
            connection,
            "org.freedesktop.portal.Screenshot",
            "PickColor",
            "",
            self.dbus.Dictionary({"handle_token": "pick_route"}, signature="sv"),
        )
        pick_reply = self.await_reply(pick_state, 10, "PickColor did not reply")
        self.assertEqual(str(pick_reply[0]), pick_path)
        pick_code, pick_results = self.await_response(
            pick_responses, 10, "PickColor response missing from frontend"
        )
        self.assertEqual(pick_code, 0)
        self.assertEqual(len(pick_results["color"]), 3)
        self.assertTrue(bridge["pick_calls"])

        wp_file = self.home_dir / "wall.png"
        wp_file.write_bytes(b"\x89PNG\r\n\x1a\n")
        wp_path = self.request_path(connection, "wp_route")
        wp_responses = self.subscribe_response(connection, wp_path)
        wp_state = self.call_portal(
            connection,
            "org.freedesktop.portal.Wallpaper",
            "SetWallpaperURI",
            "",
            f"file://{wp_file}",
            self.dbus.Dictionary({"handle_token": "wp_route"}, signature="sv"),
        )
        wp_reply = self.await_reply(wp_state, 10, "SetWallpaperURI did not reply")
        self.assertEqual(str(wp_reply[0]), wp_path)
        wp_code, _ = self.await_response(
            wp_responses, 10, "SetWallpaperURI response missing from frontend"
        )
        self.assertEqual(wp_code, 0)
        self.assertTrue(bridge["wallpaper_calls"])

        inh_path = self.request_path(connection, "inh_route")
        inh_state = self.call_portal(
            connection,
            "org.freedesktop.portal.Inhibit",
            "Inhibit",
            "",
            self.dbus.UInt32(8),
            self.dbus.Dictionary({"handle_token": "inh_route", "reason": "test"}, signature="sv"),
        )
        inh_reply = self.await_reply(inh_state, 10, "Inhibit did not reply")
        self.assertEqual(str(inh_reply[0]), inh_path)


if __name__ == "__main__":
    unittest.main()
