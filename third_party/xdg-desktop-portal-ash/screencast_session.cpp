#include "screencast_session.h"

#include <fcntl.h>
#include <poll.h>
#include <png.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/video/raw.h>
#include <spa/pod/builder.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace ash {
namespace {

constexpr size_t kMaxHeaderBytes = 256;
constexpr size_t kMaxFrameBytes = 64 * 1024 * 1024;
constexpr uint32_t kMaxDimension = 32768;
constexpr int kFrameRateNum = 25;
constexpr int kFrameRateDen = 1;
constexpr int kTriggerIntervalMs = 40;
constexpr int kNodeDiscoveryTimeoutMs = 3000;

bool IsValidObjectPath(const std::string& path) {
  if (path.empty() || path.size() > 255 || path[0] != '/') return false;
  if (path.size() == 1) return true;
  bool element_empty = true;
  for (size_t i = 1; i < path.size(); ++i) {
    char c = path[i];
    if (c == '/') {
      if (element_empty) return false;
      element_empty = true;
      continue;
    }
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9') || c == '_')) {
      return false;
    }
    element_empty = false;
  }
  return !element_empty;
}

std::string StringArg(DBusMessageIter* iter) {
  const char* value = nullptr;
  if (dbus_message_iter_get_arg_type(iter) == DBUS_TYPE_STRING ||
      dbus_message_iter_get_arg_type(iter) == DBUS_TYPE_OBJECT_PATH) {
    dbus_message_iter_get_basic(iter, &value);
  }
  return value != nullptr ? std::string(value) : std::string();
}

void SendDBusError(DBusConnection* connection, DBusMessage* message,
                   const char* name, const char* text) {
  if (connection == nullptr || message == nullptr) return;
  DBusMessage* error = dbus_message_new_error(message, name, text);
  if (error != nullptr) {
    dbus_connection_send(connection, error, nullptr);
    dbus_message_unref(error);
  }
  dbus_connection_flush(connection);
}

void LogLine(const char* text, const std::string& detail) {
  std::fprintf(stderr, "xdg-desktop-portal-ash: %s %s\n", text, detail.c_str());
  std::fflush(stderr);
}

int RequestTimeoutMs() {
#ifdef AMELIA_PORTAL_TESTING
  const char* value = std::getenv("AMELIA_PORTAL_REQUEST_TIMEOUT_MS");
  if (value != nullptr && value[0] != '\0') {
    char* end = nullptr;
    long parsed = std::strtol(value, &end, 10);
    if (end != value && *end == '\0') {
      if (parsed < 50) parsed = 50;
      if (parsed > 120000) parsed = 120000;
      return static_cast<int>(parsed);
    }
  }
#endif
  return 60000;
}

std::string CaptureSocketPath() {
#ifdef AMELIA_PORTAL_TESTING
  const char* socket_path = std::getenv("AMELIA_PORTAL_CAPTURE_SOCKET");
  if (socket_path != nullptr && socket_path[0] == '/') return socket_path;
#endif
  const char* session_dir = std::getenv("AMELIA_SESSION_DIR");
  if (session_dir == nullptr || session_dir[0] != '/') return "";
  return std::string(session_dir) + "/capture.sock";
}

bool TryRegisterObjectPath(DBusConnection* conn,
                           const std::string& path,
                           const DBusObjectPathVTable* vtable,
                           void* user_data) {
  DBusError err;
  dbus_error_init(&err);
  bool ok = dbus_connection_try_register_object_path(conn, path.c_str(), vtable,
                                                     user_data, &err);
  if (dbus_error_is_set(&err)) {
    dbus_error_free(&err);
  }
  return ok;
}

bool VerifyPeerUid(int fd) {
  struct ucred credentials {};
  socklen_t credential_size = sizeof(credentials);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials,
                 &credential_size) != 0) {
    return false;
  }
  return credentials.uid == geteuid();
}

DBusMessage* NewResponseReply(DBusMessage* call, dbus_uint32_t response) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return nullptr;
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &response);
  return reply;
}

void AppendEmptyResults(DBusMessage* reply) {
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  DBusMessageIter dict;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
  dbus_message_iter_close_container(&iter, &dict);
}

void AppendDictString(DBusMessageIter* dict, const char* key, const char* value) {
  DBusMessageIter entry;
  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  DBusMessageIter variant;
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void AppendDictUint(DBusMessageIter* dict, const char* key, dbus_uint32_t value) {
  DBusMessageIter entry;
  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  DBusMessageIter variant;
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u", &variant);
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32, &value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void AppendDictUint64(DBusMessageIter* dict, const char* key, dbus_uint64_t value) {
  DBusMessageIter entry;
  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  DBusMessageIter variant;
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "t", &variant);
  dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT64, &value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void AppendDictIntPair(DBusMessageIter* dict, const char* key, int32_t a, int32_t b) {
  DBusMessageIter entry;
  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  DBusMessageIter variant;
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "(ii)", &variant);
  DBusMessageIter st;
  dbus_message_iter_open_container(&variant, DBUS_TYPE_STRUCT, nullptr, &st);
  dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &a);
  dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &b);
  dbus_message_iter_close_container(&variant, &st);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

void SendEmptyMethodReturn(DBusConnection* connection, DBusMessage* call) {
  if (connection == nullptr || call == nullptr) return;
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply != nullptr) {
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
  }
  dbus_connection_flush(connection);
}

struct Frame {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> pixels;
};

bool DecodeFrame(const std::vector<uint8_t>& payload, uint32_t width,
                 uint32_t height, std::vector<uint8_t>* pixels) {
  if (width == 0 || height == 0 || width > kMaxDimension ||
      height > kMaxDimension) {
    return false;
  }
  size_t expected = static_cast<size_t>(width) * height * 4;
  if (expected == 0 || expected > kMaxFrameBytes) return false;
  if (payload.size() == expected) {
    *pixels = payload;
    return true;
  }
  png_image image;
  std::memset(&image, 0, sizeof(image));
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&image, payload.data(), payload.size())) {
    png_image_free(&image);
    return false;
  }
  if (image.width != width || image.height != height) {
    png_image_free(&image);
    return false;
  }
  image.format = PNG_FORMAT_BGRA;
  pixels->assign(PNG_IMAGE_SIZE(image), 0);
  if (!png_image_finish_read(&image, nullptr, pixels->data(), 0, nullptr)) {
    png_image_free(&image);
    return false;
  }
  return pixels->size() == expected;
}

struct PipeWireProducer {
  explicit PipeWireProducer(const std::string& node_name, uint32_t width,
                            uint32_t height, std::shared_ptr<const Frame> frame) {
    state_ = std::make_unique<State>();
    state_->node_name = node_name;
    state_->initial_width = width;
    state_->initial_height = height;
    state_->latest = std::move(frame);
    Start();
  }

  ~PipeWireProducer() { Stop(); }

  bool active() const { return state_ != nullptr && state_->stream != nullptr; }

  void Reset() { Stop(); }

  void PushFrame(std::shared_ptr<const Frame> frame) {
    if (state_ == nullptr) return;
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->latest = std::move(frame);
  }

  bool Discovered(uint32_t* node_id, uint64_t* serial) {
    if (state_ == nullptr) return false;
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->discovered) return false;
    *node_id = state_->node_id;
    *serial = state_->serial;
    return true;
  }

  bool NodeRemoved() {
    if (state_ == nullptr) return true;
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->node_removed;
  }

  void NegotiatedSize(uint32_t* width, uint32_t* height) {
    if (state_ == nullptr) return;
    std::lock_guard<std::mutex> lock(state_->mutex);
    *width = state_->format_width;
    *height = state_->format_height;
  }

  void RequestResize(uint32_t width, uint32_t height) {
    if (state_ == nullptr || state_->stream == nullptr || state_->loop == nullptr) {
      return;
    }
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      if ((state_->format_width == width && state_->format_height == height) ||
          (state_->requested_width == width && state_->requested_height == height) ||
          state_->format_width == 0 || state_->format_height == 0) {
        return;
      }
      state_->requested_width = width;
      state_->requested_height = height;
    }
    uint8_t buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    spa_rectangle size = SPA_RECTANGLE(width, height);
    spa_fraction rate = SPA_FRACTION(kFrameRateNum, kFrameRateDen);
    const spa_pod* params[1];
    params[0] = reinterpret_cast<const spa_pod*>(spa_pod_builder_add_object(
        &builder, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_BGRA),
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate)));
    pw_thread_loop_lock(state_->loop);
    if (state_->stream != nullptr) {
      int result = pw_stream_update_params(state_->stream, params, 1);
      if (result != 0) {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->requested_width = 0;
        state_->requested_height = 0;
      }
    }
    pw_thread_loop_unlock(state_->loop);
  }

  void Trigger() {
    if (state_ == nullptr || state_->stream == nullptr || state_->loop == nullptr) {
      return;
    }
    pw_thread_loop_lock(state_->loop);
    if (state_->stream != nullptr) {
      pw_stream_trigger_process(state_->stream);
    }
    pw_thread_loop_unlock(state_->loop);
  }

 private:
  struct State {
    std::mutex mutex;
    uint32_t node_id = 0;
    uint64_t serial = 0;
    bool discovered = false;
    bool node_removed = false;
    std::shared_ptr<const Frame> latest;
    uint32_t format_width = 0;
    uint32_t format_height = 0;
    uint32_t buffers_width = 0;
    uint32_t buffers_height = 0;
    uint32_t requested_width = 0;
    uint32_t requested_height = 0;
    uint32_t initial_width = 0;
    uint32_t initial_height = 0;
    std::vector<uint8_t> held;
    uint32_t held_width = 0;
    uint32_t held_height = 0;
    uint64_t frame_count = 0;
    std::string node_name;
    pw_thread_loop* loop = nullptr;
    pw_context* context = nullptr;
    pw_stream* stream = nullptr;
    pw_registry* registry = nullptr;
    spa_hook registry_listener{};
    spa_hook stream_listener{};
    bool registry_listener_active = false;
    bool loop_started = false;
  };

  static void OnGlobal(void* user_data, uint32_t id, uint32_t permissions,
                       const char* type, uint32_t version,
                       const spa_dict* props) {
    (void)permissions;
    (void)version;
    State* state = static_cast<State*>(user_data);
    if (state == nullptr || type == nullptr || props == nullptr) return;
    if (std::strcmp(type, "PipeWire:Interface:Node") != 0) return;
    const char* name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    if (name == nullptr || state->node_name != name) return;
    const char* serial_text = spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL);
    uint64_t serial = 0;
    if (serial_text != nullptr) {
      serial = std::strtoull(serial_text, nullptr, 10);
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    state->node_id = id;
    state->serial = serial;
    state->discovered = true;
  }

  static void OnGlobalRemove(void* user_data, uint32_t id) {
    State* state = static_cast<State*>(user_data);
    if (state == nullptr) return;
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->discovered && state->node_id == id) {
      state->node_removed = true;
    }
  }

  static void OnParamChanged(void* user_data, uint32_t id,
                             const spa_pod* param) {
    State* state = static_cast<State*>(user_data);
    if (state == nullptr || param == nullptr || id != SPA_PARAM_Format) return;
    spa_video_info info;
    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0) {
      return;
    }
    if (info.media_type != SPA_MEDIA_TYPE_video ||
        info.media_subtype != SPA_MEDIA_SUBTYPE_raw) {
      return;
    }
    if (spa_format_video_raw_parse(param, &info.info.raw) < 0) return;
    uint32_t width = info.info.raw.size.width;
    uint32_t height = info.info.raw.size.height;
    bool update_buffers = false;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->format_width = width;
      state->format_height = height;
      if (state->requested_width == width && state->requested_height == height) {
        state->requested_width = 0;
        state->requested_height = 0;
      }
      if (state->held_width != width || state->held_height != height) {
        state->held.clear();
        state->held_width = 0;
        state->held_height = 0;
      }
      if (state->buffers_width != width || state->buffers_height != height) {
        update_buffers = true;
      }
    }
    if (!update_buffers || state->stream == nullptr || width == 0 ||
        height == 0 || width > kMaxDimension || height > kMaxDimension) {
      return;
    }
    size_t size = static_cast<size_t>(width) * height * 4;
    if (size == 0 || size > kMaxFrameBytes) {
      return;
    }
    uint8_t buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    const spa_pod* params[1];
    params[0] = reinterpret_cast<const spa_pod*>(spa_pod_builder_add_object(
        &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
        SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
        SPA_PARAM_BUFFERS_size, SPA_POD_Int(size),
        SPA_PARAM_BUFFERS_stride, SPA_POD_Int(width * 4),
        SPA_PARAM_BUFFERS_align, SPA_POD_Int(16)));
    int result = pw_stream_update_params(state->stream, params, 1);
    if (result == 0) {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->buffers_width = width;
      state->buffers_height = height;
    }
  }

  static void OnProcess(void* user_data) {
    State* state = static_cast<State*>(user_data);
    if (state == nullptr || state->stream == nullptr) return;
    pw_buffer* buffer = pw_stream_dequeue_buffer(state->stream);
    if (buffer == nullptr) return;
    spa_buffer* spa_buffer = buffer->buffer;
    if (spa_buffer == nullptr || spa_buffer->datas == nullptr ||
        spa_buffer->datas[0].data == nullptr ||
        spa_buffer->datas[0].chunk == nullptr) {
      pw_stream_queue_buffer(state->stream, buffer);
      return;
    }
    std::lock_guard<std::mutex> lock(state->mutex);
    uint32_t width = state->format_width;
    uint32_t height = state->format_height;
    size_t size = static_cast<size_t>(width) * height * 4;
    if (width == 0 || height == 0 || size == 0 ||
        size > spa_buffer->datas[0].maxsize) {
      pw_stream_queue_buffer(state->stream, buffer);
      return;
    }
    const uint8_t* source = nullptr;
    if (state->latest && state->latest->width == width &&
        state->latest->height == height &&
        state->latest->pixels.size() == size) {
      source = state->latest->pixels.data();
      state->held.assign(source, source + size);
      state->held_width = width;
      state->held_height = height;
      ++state->frame_count;
    } else if (state->held_width == width && state->held_height == height &&
               state->held.size() == size) {
      source = state->held.data();
    } else {
      pw_stream_queue_buffer(state->stream, buffer);
      return;
    }
    uint8_t* destination = static_cast<uint8_t*>(spa_buffer->datas[0].data);
    for (uint32_t y = 0; y < height; ++y) {
      std::memcpy(destination + static_cast<size_t>(y) * width * 4,
                  source + static_cast<size_t>(y) * width * 4,
                  static_cast<size_t>(width) * 4);
    }
    spa_buffer->datas[0].chunk->offset = 0;
    spa_buffer->datas[0].chunk->stride = static_cast<int32_t>(width * 4);
    spa_buffer->datas[0].chunk->size = static_cast<uint32_t>(size);
    pw_stream_queue_buffer(state->stream, buffer);
  }

  void Start() {
    static int init_argc = 0;
    static char** init_argv = nullptr;
    pw_init(&init_argc, &init_argv);
    state_->loop = pw_thread_loop_new("amelia-screencast", nullptr);
    if (state_->loop == nullptr) return;
    state_->context = pw_context_new(pw_thread_loop_get_loop(state_->loop),
                                     nullptr, 0);
    if (state_->context == nullptr) return;
    pw_thread_loop_lock(state_->loop);
    pw_core* core = pw_context_connect(state_->context, nullptr, 0);
    if (core == nullptr) {
      pw_thread_loop_unlock(state_->loop);
      return;
    }
    pw_properties* props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_MEDIA_CLASS, "Video/Source",
        PW_KEY_NODE_NAME, state_->node_name.c_str(),
        PW_KEY_NODE_DESCRIPTION, "Amelia monitor capture", nullptr);
    state_->stream = pw_stream_new(core, state_->node_name.c_str(), props);
    if (state_->stream == nullptr) {
      pw_thread_loop_unlock(state_->loop);
      return;
    }
    static const pw_stream_events events = []() {
      pw_stream_events value {};
      value.version = PW_VERSION_STREAM_EVENTS;
      value.param_changed = &OnParamChanged;
      value.process = &OnProcess;
      return value;
    }();
    pw_stream_add_listener(state_->stream, &state_->stream_listener, &events,
                           state_.get());
    state_->registry = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
    if (state_->registry != nullptr) {
      static const pw_registry_events registry_events = []() {
        pw_registry_events value {};
        value.version = PW_VERSION_REGISTRY_EVENTS;
        value.global = &OnGlobal;
        value.global_remove = &OnGlobalRemove;
        return value;
      }();
      pw_registry_add_listener(state_->registry, &state_->registry_listener,
                               &registry_events, state_.get());
      state_->registry_listener_active = true;
    }
    uint8_t buffer[1024];
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
    spa_rectangle size =
        SPA_RECTANGLE(state_->initial_width, state_->initial_height);
    spa_fraction rate = SPA_FRACTION(kFrameRateNum, kFrameRateDen);
    const spa_pod* params[1];
    params[0] = reinterpret_cast<const spa_pod*>(spa_pod_builder_add_object(
        &builder, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_Id(SPA_VIDEO_FORMAT_BGRA),
        SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&rate)));
    enum pw_stream_flags flags = static_cast<enum pw_stream_flags>(
        PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS);
    pw_stream_connect(state_->stream, PW_DIRECTION_OUTPUT, SPA_ID_INVALID,
                      flags, params, 1);
    pw_thread_loop_unlock(state_->loop);
    if (pw_thread_loop_start(state_->loop) == 0) {
      state_->loop_started = true;
    }
    pw_thread_loop_lock(state_->loop);
    if (state_->stream != nullptr) pw_stream_set_active(state_->stream, true);
    pw_thread_loop_unlock(state_->loop);
  }

  void Stop() {
    if (state_ == nullptr) return;
    if (state_->loop != nullptr) {
      if (state_->loop_started) {
        pw_thread_loop_stop(state_->loop);
        state_->loop_started = false;
      }
      pw_thread_loop_lock(state_->loop);
    }
    if (state_->stream != nullptr) {
      pw_stream_destroy(state_->stream);
      state_->stream = nullptr;
    }
    if (state_->registry_listener_active) {
      spa_hook_remove(&state_->registry_listener);
      state_->registry_listener_active = false;
    }
    if (state_->registry != nullptr) {
      pw_proxy_destroy(reinterpret_cast<pw_proxy*>(state_->registry));
      state_->registry = nullptr;
    }
    if (state_->context != nullptr) {
      pw_context_destroy(state_->context);
      state_->context = nullptr;
    }
    if (state_->loop != nullptr) {
      pw_thread_loop_unlock(state_->loop);
      pw_thread_loop_destroy(state_->loop);
      state_->loop = nullptr;
    }
  }

  std::unique_ptr<State> state_;
};

}

struct ScreencastManagerImpl {
  enum class State { kCreated, kSourcesSelected, kStarted, kClosed };

  struct Session {
    std::string path;
    std::string sender;
    std::string app_id;
    State state = State::kCreated;
    bool closing = false;
    int capture_fd = -1;
    bool connecting = false;
    bool stream_request_sent = false;
    size_t stream_request_written = 0;
    std::string read_buffer;
    std::deque<int> received_fds;
    std::chrono::steady_clock::time_point deadline;
    std::chrono::steady_clock::time_point node_deadline;
    bool waiting_frame = false;
    bool waiting_node = false;
    uint32_t stream_width = 0;
    uint32_t stream_height = 0;
    DBusMessage* start_call = nullptr;
    std::string request_path;
    bool request_registered = false;
    bool session_registered = false;
    std::unique_ptr<PipeWireProducer> producer;
    std::chrono::steady_clock::time_point last_trigger;
    uint64_t frame_counter = 0;
  };

  DBusConnection* connection = nullptr;
  std::map<std::string, std::shared_ptr<Session>> sessions;
  std::map<std::string, std::string> requests;
  uint64_t next_node_name = 0;

  void SetConnection(DBusConnection* value) { connection = value; }

  std::shared_ptr<Session> FindSession(const std::string& path) {
    auto found = sessions.find(path);
    if (found == sessions.end()) return nullptr;
    return found->second;
  }

  void SendStartReply(Session* session, dbus_uint32_t response,
                      uint32_t node_id, uint64_t serial, uint32_t width,
                      uint32_t height) {
    if (session == nullptr || session->start_call == nullptr) return;
    DBusConnection* conn = connection;
    bool connected = conn != nullptr && dbus_connection_get_is_connected(conn);
    if (connected) {
      DBusMessage* reply = NewResponseReply(session->start_call, response);
      if (reply != nullptr) {
        DBusMessageIter iter;
        dbus_message_iter_init_append(reply, &iter);
        DBusMessageIter dict;
        dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
        if (response == 0) {
          DBusMessageIter entry;
          dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                           &entry);
          const char* key = "streams";
          dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
          DBusMessageIter variant;
          dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                           "a(ua{sv})", &variant);
          DBusMessageIter array;
          dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY, "(ua{sv})",
                                           &array);
          DBusMessageIter st;
          dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, nullptr,
                                           &st);
          dbus_message_iter_append_basic(&st, DBUS_TYPE_UINT32, &node_id);
          DBusMessageIter props;
          dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props);
          AppendDictIntPair(&props, "position", 0, 0);
          AppendDictIntPair(&props, "size", static_cast<int32_t>(width),
                            static_cast<int32_t>(height));
          AppendDictUint(&props, "source_type", 1);
          AppendDictString(&props, "mapping_id", "monitor-0");
          AppendDictUint64(&props, "pipewire-serial", serial);
          dbus_message_iter_close_container(&st, &props);
          dbus_message_iter_close_container(&array, &st);
          dbus_message_iter_close_container(&variant, &array);
          dbus_message_iter_close_container(&entry, &variant);
          dbus_message_iter_close_container(&dict, &entry);
        }
        dbus_message_iter_close_container(&iter, &dict);
        dbus_connection_send(conn, reply, nullptr);
        dbus_message_unref(reply);
      }
      dbus_connection_flush(conn);
    }
    std::string request_path = session->request_path;
    UnregisterRequest(session);
    if (request_path.empty()) request_path = session->path;
    LogLine("request", request_path + " completed response=" +
                          std::to_string(static_cast<unsigned int>(response)));
  }

  void UnregisterRequest(Session* session) {
    if (session == nullptr) return;
    if (session->request_registered && connection != nullptr &&
        dbus_connection_get_is_connected(connection)) {
      dbus_connection_unregister_object_path(connection,
                                             session->request_path.c_str());
    }
    session->request_registered = false;
    if (!session->request_path.empty()) {
      requests.erase(session->request_path);
    }
    session->request_path.clear();
    if (session->start_call != nullptr) {
      dbus_message_unref(session->start_call);
      session->start_call = nullptr;
    }
  }

  void EmitClosed(const Session& session) {
    if (connection == nullptr || !dbus_connection_get_is_connected(connection)) {
      return;
    }
    DBusMessage* signal = dbus_message_new_signal(
        session.path.c_str(), "org.freedesktop.impl.portal.Session", "Closed");
    if (signal == nullptr) return;
    dbus_connection_send(connection, signal, nullptr);
    dbus_message_unref(signal);
    dbus_connection_flush(connection);
  }

  void CloseSession(const std::string& path, dbus_uint32_t pending_response,
                    bool emit_closed) {
    auto found = sessions.find(path);
    if (found == sessions.end()) return;
    std::shared_ptr<Session> session = found->second;
    if (session->closing) return;
    session->closing = true;
    if (session->start_call != nullptr) {
      SendStartReply(session.get(), pending_response, 0, 0, 0, 0);
    }
    UnregisterRequest(session.get());
    if (session->capture_fd >= 0) {
      ::close(session->capture_fd);
      session->capture_fd = -1;
    }
    for (int fd : session->received_fds) {
      if (fd >= 0) ::close(fd);
    }
    session->received_fds.clear();
    session->producer.reset();
    if (emit_closed) EmitClosed(*session);
    if (session->session_registered && connection != nullptr &&
        dbus_connection_get_is_connected(connection)) {
      dbus_connection_unregister_object_path(connection,
                                             session->path.c_str());
    }
    session->session_registered = false;
    session->state = State::kClosed;
    sessions.erase(found);
    LogLine("session", session->path + " closed");
  }

  void FailSession(Session* session, dbus_uint32_t response) {
    if (session == nullptr) return;
    std::string path = session->path;
    CloseSession(path, response, true);
  }

  bool ParseOptions(DBusMessageIter* iter, uint32_t* types,
                    uint32_t* cursor_mode) {
    *types = 1;
    *cursor_mode = 1;
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_ARRAY ||
        dbus_message_iter_get_element_type(iter) != DBUS_TYPE_DICT_ENTRY) {
      return false;
    }
    DBusMessageIter options;
    dbus_message_iter_recurse(iter, &options);
    while (dbus_message_iter_get_arg_type(&options) != DBUS_TYPE_INVALID) {
      DBusMessageIter entry;
      dbus_message_iter_recurse(&options, &entry);
      if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING ||
          !dbus_message_iter_next(&entry) ||
          dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
        return false;
      }
      const char* key = nullptr;
      DBusMessageIter key_iter;
      dbus_message_iter_recurse(&options, &key_iter);
      dbus_message_iter_get_basic(&key_iter, &key);
      DBusMessageIter variant;
      dbus_message_iter_recurse(&entry, &variant);
      if (key != nullptr && std::strcmp(key, "types") == 0) {
        if (dbus_message_iter_get_arg_type(&variant) != DBUS_TYPE_UINT32) {
          return false;
        }
        dbus_message_iter_get_basic(&variant, types);
      } else if (key != nullptr && std::strcmp(key, "cursor_mode") == 0) {
        if (dbus_message_iter_get_arg_type(&variant) != DBUS_TYPE_UINT32) {
          return false;
        }
        dbus_message_iter_get_basic(&variant, cursor_mode);
      } else if (key != nullptr && std::strcmp(key, "multiple") == 0) {
        if (dbus_message_iter_get_arg_type(&variant) != DBUS_TYPE_BOOLEAN) {
          return false;
        }
      }
      dbus_message_iter_next(&options);
    }
    return true;
  }

  bool HandleScreenCastMethod(DBusConnection* conn, DBusMessage* message) {
    const char* member_arg = dbus_message_get_member(message);
    std::string member = member_arg != nullptr ? member_arg : "";
    DBusMessageIter iter;
    if (!dbus_message_iter_init(message, &iter)) {
      SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "missing arguments");
      return true;
    }
    if (member == "CreateSession") {
      std::string request_handle = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected session handle");
        return true;
      }
      std::string session_path = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected app id");
        return true;
      }
      std::string app_id = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected options dictionary");
        return true;
      }
      (void)request_handle;
      auto session = std::make_shared<Session>();
      session->path = session_path;
      session->sender = dbus_message_get_sender(message) != nullptr
                            ? dbus_message_get_sender(message)
                            : "";
      session->app_id = app_id;
      dbus_uint32_t response = 2;
      if (IsValidObjectPath(session_path) &&
          session_path != "/org/freedesktop/portal/desktop" &&
          sessions.find(session_path) == sessions.end() &&
          TryRegisterObjectPath(conn, session_path, &ObjectVTable(), this)) {
        session->session_registered = true;
        sessions.emplace(session_path, session);
        response = 0;
        LogLine("session", session_path + " created");
      }
      DBusMessage* reply = NewResponseReply(message, response);
      if (reply != nullptr) {
        DBusMessageIter out;
        dbus_message_iter_init_append(reply, &out);
        DBusMessageIter dict;
        dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}", &dict);
        if (response == 0) {
          AppendDictString(&dict, "session_id", session_path.c_str());
        }
        dbus_message_iter_close_container(&out, &dict);
        dbus_connection_send(conn, reply, nullptr);
        dbus_message_unref(reply);
        dbus_connection_flush(conn);
      }
      return true;
    }
    if (member == "SelectSources") {
      std::string request_handle = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected session handle");
        return true;
      }
      std::string session_path = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected app id");
        return true;
      }
      if (!dbus_message_iter_next(&iter)) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected options dictionary");
        return true;
      }
      uint32_t types = 1;
      uint32_t cursor_mode = 1;
      bool parsed = ParseOptions(&iter, &types, &cursor_mode);
      auto session = FindSession(session_path);
      std::string sender = dbus_message_get_sender(message) != nullptr
                               ? dbus_message_get_sender(message)
                               : "";
      dbus_uint32_t response = 2;
      if (session != nullptr && session->sender == sender && parsed &&
          session->state == State::kCreated && (types & 1) != 0 &&
          (cursor_mode & 1) != 0) {
        session->state = State::kSourcesSelected;
        response = 0;
      } else if (session != nullptr && session->sender == sender &&
                 parsed && session->state == State::kSourcesSelected &&
                 (types & 1) != 0 && (cursor_mode & 1) != 0) {
        response = 0;
      }
      (void)request_handle;
      DBusMessage* reply = NewResponseReply(message, response);
      if (reply != nullptr) {
        AppendEmptyResults(reply);
        dbus_connection_send(conn, reply, nullptr);
        dbus_message_unref(reply);
        dbus_connection_flush(conn);
      }
      return true;
    }
    if (member == "Start") {
      std::string request_handle = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected session handle");
        return true;
      }
      std::string session_path = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected app id");
        return true;
      }
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected parent window");
        return true;
      }
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected options dictionary");
        return true;
      }
      auto session = FindSession(session_path);
      std::string sender = dbus_message_get_sender(message) != nullptr
                               ? dbus_message_get_sender(message)
                               : "";
      auto immediateFailure = [&]() {
        DBusMessage* reply = NewResponseReply(message, 2);
        if (reply != nullptr) {
          AppendEmptyResults(reply);
          dbus_connection_send(conn, reply, nullptr);
          dbus_message_unref(reply);
          dbus_connection_flush(conn);
        }
        return true;
      };
      if (session == nullptr || session->sender != sender ||
          session->state != State::kSourcesSelected ||
          session->start_call != nullptr ||
          !IsValidObjectPath(request_handle) ||
          request_handle == "/org/freedesktop/portal/desktop" ||
          sessions.find(request_handle) != sessions.end() ||
          requests.find(request_handle) != requests.end()) {
        return immediateFailure();
      }
      std::string socket_path = CaptureSocketPath();
      if (socket_path.empty()) return immediateFailure();
      int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      if (fd < 0) return immediateFailure();
      struct sockaddr_un address {};
      address.sun_family = AF_UNIX;
      if (socket_path.size() >= sizeof(address.sun_path)) {
        ::close(fd);
        return immediateFailure();
      }
      std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
      bool connecting = false;
      bool failed = false;
      int result = ::connect(fd, reinterpret_cast<struct sockaddr*>(&address),
                             sizeof(address));
      if (result == 0) {
        if (!VerifyPeerUid(fd)) {
          failed = true;
          ::close(fd);
          fd = -1;
        } else {
          connecting = false;
        }
      } else if (errno == EINPROGRESS) {
        connecting = true;
      } else {
        failed = true;
        ::close(fd);
        fd = -1;
      }
      if (failed) return immediateFailure();
      if (!TryRegisterObjectPath(conn, request_handle, &ObjectVTable(), this)) {
        ::close(fd);
        return immediateFailure();
      }
      session->capture_fd = fd;
      session->connecting = connecting;
      session->stream_request_sent = false;
      session->stream_request_written = 0;
      session->read_buffer.clear();
      session->received_fds.clear();
      session->start_call = dbus_message_ref(message);
      session->request_path = request_handle;
      session->request_registered = true;
      session->waiting_frame = true;
      session->waiting_node = false;
      session->deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(RequestTimeoutMs());
      requests.emplace(request_handle, session_path);
      return true;
    }
    return false;
  }

  bool HandlePropertiesMessage(DBusConnection* conn, DBusMessage* message,
                               const std::string& interface_name,
                               bool session_properties) {
    const char* member_arg = dbus_message_get_member(message);
    std::string member = member_arg != nullptr ? member_arg : "";
    DBusMessageIter iter;
    if (!dbus_message_iter_init(message, &iter)) return false;
    if (member == "Set") {
      if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected interface string");
        return true;
      }
      std::string iface = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.InvalidArgs",
                      "expected property string");
        return true;
      }
      std::string property = StringArg(&iter);
      std::string expected = session_properties
                                 ? "org.freedesktop.impl.portal.Session"
                                 : "org.freedesktop.impl.portal.ScreenCast";
      if (iface != expected) {
        SendDBusError(conn, message,
                      "org.freedesktop.DBus.Error.UnknownInterface",
                      "unknown interface");
        return true;
      }
      bool known = (session_properties && property == "version") ||
                   (!session_properties &&
                    (property == "version" ||
                     property == "AvailableSourceTypes" ||
                     property == "AvailableCursorModes"));
      SendDBusError(conn, message,
                    known ? "org.freedesktop.DBus.Error.PropertyReadOnly"
                          : "org.freedesktop.DBus.Error.UnknownProperty",
                    known ? "property is read-only" : "unknown property");
      return true;
    }
    if (member == "Get") {
      if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) return false;
      std::string iface = StringArg(&iter);
      if (!dbus_message_iter_next(&iter) ||
          dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
        return false;
      }
      std::string property = StringArg(&iter);
      std::string expected = session_properties
                                 ? "org.freedesktop.impl.portal.Session"
                                 : "org.freedesktop.impl.portal.ScreenCast";
      if (iface != expected) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.UnknownInterface",
                      "unknown interface");
        return true;
      }
      DBusMessage* reply = dbus_message_new_method_return(message);
      if (reply == nullptr) return true;
      DBusMessageIter out;
      dbus_message_iter_init_append(reply, &out);
      if (session_properties && property == "version") {
        DBusMessageIter var;
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "u", &var);
        dbus_uint32_t version = 1;
        dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &version);
        dbus_message_iter_close_container(&out, &var);
      } else if (!session_properties && property == "AvailableSourceTypes") {
        DBusMessageIter var;
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "u", &var);
        dbus_uint32_t sources = 1;
        dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &sources);
        dbus_message_iter_close_container(&out, &var);
      } else if (!session_properties && property == "AvailableCursorModes") {
        DBusMessageIter var;
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "u", &var);
        dbus_uint32_t modes = 1;
        dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &modes);
        dbus_message_iter_close_container(&out, &var);
      } else if (!session_properties && property == "version") {
        DBusMessageIter var;
        dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "u", &var);
        dbus_uint32_t version = 6;
        dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &version);
        dbus_message_iter_close_container(&out, &var);
      } else {
        dbus_message_unref(reply);
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.UnknownProperty",
                      "unknown property");
        return true;
      }
      dbus_connection_send(conn, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(conn);
      return true;
    }
    if (member == "GetAll") {
      if (dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) return false;
      std::string iface = StringArg(&iter);
      DBusMessage* reply = dbus_message_new_method_return(message);
      if (reply == nullptr) return true;
      DBusMessageIter out;
      dbus_message_iter_init_append(reply, &out);
      DBusMessageIter dict;
      dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}", &dict);
      if (session_properties &&
          iface == "org.freedesktop.impl.portal.Session") {
        AppendDictUint(&dict, "version", 1);
      } else if (!session_properties &&
                 iface == "org.freedesktop.impl.portal.ScreenCast") {
        AppendDictUint(&dict, "AvailableSourceTypes", 1);
        AppendDictUint(&dict, "AvailableCursorModes", 1);
        AppendDictUint(&dict, "version", 6);
      } else if ((session_properties &&
                  iface != "org.freedesktop.impl.portal.Session") ||
                 (!session_properties &&
                  iface != "org.freedesktop.impl.portal.ScreenCast")) {
        dbus_message_iter_close_container(&out, &dict);
        dbus_message_unref(reply);
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.UnknownInterface",
                      "unknown interface");
        return true;
      }
      dbus_message_iter_close_container(&out, &dict);
      dbus_connection_send(conn, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(conn);
      return true;
    }
    (void)interface_name;
    return false;
  }

  bool HandleMainPathMessage(DBusConnection* conn, DBusMessage* message) {
    if (message == nullptr ||
        dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
      return false;
    }
    const char* path = dbus_message_get_path(message);
    if (path == nullptr || std::strcmp(path, "/org/freedesktop/portal/desktop") != 0) {
      return false;
    }
    const char* iface_arg = dbus_message_get_interface(message);
    std::string iface = iface_arg != nullptr ? iface_arg : "";
    if (iface == "org.freedesktop.impl.portal.ScreenCast" ||
        (iface.empty() &&
         std::strcmp(dbus_message_get_member(message) ? dbus_message_get_member(message) : "",
                     "CreateSession") == 0)) {
      return HandleScreenCastMethod(conn, message);
    }
    return false;
  }

  DBusHandlerResult HandleObjectMessage(DBusConnection* conn,
                                        DBusMessage* message) {
    if (message == nullptr ||
        dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
      return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }
    const char* path_arg = dbus_message_get_path(message);
    std::string path = path_arg != nullptr ? path_arg : "";
    const char* iface_arg = dbus_message_get_interface(message);
    std::string iface = iface_arg != nullptr ? iface_arg : "";
    const char* member_arg = dbus_message_get_member(message);
    std::string member = member_arg != nullptr ? member_arg : "";
    if (iface == "org.freedesktop.DBus.Peer" && member == "Ping") {
      SendEmptyMethodReturn(conn, message);
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    auto session = FindSession(path);
    if (session != nullptr) {
      std::string sender = dbus_message_get_sender(message) != nullptr
                               ? dbus_message_get_sender(message)
                               : "";
      if (sender != session->sender) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.AccessDenied",
                      "session belongs to another caller");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      if (iface == "org.freedesktop.impl.portal.Session" && member == "Close") {
        SendEmptyMethodReturn(conn, message);
        CloseSession(path, 1, false);
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      if (iface == "org.freedesktop.DBus.Properties") {
        if (HandlePropertiesMessage(conn, message, path, true)) {
          return DBUS_HANDLER_RESULT_HANDLED;
        }
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.UnknownMethod",
                      "no such property method");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      SendDBusError(conn, message, "org.freedesktop.DBus.Error.UnknownMethod",
                    "no such session method");
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    auto request = requests.find(path);
    if (request != requests.end()) {
      auto request_session = FindSession(request->second);
      if (request_session == nullptr) {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
      }
      std::string sender = dbus_message_get_sender(message) != nullptr
                               ? dbus_message_get_sender(message)
                               : "";
      if (sender != request_session->sender) {
        SendDBusError(conn, message, "org.freedesktop.DBus.Error.AccessDenied",
                      "request belongs to another caller");
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      if (iface == "org.freedesktop.impl.portal.Request" && member == "Close") {
        SendEmptyMethodReturn(conn, message);
        CloseSession(request_session->path, 1, true);
        return DBUS_HANDLER_RESULT_HANDLED;
      }
      SendDBusError(conn, message, "org.freedesktop.DBus.Error.UnknownMethod",
                    "no such request method");
      return DBUS_HANDLER_RESULT_HANDLED;
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  static DBusHandlerResult OnObjectMessageThunk(DBusConnection* conn, DBusMessage* message,
                                                void* user_data) {
    ScreencastManagerImpl* impl = static_cast<ScreencastManagerImpl*>(user_data);
    return impl->HandleObjectMessage(conn, message);
  }

  static const DBusObjectPathVTable& ObjectVTable() {
    static const DBusObjectPathVTable table = []() {
      DBusObjectPathVTable value {};
      value.message_function = &OnObjectMessageThunk;
      return value;
    }();
    return table;
  }

  void OnNameOwnerChanged(const std::string& name, const std::string& new_owner) {
    if (name.empty() || !new_owner.empty()) return;
    std::vector<std::string> to_close;
    for (const auto& entry : sessions) {
      if (entry.second->sender == name) to_close.push_back(entry.first);
    }
    for (const std::string& path : to_close) {
      CloseSession(path, 1, false);
    }
  }

  bool ReadFrameFromFd(int fd, size_t length, std::vector<uint8_t>* payload) {
    struct stat info {};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) return false;
    if (info.st_size < static_cast<off_t>(length)) return false;
    payload->assign(length, 0);
    size_t offset = 0;
    while (offset < length) {
      ssize_t count =
          ::pread(fd, payload->data() + offset, length - offset,
                  static_cast<off_t>(offset));
      if (count < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      if (count == 0) return false;
      offset += static_cast<size_t>(count);
    }
    return true;
  }

  bool ParseBufferedFrames(Session* session) {
    while (true) {
      size_t newline = session->read_buffer.find('\n');
      if (newline == std::string::npos) {
        if (session->read_buffer.size() > kMaxHeaderBytes) {
          FailSession(session, 2);
          return false;
        }
        return true;
      }
      if (newline > kMaxHeaderBytes) {
        FailSession(session, 2);
        return false;
      }
      std::string line = session->read_buffer.substr(0, newline);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::istringstream stream(line);
      std::string tag;
      stream >> tag;
      if (tag == "ERR") {
        session->read_buffer.erase(0, newline + 1);
        std::string reason;
        stream >> reason;
        if (reason == "locked" || reason == "cancelled") {
          FailSession(session, 1);
        } else {
          FailSession(session, 2);
        }
        return false;
      }
      if (tag != "OK") {
        FailSession(session, 2);
        return false;
      }
      long long width = 0;
      long long height = 0;
      long long length = 0;
      std::string extra;
      if (!(stream >> width >> height >> length) || (stream >> extra)) {
        FailSession(session, 2);
        return false;
      }
      if (width <= 0 || height <= 0 || length <= 0 ||
          width > static_cast<long long>(kMaxDimension) ||
          height > static_cast<long long>(kMaxDimension) ||
          static_cast<unsigned long long>(length) > kMaxFrameBytes) {
        FailSession(session, 2);
        return false;
      }
      if (session->received_fds.empty()) return true;
      int fd = session->received_fds.front();
      session->received_fds.pop_front();
      session->read_buffer.erase(0, newline + 1);
      std::vector<uint8_t> payload;
      bool read_ok = ReadFrameFromFd(fd, static_cast<size_t>(length), &payload);
      ::close(fd);
      if (!read_ok) {
        FailSession(session, 2);
        return false;
      }
      auto frame = std::make_shared<Frame>();
      frame->width = static_cast<uint32_t>(width);
      frame->height = static_cast<uint32_t>(height);
      if (!DecodeFrame(payload, frame->width, frame->height, &frame->pixels)) {
        FailSession(session, 2);
        return false;
      }
      session->stream_width = frame->width;
      session->stream_height = frame->height;
      ++session->frame_counter;
      if (session->producer != nullptr) {
        session->producer->PushFrame(frame);
      } else if (session->waiting_frame && session->state == State::kSourcesSelected) {
        session->waiting_frame = false;
        std::string node_name = "amelia-screencast-" +
                                std::to_string(static_cast<long long>(getpid())) +
                                "-" + std::to_string(++next_node_name);
        session->producer = std::make_unique<PipeWireProducer>(
            node_name, frame->width, frame->height, frame);
        session->waiting_node = true;
        session->node_deadline = std::chrono::steady_clock::now() +
                                 std::chrono::milliseconds(kNodeDiscoveryTimeoutMs);
      }
    }
  }

  bool ProcessSession(Session* session) {
    if (session == nullptr || session->closing) return false;
    if (session->capture_fd < 0) {
      FailSession(session, 2);
      return false;
    }
    if (session->connecting) {
      struct pollfd pfd {};
      pfd.fd = session->capture_fd;
      pfd.events = POLLOUT;
      int ready = ::poll(&pfd, 1, 0);
      if (ready < 0) {
        if (errno == EINTR) return false;
        FailSession(session, 2);
        return false;
      }
      if (ready == 0) return false;
      int socket_error = 0;
      socklen_t length = sizeof(socket_error);
      if (getsockopt(session->capture_fd, SOL_SOCKET, SO_ERROR, &socket_error,
                     &length) != 0 ||
          socket_error != 0) {
        FailSession(session, 2);
        return false;
      }
      if (!VerifyPeerUid(session->capture_fd)) {
        FailSession(session, 2);
        return false;
      }
      session->connecting = false;
    }
    if (!session->stream_request_sent) {
      static const char kRequest[] = "stream\n";
      constexpr size_t kRequestLength = sizeof(kRequest) - 1;
      while (session->stream_request_written < kRequestLength) {
        ssize_t sent = ::send(session->capture_fd,
                              kRequest + session->stream_request_written,
                              kRequestLength - session->stream_request_written,
                              MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent < 0) {
          if (errno == EINTR) continue;
          if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
          FailSession(session, 2);
          return false;
        }
        if (sent == 0) {
          FailSession(session, 2);
          return false;
        }
        session->stream_request_written += static_cast<size_t>(sent);
      }
      session->stream_request_sent = true;
    }
    for (;;) {
      char buffer[512];
      char control[CMSG_SPACE(sizeof(int)) * 4];
      struct iovec iov {};
      iov.iov_base = buffer;
      iov.iov_len = sizeof(buffer);
      struct msghdr header_message {};
      header_message.msg_iov = &iov;
      header_message.msg_iovlen = 1;
      header_message.msg_control = control;
      header_message.msg_controllen = sizeof(control);
      ssize_t received = ::recvmsg(session->capture_fd, &header_message,
                                   MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
      if (received < 0) {
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        FailSession(session, session->state == State::kStarted ? 1 : 2);
        return false;
      }
      if (received == 0) {
        if (session->state == State::kStarted) {
          CloseSession(session->path, 1, true);
        } else {
          FailSession(session, 2);
        }
        return false;
      }
      bool truncated = (header_message.msg_flags & MSG_CTRUNC) != 0;
      for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header_message);
           cmsg != nullptr; cmsg = CMSG_NXTHDR(&header_message, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
          continue;
        }
        if (cmsg->cmsg_len < CMSG_LEN(0)) continue;
        size_t payload = cmsg->cmsg_len - CMSG_LEN(0);
        size_t count = payload / sizeof(int);
        int* descriptors = reinterpret_cast<int*>(CMSG_DATA(cmsg));
        for (size_t i = 0; i < count; ++i) {
          if (descriptors[i] >= 0) {
            session->received_fds.push_back(descriptors[i]);
          }
        }
      }
      if (truncated) {
        FailSession(session, 2);
        return false;
      }
      session->read_buffer.append(buffer, static_cast<size_t>(received));
      if (!ParseBufferedFrames(session)) return false;
    }
    return true;
  }

  void Tick(DBusConnection* conn) {
    if (conn == nullptr) return;
    std::vector<std::string> paths;
    for (const auto& entry : sessions) paths.push_back(entry.first);
    auto now = std::chrono::steady_clock::now();
    for (const std::string& path : paths) {
      auto found = sessions.find(path);
      if (found == sessions.end()) continue;
      std::shared_ptr<Session> session = found->second;
      if (session->closing) continue;
      if (session->state == State::kStarted && session->producer != nullptr) {
        ProcessSession(session.get());
        if (session->closing || sessions.find(path) == sessions.end()) continue;
        if (session->producer->NodeRemoved()) {
          CloseSession(path, 1, true);
          continue;
        }
        uint32_t width = 0;
        uint32_t height = 0;
        session->producer->NegotiatedSize(&width, &height);
        if (width != 0 && height != 0 &&
            (session->stream_width != width ||
             session->stream_height != height)) {
          session->producer->RequestResize(session->stream_width,
                                           session->stream_height);
        }
        if (now - session->last_trigger >=
            std::chrono::milliseconds(kTriggerIntervalMs)) {
          session->producer->Trigger();
          session->last_trigger = now;
        }
        continue;
      }
      if (session->waiting_node && session->producer != nullptr) {
        uint32_t node_id = 0;
        uint64_t serial = 0;
        if (session->producer->Discovered(&node_id, &serial)) {
          session->state = State::kStarted;
          session->waiting_node = false;
          SendStartReply(session.get(), 0, node_id, serial,
                         session->stream_width, session->stream_height);
          continue;
        }
        if (now >= session->node_deadline) {
          FailSession(session.get(), 2);
          continue;
        }
      }
      if (session->waiting_frame && now >= session->deadline) {
        FailSession(session.get(), 2);
        continue;
      }
      if (session->capture_fd >= 0) ProcessSession(session.get());
    }
  }

  void Shutdown() {
    std::vector<std::string> paths;
    for (const auto& entry : sessions) paths.push_back(entry.first);
    for (const std::string& path : paths) {
      CloseSession(path, 2, false);
    }
    connection = nullptr;
  }
};

ScreencastManager::ScreencastManager() : impl_(std::make_unique<ScreencastManagerImpl>()) {}

ScreencastManager::~ScreencastManager() { Shutdown(); }

void ScreencastManager::SetConnection(DBusConnection* connection) {
  if (impl_) impl_->SetConnection(connection);
}

bool ScreencastManager::HandleMainPathMessage(DBusConnection* connection,
                                              DBusMessage* message) {
  if (!impl_) return false;
  return impl_->HandleMainPathMessage(connection, message);
}

DBusHandlerResult ScreencastManager::HandleObjectMessage(
    DBusConnection* connection, DBusMessage* message) {
  if (!impl_) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  return impl_->HandleObjectMessage(connection, message);
}

void ScreencastManager::OnNameOwnerChanged(const std::string& name,
                                           const std::string& new_owner) {
  if (impl_) impl_->OnNameOwnerChanged(name, new_owner);
}

void ScreencastManager::Tick(DBusConnection* connection) {
  if (impl_) impl_->Tick(connection);
}

bool ScreencastManager::HasActiveSessions() const {
  return impl_ && !impl_->sessions.empty();
}

void ScreencastManager::Shutdown() {
  if (impl_) impl_->Shutdown();
}

}
