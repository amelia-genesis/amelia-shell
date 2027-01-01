import json
import os
import pathlib
import shutil
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
import zlib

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
SCREENCAST_INTERFACE = "org.freedesktop.impl.portal.ScreenCast"
SESSION_INTERFACE = "org.freedesktop.impl.portal.Session"
REQUEST_INTERFACE = "org.freedesktop.impl.portal.Request"
PROPERTIES_INTERFACE = "org.freedesktop.DBus.Properties"
TIMEOUT_ENV = "AMELIA_PORTAL_REQUEST_TIMEOUT_MS"
APP_ID = "org.freedesktop.ScreencastTest"

CONSUMER_SOURCE = r'''
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/raw.h>
#include <spa/pod/builder.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct Data {
  struct pw_main_loop* loop = nullptr;
  struct pw_stream* stream = nullptr;
  struct pw_loop* pw_loop = nullptr;
  struct spa_source* timer = nullptr;
  uint32_t own_node = 0;
  uint32_t target = 0;
  const char* own_name = nullptr;
  bool linked = false;
  int link_attempts = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  int frames = 0;
};

static void try_link(Data* d) {
  if (d->linked || d->own_node == 0 || d->target == 0) return;
  char target[32];
  char own[32];
  std::snprintf(target, sizeof(target), "%u", d->target);
  std::snprintf(own, sizeof(own), "%u", d->own_node);
  pid_t pid = fork();
  if (pid == 0) {
    execlp("pw-link", "pw-link", target, own, (char*)nullptr);
    _exit(127);
  }
  if (pid < 0) return;
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  ++d->link_attempts;
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
    d->linked = true;
    std::fprintf(stderr, "link attempt %d succeeded\n", d->link_attempts);
    std::fprintf(stdout, "LINKED %u %u\n", d->target, d->own_node);
    std::fflush(stdout);
  } else {
    std::fprintf(stderr, "link attempt %d failed status=%d\n", d->link_attempts, status);
  }
}

static void on_timer(void* userdata, uint64_t expirations) {
  (void)expirations;
  try_link(static_cast<Data*>(userdata));
}

static void on_process(void* userdata) {
  Data* d = static_cast<Data*>(userdata);
  struct pw_buffer* buffer = pw_stream_dequeue_buffer(d->stream);
  if (buffer == nullptr) return;
  struct spa_buffer* spa_buffer = buffer->buffer;
  if (spa_buffer != nullptr && spa_buffer->datas != nullptr &&
      spa_buffer->datas[0].data != nullptr && spa_buffer->datas[0].chunk != nullptr) {
    uint8_t* base = static_cast<uint8_t*>(spa_buffer->datas[0].data);
    uint32_t offset = spa_buffer->datas[0].chunk->offset;
    uint32_t size = spa_buffer->datas[0].chunk->size;
    int32_t stride = spa_buffer->datas[0].chunk->stride;
    uint8_t* pixels = base + offset;
    uint8_t b0 = size > 0 ? pixels[0] : 0;
    uint8_t g0 = size > 1 ? pixels[1] : 0;
    uint8_t r0 = size > 2 ? pixels[2] : 0;
    uint8_t a0 = size > 3 ? pixels[3] : 0;
    uint64_t sum = 1469598103934665603ULL;
    for (uint32_t i = 0; i < size; ++i) {
      sum = (sum ^ pixels[i]) * 1099511628211ULL;
    }
    std::fprintf(stdout,
                 "FRAME %d %u %u %u %u %llu %u %u %u %d\n", d->frames, b0, g0,
                 r0, a0, static_cast<unsigned long long>(sum), size,
                 d->width, d->height, stride);
    std::fflush(stdout);
    ++d->frames;
  }
  pw_stream_queue_buffer(d->stream, buffer);
}

static void on_param_changed(void* userdata, uint32_t id,
                             const struct spa_pod* param) {
  Data* d = static_cast<Data*>(userdata);
  if (param == nullptr || id != SPA_PARAM_Format) return;
  struct spa_video_info info;
  if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0) return;
  if (info.media_type != SPA_MEDIA_TYPE_video ||
      info.media_subtype != SPA_MEDIA_SUBTYPE_raw) {
    return;
  }
  if (spa_format_video_raw_parse(param, &info.info.raw) < 0) return;
  d->width = info.info.raw.size.width;
  d->height = info.info.raw.size.height;
  std::fprintf(stdout, "PARAM %u %u\n", d->width, d->height);
  std::fflush(stdout);
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = on_param_changed,
    .process = on_process,
};

static void on_global(void* data, uint32_t id, uint32_t permissions,
                      const char* type, uint32_t version,
                      const struct spa_dict* props) {
  (void)permissions;
  (void)version;
  Data* d = static_cast<Data*>(data);
  if (type == nullptr) return;
  if (std::strcmp(type, "PipeWire:Interface:Link") == 0) {
    if (d->linked || d->own_node == 0 || props == nullptr) return;
    const char* output_node = spa_dict_lookup(props, "link.output.node");
    const char* input_node = spa_dict_lookup(props, "link.input.node");
    if (output_node == nullptr || input_node == nullptr) return;
    if (std::strtoul(output_node, nullptr, 10) == d->target &&
        std::strtoul(input_node, nullptr, 10) == d->own_node) {
      d->linked = true;
      std::fprintf(stdout, "LINKED %u %u\n", d->target, d->own_node);
      std::fflush(stdout);
    }
    return;
  }
  if (std::strcmp(type, "PipeWire:Interface:Node") != 0) return;
  if (d->own_name == nullptr) return;
  const char* node_name =
      props == nullptr ? nullptr : spa_dict_lookup(props, PW_KEY_NODE_NAME);
  if (node_name != nullptr && std::strcmp(node_name, d->own_name) == 0) {
    d->own_node = id;
    std::fprintf(stdout, "NODE %u\n", id);
    std::fflush(stdout);
    if (!d->linked && d->timer != nullptr) try_link(d);
  }
}

static const struct pw_registry_events registry_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = on_global,
};

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  Data d;
  d.target = static_cast<uint32_t>(std::strtoul(argv[1], nullptr, 10));
  d.own_name = argv[2];
  setvbuf(stdout, nullptr, _IOLBF, 0);
  pw_init(&argc, &argv);
  d.loop = pw_main_loop_new(nullptr);
  d.pw_loop = pw_main_loop_get_loop(d.loop);
  struct pw_context* context = pw_context_new(d.pw_loop, nullptr, 0);
  if (context == nullptr) return 3;
  struct pw_core* core = pw_context_connect(context, nullptr, 0);
  if (core == nullptr) return 4;
  struct pw_registry* registry =
      pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
  struct spa_hook registry_listener;
  pw_registry_add_listener(registry, &registry_listener, &registry_events, &d);
  struct pw_properties* props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
      PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_NODE_NAME, d.own_name, nullptr);
  d.stream = pw_stream_new(core, "amelia-test-consumer", props);
  if (d.stream == nullptr) return 5;
  struct spa_hook stream_listener;
  pw_stream_add_listener(d.stream, &stream_listener, &stream_events, &d);
  d.timer = pw_loop_add_timer(d.pw_loop, on_timer, &d);
  if (d.timer != nullptr) {
    struct timespec value = {0, 50000000};
    pw_loop_update_timer(d.pw_loop, d.timer, &value, &value, false);
  }
  uint8_t buffer[2048];
  struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
  struct spa_pod_frame frame;
  struct spa_pod_frame choice;
  struct spa_rectangle def = SPA_RECTANGLE(64, 48);
  struct spa_rectangle min_size = SPA_RECTANGLE(1, 1);
  struct spa_rectangle max_size = SPA_RECTANGLE(32768, 32768);
  struct spa_fraction rate = SPA_FRACTION(25, 1);
  struct spa_pod* params[1];
  spa_pod_builder_push_object(&builder, &frame, SPA_TYPE_OBJECT_Format,
                              SPA_PARAM_EnumFormat);
  spa_pod_builder_prop(&builder, SPA_FORMAT_mediaType, 0);
  spa_pod_builder_id(&builder, SPA_MEDIA_TYPE_video);
  spa_pod_builder_prop(&builder, SPA_FORMAT_mediaSubtype, 0);
  spa_pod_builder_id(&builder, SPA_MEDIA_SUBTYPE_raw);
  spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_format, 0);
  spa_pod_builder_id(&builder, SPA_VIDEO_FORMAT_BGRA);
  spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_size, 0);
  spa_pod_builder_push_choice(&builder, &choice, SPA_CHOICE_Range, 0);
  spa_pod_builder_rectangle(&builder, def.width, def.height);
  spa_pod_builder_rectangle(&builder, min_size.width, min_size.height);
  spa_pod_builder_rectangle(&builder, max_size.width, max_size.height);
  spa_pod_builder_pop(&builder, &choice);
  spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_framerate, 0);
  spa_pod_builder_fraction(&builder, rate.num, rate.denom);
  params[0] = static_cast<struct spa_pod*>(spa_pod_builder_pop(&builder, &frame));
  enum pw_stream_flags flags = static_cast<enum pw_stream_flags>(
      PW_STREAM_FLAG_MAP_BUFFERS);
  int result = pw_stream_connect(d.stream, PW_DIRECTION_INPUT, SPA_ID_INVALID,
                                 flags, (const struct spa_pod**)params, 1);
  std::fprintf(stderr, "consumer connect=%d target=%u\n", result, d.target);
  if (result < 0) return 6;
  pw_stream_set_active(d.stream, true);
  pw_main_loop_run(d.loop);
  return 0;
}
'''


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


def require_tool(name):
    path = shutil.which(name)
    if path is None:
        raise PrerequisiteError(f"{name} is unavailable")
    return path


def build_portal_daemon():
    temp = short_temp_dir("amelia-screencast-build-")
    try:
        source = pathlib.Path(temp) / "source"
        source.mkdir(mode=0o700)
        for name in PORTAL_SOURCES:
            origin = PORTAL_DIR / name
            if not origin.is_file():
                raise PrerequisiteError(f"portal source {origin} is missing")
            shutil.copy2(origin, source / name)
        make = require_tool("make")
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
            tail = output[-3000:] if output else "no build output"
            raise PrerequisiteError(
                "portal daemon build failed; libdbus-1, libpipewire-0.3 and "
                "libpng development packages and pkg-config are required:\n"
                + tail
            )
        return temp, binary
    except Exception:
        shutil.rmtree(temp, ignore_errors=True)
        raise


def build_consumer_helper():
    temp = short_temp_dir("amelia-screencast-consumer-")
    try:
        compiler = None
        for candidate in ("c++", "g++", "clang++"):
            found = shutil.which(candidate)
            if found is not None:
                compiler = found
                break
        if compiler is None:
            raise PrerequisiteError("a C++17 compiler is unavailable")
        pkgconfig = require_tool("pkg-config")
        try:
            flags = subprocess.check_output(
                [pkgconfig, "--cflags", "--libs", "libpipewire-0.3"],
                text=True,
                stderr=subprocess.PIPE,
                timeout=30,
            )
        except Exception as error:
            raise PrerequisiteError(
                f"libpipewire-0.3 pkg-config metadata is required: {error}"
            )
        source = pathlib.Path(temp) / "consumer.cpp"
        source.write_text(CONSUMER_SOURCE)
        binary = pathlib.Path(temp) / "consumer"
        result = subprocess.run(
            [compiler, "-std=c++17", "-O2", "-o", str(binary), str(source)]
            + flags.split(),
            capture_output=True,
            text=True,
            timeout=120,
        )
        if result.returncode != 0 or not binary.is_file():
            output = (result.stdout + result.stderr).strip()
            tail = output[-3000:] if output else "no compiler output"
            raise PrerequisiteError(
                "PipeWire consumer helper build failed:\n" + tail
            )
        return temp, binary
    except Exception:
        shutil.rmtree(temp, ignore_errors=True)
        raise


def png_bytes(width, height, rgb):
    r, g, b = rgb
    raw = bytearray()
    row = bytes((r, g, b, 255)) * width
    for _ in range(height):
        raw.append(0)
        raw.extend(row)

    def chunk(kind, payload):
        body = kind + payload
        return (
            struct.pack(">I", len(payload))
            + body
            + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
        )

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(bytes(raw), 6))
        + chunk(b"IEND", b"")
    )


def terminate_process(process):
    if process is None or process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=2)


def close_connection(connection):
    try:
        connection.close()
    except Exception:
        pass


def pump_main_context(context, seconds=0.05):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        while context.pending():
            context.iteration(False)
        time.sleep(0.005)


def wait_until_condition(test, context, condition, timeout, message):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        pump_main_context(context)
        if condition():
            return
        time.sleep(0.01)
    pump_main_context(context)
    if not condition():
        test.fail(message)


def pw_dump_objects(env, fail, require_success=True):
    result = subprocess.run(
        ["pw-dump"],
        env=env,
        capture_output=True,
        text=True,
        timeout=10,
    )
    if result.returncode != 0:
        if require_success:
            fail(f"pw-dump failed: {result.stderr}")
        return None
    try:
        return json.loads(result.stdout)
    except Exception as error:
        if require_success:
            fail(f"pw-dump returned invalid JSON: {error}")
        return None


class PeerConnection:
    def __init__(self, connection):
        self.connection = connection
        self.request_received = threading.Event()
        self.closed = threading.Event()
        self._send_lock = threading.Lock()
        self._buffer = b""
        self.request = b""

    def send_payload(self, payload, width, height):
        fd = os.memfd_create(
            "amelia-screencast-frame", os.MFD_CLOEXEC | os.MFD_ALLOW_SEALING
        )
        try:
            os.write(fd, payload)
            os.lseek(fd, 0, os.SEEK_SET)
            header = f"OK {width} {height} {len(payload)}\n".encode()
            with self._send_lock:
                self.connection.sendmsg(
                    [header],
                    [(socket.SOL_SOCKET, socket.SCM_RIGHTS, struct.pack("i", fd))],
                )
        finally:
            os.close(fd)

    def send_frame(self, width, height, rgb):
        r, g, b = rgb
        payload = bytes((b, g, r, 255)) * (width * height)
        self.send_payload(payload, width, height)

    def send_png(self, width, height, rgb):
        self.send_payload(png_bytes(width, height, rgb), width, height)

    def send_error(self, text):
        with self._send_lock:
            self.connection.sendall(text.encode())


class CapturePeer:
    def __init__(self, socket_path):
        self.path = pathlib.Path(socket_path)
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self.connections = []
        self.stream_requests = 0
        self.failure = None
        self._server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            self._server.bind(str(self.path))
            os.chmod(self.path, 0o600)
            self._server.listen(8)
            self._server.settimeout(0.05)
        except Exception:
            self._server.close()
            raise
        self._thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._thread.start()

    def _accept_loop(self):
        try:
            while not self._stop.is_set():
                try:
                    connection, _ = self._server.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                connection.settimeout(0.05)
                peer_connection = PeerConnection(connection)
                with self._lock:
                    self.connections.append(peer_connection)
                threading.Thread(
                    target=self._read_loop,
                    args=(peer_connection,),
                    daemon=True,
                ).start()
        except Exception as error:
            self.failure = repr(error)

    def _read_loop(self, peer_connection):
        connection = peer_connection.connection
        try:
            while not self._stop.is_set():
                try:
                    chunk = connection.recv(256)
                except socket.timeout:
                    continue
                except OSError:
                    break
                if not chunk:
                    break
                peer_connection._buffer += chunk
                if (
                    b"stream\n" in peer_connection._buffer
                    and not peer_connection.request_received.is_set()
                ):
                    peer_connection.request = peer_connection._buffer
                    with self._lock:
                        self.stream_requests += 1
                    peer_connection.request_received.set()
        finally:
            peer_connection.closed.set()
            try:
                connection.close()
            except OSError:
                pass

    def connection(self, index):
        with self._lock:
            if index >= len(self.connections):
                return None
            return self.connections[index]

    def connection_count(self):
        with self._lock:
            return len(self.connections)

    def stop(self):
        self._stop.set()
        try:
            self._server.close()
        except OSError:
            pass
        with self._lock:
            connections = list(self.connections)
        for peer_connection in connections:
            try:
                peer_connection.connection.close()
            except OSError:
                pass
        self._thread.join(timeout=2)
        try:
            if self.path.exists():
                self.path.unlink()
        except OSError:
            pass


class ConsumerProcess:
    def __init__(self, binary, node_id, name, env, log_path):
        self.lines = []
        self._lock = threading.Lock()
        self.log_path = log_path
        log = open(log_path, "wb")
        try:
            self.process = subprocess.Popen(
                [str(binary), str(node_id), name],
                env=env,
                stdout=subprocess.PIPE,
                stderr=log,
                text=True,
                bufsize=1,
                start_new_session=True,
            )
        finally:
            log.close()
        self._thread = threading.Thread(target=self._read_loop, daemon=True)
        self._thread.start()

    def _read_loop(self):
        try:
            for line in self.process.stdout:
                with self._lock:
                    self.lines.append(line.strip())
        except Exception:
            pass

    def snapshot(self):
        with self._lock:
            return list(self.lines)

    def frames(self):
        result = []
        for line in self.snapshot():
            parts = line.split()
            if len(parts) == 11 and parts[0] == "FRAME":
                result.append(
                    {
                        "index": int(parts[1]),
                        "b": int(parts[2]),
                        "g": int(parts[3]),
                        "r": int(parts[4]),
                        "a": int(parts[5]),
                        "sum": int(parts[6]),
                        "size": int(parts[7]),
                        "width": int(parts[8]),
                        "height": int(parts[9]),
                        "stride": int(parts[10]),
                    }
                )
        return result

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2)
        try:
            self.process.stdout.close()
        except Exception:
            pass


class ScreencastTest(unittest.TestCase):
    _build_error = None
    _build_temp = None
    _portal_binary = None
    _consumer_temp = None
    _consumer_binary = None

    @classmethod
    def setUpClass(cls):
        try:
            cls._build_temp, cls._portal_binary = build_portal_daemon()
            cls._consumer_temp, cls._consumer_binary = build_consumer_helper()
        except Exception as error:
            cls._build_error = str(error)

    @classmethod
    def tearDownClass(cls):
        if cls._build_temp:
            shutil.rmtree(cls._build_temp, ignore_errors=True)
        if cls._consumer_temp:
            shutil.rmtree(cls._consumer_temp, ignore_errors=True)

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
                f"required for the screencast tests: {error}"
            )
        self.dbus = dbus
        self.GLib = GLib
        dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
        try:
            self.dbus_daemon = require_tool("dbus-daemon")
            self.pipewire_binary = require_tool("pipewire")
            require_tool("pw-link")
            require_tool("pw-dump")
            require_tool("pw-cli")
        except PrerequisiteError as error:
            self.fail("missing prerequisite: " + str(error))
        config = pathlib.Path("/usr/share/pipewire/pipewire.conf")
        if not config.is_file():
            self.fail(
                "missing prerequisite: /usr/share/pipewire/pipewire.conf is unavailable"
            )
        self.temp = short_temp_dir("amelia-screencast-test-")
        self.addCleanup(shutil.rmtree, self.temp, True)
        self.base = pathlib.Path(self.temp)
        self.session_dir = self.base / "session"
        self.session_dir.mkdir(mode=0o700)
        self.runtime_dir = self.base / "run"
        self.runtime_dir.mkdir(mode=0o700)
        self.home_dir = self.base / "home"
        self.home_dir.mkdir(mode=0o700)
        self.env = os.environ.copy()
        self.env.pop("AMELIA_PORTAL_CAPTURE_SOCKET", None)
        self.env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        self.env["PIPEWIRE_RUNTIME_DIR"] = str(self.runtime_dir)
        self.env["HOME"] = str(self.home_dir)
        self.env["AMELIA_SESSION_DIR"] = str(self.session_dir)
        self.env[TIMEOUT_ENV] = "5000"
        self.base_env = os.environ.copy()
        self.base_env["XDG_RUNTIME_DIR"] = str(self.runtime_dir)
        self.base_env["PIPEWIRE_RUNTIME_DIR"] = str(self.runtime_dir)
        self.base_env["HOME"] = str(self.home_dir)
        self.consumers = []
        self.consumer_counter = 0
        self.peer = None
        self.bus = None
        self.portal = None
        self.portal_log_path = self.base / "portal.log"
        self.bus_address = None

    def terminate(self, process):
        terminate_process(process)

    def close_connection(self, connection):
        close_connection(connection)

    def start_harness(self, timeout_ms=5000):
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
        self.bus_address = f"unix:path={bus_path}"
        self.env["DBUS_SESSION_BUS_ADDRESS"] = self.bus_address
        self.base_env["DBUS_SESSION_BUS_ADDRESS"] = self.bus_address
        self.env[TIMEOUT_ENV] = str(timeout_ms)

        self.peer = CapturePeer(self.session_dir / "capture.sock")
        self.addCleanup(self.peer.stop)
        if self.peer.failure:
            self.fail(f"capture peer failed: {self.peer.failure}")

        pipewire_log_path = self.base / "pipewire.log"
        pipewire_log = open(pipewire_log_path, "wb")
        try:
            pipewire = subprocess.Popen(
                [
                    self.pipewire_binary,
                    "-c",
                    "/usr/share/pipewire/pipewire.conf",
                ],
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

        log = open(self.portal_log_path, "wb")
        try:
            self.portal = subprocess.Popen(
                [str(self._portal_binary)],
                env=self.env,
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
            self.bus_address, mainloop=self.dbus.mainloop.glib.DBusGMainLoop()
        )
        self.addCleanup(self.close_connection, self.bus)
        self.wait_until(
            lambda: self.bus.name_has_owner(BUS_NAME),
            5,
            "portal daemon did not acquire its bus name",
        )

    def portal_log(self):
        try:
            return self.portal_log_path.read_text(errors="replace")
        except OSError:
            return ""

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

    def open_connection(self):
        connection = self.dbus.bus.BusConnection(
            self.bus_address,
            mainloop=self.dbus.mainloop.glib.DBusGMainLoop(),
        )
        self.addCleanup(self.close_connection, connection)
        return connection

    def dbus_call(self, connection, interface, method, *args, path=PORTAL_PATH, timeout=10):
        state = {"done": False, "replies": 0, "errors": 0}
        proxy = connection.get_object(BUS_NAME, path, introspect=False)
        proxy_interface = self.dbus.Interface(proxy, interface)

        def on_reply(*reply_args):
            state["replies"] += 1
            state["args"] = reply_args
            state["done"] = True

        def on_error(error):
            state["errors"] += 1
            state["error"] = error
            state["done"] = True

        getattr(proxy_interface, method)(
            *args,
            reply_handler=on_reply,
            error_handler=on_error,
            timeout=timeout,
        )
        return state

    def await_success(self, state, timeout, message):
        self.wait_until(lambda: state["done"], timeout, message)
        self.assertEqual(state["errors"], 0, f"call failed: {state.get('error')}")
        self.assertEqual(state["replies"], 1)
        return state["args"]

    def await_error(self, state, timeout, message):
        self.wait_until(lambda: state["done"], timeout, message)
        self.assertEqual(state["replies"], 0, "call unexpectedly succeeded")
        self.assertEqual(state["errors"], 1, f"unexpected call state: {state}")

    def create_session(self, connection=None, name="default"):
        connection = connection or self.bus
        session_path = f"/org/freedesktop/portal/desktop/session/test/{name}"
        handle = f"/org/freedesktop/portal/desktop/request/test/{name}_create"
        state = self.dbus_call(
            connection,
            SCREENCAST_INTERFACE,
            "CreateSession",
            self.dbus.ObjectPath(handle),
            self.dbus.ObjectPath(session_path),
            APP_ID,
            self.dbus.Dictionary({}, signature="sv"),
        )
        response, results = self.await_success(state, 5, "CreateSession did not complete")
        self.assertEqual(int(response), 0, results)
        self.assertEqual(str(results["session_id"]), session_path)
        return connection, session_path, APP_ID

    def select_sources(self, connection, session_path, name="default", options=None):
        handle = f"/org/freedesktop/portal/desktop/request/test/{name}_select"
        if options is None:
            options = {
                "types": self.dbus.UInt32(1),
                "cursor_mode": self.dbus.UInt32(1),
            }
        state = self.dbus_call(
            connection,
            SCREENCAST_INTERFACE,
            "SelectSources",
            self.dbus.ObjectPath(handle),
            self.dbus.ObjectPath(session_path),
            APP_ID,
            self.dbus.Dictionary(options, signature="sv"),
        )
        response, results = self.await_success(
            state, 5, "SelectSources did not complete"
        )
        return int(response), results

    def start_async(self, connection, session_path, name="default"):
        handle = f"/org/freedesktop/portal/desktop/request/test/{name}_start"
        state = self.dbus_call(
            connection,
            SCREENCAST_INTERFACE,
            "Start",
            self.dbus.ObjectPath(handle),
            self.dbus.ObjectPath(session_path),
            APP_ID,
            "",
            self.dbus.Dictionary({}, signature="sv"),
            timeout=15,
        )
        return handle, state

    def wait_peer_connection(self, index, timeout=5):
        self.wait_until(
            lambda: self.peer.connection(index) is not None,
            5,
            f"capture peer did not accept connection {index}",
        )
        peer_connection = self.peer.connection(index)
        self.assertTrue(
            peer_connection.request_received.wait(timeout),
            "portal did not send the stream request to the capture peer",
        )
        return peer_connection

    def close_session(self, connection, session_path):
        state = self.dbus_call(
            connection,
            SESSION_INTERFACE,
            "Close",
            path=session_path,
            timeout=5,
        )
        return self.await_success(state, 3, "Session.Close did not return")

    def watch_closed(self, connection, session_path):
        events = []

        def handler():
            events.append(True)

        connection.add_signal_receiver(
            handler,
            signal_name="Closed",
            dbus_interface=SESSION_INTERFACE,
            path=session_path,
        )
        return events

    def pw_dump(self, require_success=True):
        return pw_dump_objects(self.env, self.fail, require_success)

    def portal_node_names(self):
        objects = self.pw_dump()
        names = []
        for item in objects:
            if item.get("type") != "PipeWire:Interface:Node":
                continue
            props = (item.get("info") or {}).get("props") or {}
            name = str(props.get("node.name", ""))
            if name.startswith("amelia-screencast-"):
                names.append(name)
        return names

    def node_present(self, node_id):
        for item in self.pw_dump():
            if int(item.get("id", -1)) == node_id and item.get("type") == "PipeWire:Interface:Node":
                return True
        return False

    def start_with_frame(
        self,
        name="default",
        width=64,
        height=48,
        rgb=(0, 0, 255),
        connection=None,
        peer_index=None,
    ):
        connection, session_path, app_id = self.create_session(connection, name)
        response, _ = self.select_sources(connection, session_path, name)
        self.assertEqual(response, 0)
        index = self.peer.connection_count() if peer_index is None else peer_index
        handle, state = self.start_async(connection, session_path, name)
        peer_connection = self.wait_peer_connection(index)
        self.assertFalse(
            state["done"], "Start completed before the capture peer produced a frame"
        )
        peer_connection.send_frame(width, height, rgb)
        reply = self.await_success(state, 10, "Start did not complete")
        self.assertEqual(int(reply[0]), 0, reply)
        return connection, session_path, peer_connection, state, reply[1], handle

    def parse_stream(self, results, width, height):
        self.assertNotIn("pipe_wire_node_id", {str(key) for key in results.keys()})
        self.assertIn("streams", results)
        streams = results["streams"]
        self.assertEqual(len(streams), 1, streams)
        node_id, props = streams[0]
        node_id = int(node_id)
        self.assertGreater(node_id, 0)
        self.assertEqual(tuple(int(v) for v in props["position"]), (0, 0))
        self.assertEqual(tuple(int(v) for v in props["size"]), (width, height))
        self.assertEqual(int(props["source_type"]), 1)
        self.assertEqual(str(props["mapping_id"]), "monitor-0")
        serial = int(props["pipewire-serial"])
        self.assertGreater(serial, 0)
        return node_id, serial, props

    def spawn_consumer(self, node_id, name=None):
        self.consumer_counter += 1
        if name is None:
            name = f"amelia-test-consumer-{os.getpid()}-{self.consumer_counter}"
        log_path = self.base / f"consumer-{self.consumer_counter}.log"
        consumer = ConsumerProcess(
            self._consumer_binary, node_id, name, self.env, log_path
        )
        self.addCleanup(consumer.stop)
        self.consumers.append(consumer)
        return consumer

    def wait_consumer_line(self, consumer, predicate, timeout, message):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.pump()
            for line in consumer.snapshot():
                if predicate(line):
                    return line
            time.sleep(0.02)
        self.pump()
        self.fail(
            message
            + "\nconsumer log:\n"
            + consumer.log_path.read_text(errors="replace")[-2000:]
            + "\nlines:\n"
            + "\n".join(consumer.snapshot()[-20:])
        )

    def wait_consumer_frame(self, consumer, color=None, width=None, height=None, timeout=8):
        def matches():
            for frame in consumer.frames():
                if color is not None and (
                    frame["b"],
                    frame["g"],
                    frame["r"],
                    frame["a"],
                ) != color:
                    continue
                if width is not None and frame["width"] != width:
                    continue
                if height is not None and frame["height"] != height:
                    continue
                return frame
            return None

        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.pump()
            frame = matches()
            if frame is not None:
                return frame
            time.sleep(0.02)
        self.pump()
        frame = matches()
        if frame is not None:
            return frame
        self.fail(
            f"consumer did not receive frame color={color} size={width}x{height}\n"
            + "\n".join(consumer.snapshot()[-30:])
            + "\nconsumer log:\n"
            + consumer.log_path.read_text(errors="replace")[-2000:]
        )

    def portal_fd_count(self):
        return len(os.listdir(f"/proc/{self.portal.pid}/fd"))

    def assert_started_session_revoked(
        self,
        connection,
        session_path,
        peer_connection,
        consumer,
        node_id,
        closed,
        reason,
    ):
        self.wait_until(
            lambda: len(closed) == 1,
            5,
            f"Session Closed signal was not emitted on {reason}",
        )
        self.wait_until(
            lambda: not self.node_present(node_id),
            5,
            f"producer node remained after {reason}",
        )
        self.wait_until(
            lambda: peer_connection.closed.is_set(),
            5,
            f"capture peer connection remained open after {reason}",
        )
        self.wait_until(
            lambda: f"session {session_path} closed" in self.portal_log(),
            5,
            f"portal did not log session close after {reason}",
        )
        self.pump(0.1)
        count = len(consumer.frames())
        self.pump(0.4)
        self.assertEqual(
            len(consumer.frames()),
            count,
            f"frames continued after {reason}",
        )
        self.assertEqual(
            len(closed), 1, f"duplicate Session Closed signal after {reason}"
        )
        close_state = self.dbus_call(
            connection, SESSION_INTERFACE, "Close", path=session_path, timeout=5
        )
        self.await_error(close_state, 3, f"Session.Close succeeded after {reason}")
        self.assertEqual(
            self.portal_log().count(f"session {session_path} closed"), 1
        )
        self.assertEqual(self.portal_node_names(), [])
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_start_requires_consent(self):
        self.start_harness()
        connection, session_path, app_id = self.create_session()
        response, _ = self.select_sources(connection, session_path)
        self.assertEqual(response, 0)
        handle, state = self.start_async(connection, session_path)
        peer_connection = self.wait_peer_connection(0)
        self.assertEqual(peer_connection.request, b"stream\n")
        self.pump(0.4)
        self.assertFalse(state["done"], "Start completed before consent frame")
        self.assertEqual(self.portal_node_names(), [])
        peer_connection.send_frame(64, 48, (0, 0, 255))
        reply = self.await_success(state, 10, "Start did not complete after consent")
        self.assertEqual(int(reply[0]), 0, reply)
        node_id, serial, props = self.parse_stream(reply[1], 64, 48)
        self.assertTrue(self.node_present(node_id))
        self.assertEqual(str(props["mapping_id"]), "monitor-0")
        self.assertEqual(
            self.portal_log().count(f"request {handle} completed response=0"), 1
        )

    def test_consumer_receives_changing_frames(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = self.start_with_frame(
            name="changing", width=64, height=48, rgb=(0, 0, 255)
        )
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_line(
            consumer,
            lambda line: line.startswith("LINKED "),
            8,
            "consumer did not link to the portal producer",
        )
        first = self.wait_consumer_frame(
            consumer, color=(255, 0, 0, 255), width=64, height=48
        )
        self.assertEqual(first["size"], 64 * 48 * 4)
        self.assertEqual(first["stride"], 64 * 4)
        peer_connection.send_frame(64, 48, (0, 255, 0))
        green = self.wait_consumer_frame(
            consumer, color=(0, 255, 0, 255), width=64, height=48
        )
        self.assertGreater(green["index"], first["index"])
        self.assertNotEqual(green["sum"], first["sum"])
        peer_connection.send_png(64, 48, (255, 0, 0))
        red = self.wait_consumer_frame(
            consumer, color=(0, 0, 255, 255), width=64, height=48
        )
        self.assertGreater(red["index"], green["index"])
        self.assertNotEqual(red["sum"], green["sum"])
        self.assertIsNone(self.portal.poll(), self.portal_log())
        self.close_session(connection, session_path)
        self.wait_until(
            lambda: not self.node_present(node_id),
            5,
            "producer node was not removed after session close",
        )

    def test_node_id_is_actual_registry_object(self):
        self.start_harness()
        _, session_path, _, _, results, _ = self.start_with_frame(
            name="registry", width=64, height=48, rgb=(0, 0, 255)
        )
        node_id, serial, props = self.parse_stream(results, 64, 48)
        objects = self.pw_dump()
        matches = [
            item
            for item in objects
            if int(item.get("id", -1)) == node_id
            and item.get("type") == "PipeWire:Interface:Node"
        ]
        self.assertEqual(len(matches), 1, f"node {node_id} missing from registry")
        registry_props = (matches[0].get("info") or {}).get("props") or {}
        node_name = str(registry_props.get("node.name", ""))
        self.assertTrue(node_name.startswith("amelia-screencast-"), node_name)
        self.assertEqual(str(registry_props.get("media.class")), "Video/Source")
        self.assertEqual(str(registry_props.get("media.role")), "Screen")
        self.assertEqual(str(registry_props.get("object.serial")), str(serial))
        self.assertEqual(
            str(registry_props.get("node.description")), "Amelia monitor capture"
        )
        screen_props = self.dbus_call(
            self.bus,
            PROPERTIES_INTERFACE,
            "Get",
            SCREENCAST_INTERFACE,
            "version",
        )
        values = self.await_success(screen_props, 3, "Properties.Get failed")
        self.assertEqual(int(values[0]), 6)
        sources = self.dbus_call(
            self.bus,
            PROPERTIES_INTERFACE,
            "Get",
            SCREENCAST_INTERFACE,
            "AvailableSourceTypes",
        )
        self.assertEqual(
            int(self.await_success(sources, 3, "Properties.Get failed")[0]), 1
        )
        cursors = self.dbus_call(
            self.bus,
            PROPERTIES_INTERFACE,
            "Get",
            SCREENCAST_INTERFACE,
            "AvailableCursorModes",
        )
        self.assertEqual(
            int(self.await_success(cursors, 3, "Properties.Get failed")[0]), 1
        )
        session_version = self.dbus_call(
            self.bus,
            PROPERTIES_INTERFACE,
            "Get",
            SESSION_INTERFACE,
            "version",
            path=session_path,
        )
        self.assertEqual(
            int(self.await_success(session_version, 3, "Properties.Get failed")[0]),
            1,
        )

    def test_close_revokes_stream(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(name="close", width=64, height=48, rgb=(0, 0, 255))
        )
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        self.close_session(connection, session_path)
        self.wait_until(
            lambda: not self.node_present(node_id),
            5,
            "producer node remained after Session.Close",
        )
        self.wait_until(
            lambda: peer_connection.closed.is_set(),
            5,
            "capture peer connection remained open after Session.Close",
        )
        self.wait_until(
            lambda: f"session {session_path} closed" in self.portal_log(),
            5,
            "portal did not log session close",
        )
        count = len(consumer.frames())
        self.pump(0.4)
        self.assertEqual(len(consumer.frames()), count, "frames continued after close")
        close_state = self.dbus_call(
            connection, SESSION_INTERFACE, "Close", path=session_path, timeout=5
        )
        self.await_error(close_state, 3, "second Session.Close did not fail")
        self.assertEqual(
            self.portal_log().count(f"session {session_path} closed"), 1
        )
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_lock_stops_delivery(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(name="lock", width=64, height=48, rgb=(0, 0, 255))
        )
        closed = self.watch_closed(connection, session_path)
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        peer_connection.send_error("ERR locked\n")
        self.wait_until(
            lambda: len(closed) == 1, 5, "Session Closed signal was not emitted on lock"
        )
        self.wait_until(
            lambda: not self.node_present(node_id),
            5,
            "producer node remained after lock",
        )
        self.wait_until(
            lambda: peer_connection.closed.is_set(),
            5,
            "capture peer connection remained open after lock",
        )
        count = len(consumer.frames())
        self.pump(0.4)
        self.assertEqual(
            len(consumer.frames()), count, "frames continued after lock stopped delivery"
        )
        close_state = self.dbus_call(
            connection, SESSION_INTERFACE, "Close", path=session_path, timeout=5
        )
        self.await_error(close_state, 3, "Session.Close succeeded after lock")
        self.assertEqual(
            self.portal_log().count(f"session {session_path} closed"), 1
        )

    def test_output_removed_closes_session(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(
                name="output_removed", width=64, height=48, rgb=(0, 0, 255)
            )
        )
        closed = self.watch_closed(connection, session_path)
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        peer_connection.connection.close()
        self.assert_started_session_revoked(
            connection,
            session_path,
            peer_connection,
            consumer,
            node_id,
            closed,
            "capture source revocation for output removal",
        )

    def test_producer_node_removal_closes_session(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(
                name="node_removed", width=64, height=48, rgb=(0, 0, 255)
            )
        )
        closed = self.watch_closed(connection, session_path)
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        destroyed = subprocess.run(
            ["pw-cli", "destroy", str(node_id)],
            env=self.env,
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertEqual(
            destroyed.returncode, 0, destroyed.stdout + destroyed.stderr
        )
        self.assert_started_session_revoked(
            connection,
            session_path,
            peer_connection,
            consumer,
            node_id,
            closed,
            "registry node removal",
        )

    def test_capture_peer_eof_closes_started_session(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(
                name="peer_eof", width=64, height=48, rgb=(0, 0, 255)
            )
        )
        closed = self.watch_closed(connection, session_path)
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        peer_connection.connection.close()
        self.assert_started_session_revoked(
            connection,
            session_path,
            peer_connection,
            consumer,
            node_id,
            closed,
            "capture peer EOF while Started",
        )

    def test_capture_peer_error_closes_started_session(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(
                name="peer_error", width=64, height=48, rgb=(0, 0, 255)
            )
        )
        closed = self.watch_closed(connection, session_path)
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        peer_connection.send_error("ERR failed\n")
        self.assert_started_session_revoked(
            connection,
            session_path,
            peer_connection,
            consumer,
            node_id,
            closed,
            "capture peer ERR failed while Started",
        )

    def test_resize_renegotiates_frames(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = self.start_with_frame(
            name="resize", width=64, height=48, rgb=(0, 0, 255)
        )
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        peer_connection.send_frame(32, 24, (255, 0, 0))
        small = self.wait_consumer_frame(
            consumer, color=(0, 0, 255, 255), width=32, height=24
        )
        self.assertEqual(small["size"], 32 * 24 * 4)
        self.assertEqual(small["stride"], 32 * 4)
        self.wait_consumer_line(
            consumer,
            lambda line: line.strip() == "PARAM 32 24",
            5,
            "consumer did not observe shrinking format",
        )
        peer_connection.send_frame(96, 72, (0, 255, 0))
        large = self.wait_consumer_frame(
            consumer, color=(0, 255, 0, 255), width=96, height=72
        )
        self.assertEqual(large["size"], 96 * 72 * 4)
        self.assertEqual(large["stride"], 96 * 4)
        self.wait_consumer_line(
            consumer,
            lambda line: line.strip() == "PARAM 96 72",
            5,
            "consumer did not observe growing format",
        )
        self.assertGreater(large["index"], small["index"])
        self.assertIsNone(self.portal.poll(), self.portal_log())
        self.close_session(connection, session_path)

    def test_producer_backpressure_keeps_delivery_healthy(self):
        self.start_harness()
        connection, session_path, peer_connection, _, results, _ = (
            self.start_with_frame(
                name="backpressure", width=64, height=48, rgb=(0, 0, 255)
            )
        )
        node_id, _, _ = self.parse_stream(results, 64, 48)
        consumer = self.spawn_consumer(node_id)
        self.wait_consumer_frame(consumer, color=(255, 0, 0, 255), width=64, height=48)
        baseline_fds = self.portal_fd_count()
        os.kill(consumer.process.pid, signal.SIGSTOP)
        try:
            for index in range(30):
                peer_connection.send_frame(
                    64, 48, ((index * 8) % 256, (index * 16) % 256, (index * 24) % 256)
                )
            self.pump(0.5)
            self.assertIsNone(self.portal.poll(), self.portal_log())
            ping_state = self.dbus_call(
                self.bus,
                "org.freedesktop.DBus.Peer",
                "Ping",
                timeout=5,
            )
            self.await_success(ping_state, 3, "portal became unresponsive under load")
            busy_fds = self.portal_fd_count()
            self.assertLessEqual(
                busy_fds,
                baseline_fds + 4,
                "portal leaked capture descriptors under backpressure",
            )
        finally:
            os.kill(consumer.process.pid, signal.SIGCONT)
        peer_connection.send_frame(64, 48, (255, 255, 0))
        yellow = self.wait_consumer_frame(
            consumer, color=(0, 255, 255, 255), width=64, height=48, timeout=10
        )
        self.assertGreaterEqual(yellow["index"], 1)
        self.assertIsNone(self.portal.poll(), self.portal_log())
        self.close_session(connection, session_path)

    def test_pending_start_close_and_errors(self):
        self.start_harness()
        connection, session_path, app_id = self.create_session(name="pending")
        response, _ = self.select_sources(connection, session_path, name="pending")
        self.assertEqual(response, 0)
        handle, state = self.start_async(connection, session_path, name="pending")
        peer_connection = self.wait_peer_connection(0)
        close_state = self.dbus_call(
            connection, REQUEST_INTERFACE, "Close", path=handle, timeout=5
        )
        self.await_success(close_state, 3, "Request.Close did not return")
        reply = self.await_success(state, 5, "pending Start did not complete")
        self.assertEqual(int(reply[0]), 1, reply)
        self.assertTrue(peer_connection.closed.wait(5))
        self.assertEqual(self.portal_node_names(), [])

        connection, session_path, app_id = self.create_session(name="cancelled")
        self.select_sources(connection, session_path, name="cancelled")
        closed = self.watch_closed(connection, session_path)
        _, state = self.start_async(connection, session_path, name="cancelled")
        peer_connection = self.wait_peer_connection(1)
        peer_connection.send_error("ERR cancelled\n")
        reply = self.await_success(state, 5, "cancelled Start did not complete")
        self.assertEqual(int(reply[0]), 1, reply)
        self.wait_until(
            lambda: len(closed) == 1, 5, "cancelled consent did not emit Closed"
        )

        connection, session_path, app_id = self.create_session(name="failed")
        self.select_sources(connection, session_path, name="failed")
        closed = self.watch_closed(connection, session_path)
        _, state = self.start_async(connection, session_path, name="failed")
        peer_connection = self.wait_peer_connection(2)
        peer_connection.send_error("ERR failed\n")
        reply = self.await_success(state, 5, "failed Start did not complete")
        self.assertEqual(int(reply[0]), 2, reply)
        self.wait_until(
            lambda: len(closed) == 1, 5, "failed consent did not emit Closed"
        )

        connection, session_path, app_id = self.create_session(name="eof")
        self.select_sources(connection, session_path, name="eof")
        closed = self.watch_closed(connection, session_path)
        _, state = self.start_async(connection, session_path, name="eof")
        peer_connection = self.wait_peer_connection(3)
        peer_connection.connection.close()
        reply = self.await_success(state, 5, "EOF Start did not complete")
        self.assertEqual(int(reply[0]), 2, reply)
        self.wait_until(lambda: len(closed) == 1, 5, "EOF did not emit Closed")
        self.assertEqual(self.portal_node_names(), [])
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_unsupported_sources_rejected(self):
        self.start_harness()
        connection, session_path, app_id = self.create_session(name="options")
        response, _ = self.select_sources(
            connection,
            session_path,
            name="options_window",
            options={"types": self.dbus.UInt32(2), "cursor_mode": self.dbus.UInt32(1)},
        )
        self.assertEqual(response, 2)
        response, _ = self.select_sources(
            connection,
            session_path,
            name="options_cursor",
            options={"types": self.dbus.UInt32(1), "cursor_mode": self.dbus.UInt32(2)},
        )
        self.assertEqual(response, 2)
        response, _ = self.select_sources(
            connection, session_path, name="options_default", options={}
        )
        self.assertEqual(response, 0)
        peer_connection = None
        _, state = self.start_async(connection, session_path, name="options_default")
        peer_connection = self.wait_peer_connection(0)
        peer_connection.send_frame(64, 48, (0, 0, 255))
        reply = self.await_success(state, 10, "Start did not complete")
        self.assertEqual(int(reply[0]), 0, reply)
        self.assertIsNone(self.portal.poll(), self.portal_log())

    def test_caller_disconnect_closes_session(self):
        self.start_harness()
        caller = self.open_connection()
        _, session_path, peer_connection, _, results, _ = self.start_with_frame(
            name="caller_disconnect",
            width=64,
            height=48,
            rgb=(0, 0, 255),
            connection=caller,
        )
        node_id, _, _ = self.parse_stream(results, 64, 48)
        self.assertTrue(self.node_present(node_id))
        caller.close()
        self.wait_until(
            lambda: not self.node_present(node_id),
            5,
            "producer node remained after caller disconnect",
        )
        self.wait_until(
            lambda: peer_connection.closed.is_set(),
            5,
            "capture peer connection remained open after caller disconnect",
        )
        self.assertIsNone(self.portal.poll(), self.portal_log())
        ping_state = self.dbus_call(
            self.bus, "org.freedesktop.DBus.Peer", "Ping", timeout=5
        )
        self.await_success(ping_state, 3, "portal did not survive caller disconnect")

    def test_daemon_shutdown_removes_node(self):
        self.start_harness()
        _, session_path, peer_connection, _, results, _ = self.start_with_frame(
            name="daemon_shutdown", width=64, height=48, rgb=(0, 0, 255)
        )
        node_id, _, _ = self.parse_stream(results, 64, 48)
        self.assertTrue(self.node_present(node_id))
        self.terminate(self.portal)
        self.wait_until(
            lambda: not self.node_present(node_id),
            5,
            "producer node remained after portal daemon exit",
        )
        self.wait_until(
            lambda: peer_connection.closed.is_set(),
            5,
            "capture peer connection remained open after portal daemon exit",
        )
        self.assertEqual(self.portal_node_names(), [])

    def test_repeated_close_without_leaks(self):
        self.start_harness()
        baseline_fds = self.portal_fd_count()
        for index in range(3):
            name = f"repeat_{index}"
            _, session_path, peer_connection, _, results, _ = self.start_with_frame(
                name=name, width=64, height=48, rgb=(0, 0, 255)
            )
            node_id, _, _ = self.parse_stream(results, 64, 48)
            self.assertTrue(self.node_present(node_id))
            self.close_session(self.bus, session_path)
            self.wait_until(
                lambda: not self.node_present(node_id),
                5,
                f"producer node remained after close cycle {index}",
            )
            self.wait_until(
                lambda: peer_connection.closed.is_set(),
                5,
                f"peer connection remained open after close cycle {index}",
            )
            close_state = self.dbus_call(
                self.bus, SESSION_INTERFACE, "Close", path=session_path, timeout=5
            )
            self.await_error(close_state, 3, "repeated Close did not fail")
        self.wait_until(
            lambda: self.portal_fd_count() <= baseline_fds + 4,
            3,
            "portal leaked file descriptors across sessions",
        )
        self.assertEqual(self.portal_node_names(), [])
        self.assertIsNone(self.portal.poll(), self.portal_log())


if __name__ == "__main__":
    unittest.main()
