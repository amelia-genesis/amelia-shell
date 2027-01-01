#include "portal.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace ash {
namespace {

constexpr size_t kMaxScreenshotHeaderBytes = 128;
constexpr size_t kMaxScreenshotImageBytes = 64 * 1024 * 1024;
constexpr size_t kMaxRetainedScreenshots = 16;
constexpr size_t kMaxInhibitorsPerApp = 16;
constexpr size_t kMaxInhibitorsTotal = 64;

constexpr dbus_uint32_t kInhibitLogout = 1;
constexpr dbus_uint32_t kInhibitUserSwitch = 2;
constexpr dbus_uint32_t kInhibitSuspend = 4;
constexpr dbus_uint32_t kInhibitIdle = 8;
constexpr dbus_uint32_t kInhibitAllFlags =
    kInhibitLogout | kInhibitUserSwitch | kInhibitSuspend | kInhibitIdle;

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

bool MatchesNamespacePattern(const std::string& pattern,
                             const std::string& ns) {
  if (pattern.empty() || pattern == "*" || pattern == ns) return true;
  if (pattern.size() >= 2 && pattern.compare(pattern.size() - 2, 2, ".*") == 0) {
    std::string prefix = pattern.substr(0, pattern.size() - 1);
    return ns.compare(0, prefix.size(), prefix) == 0;
  }
  return false;
}

void SendDBusError(DBusConnection* connection,
                   DBusMessage* message,
                   const char* error_name,
                   const char* text) {
  if (connection == nullptr || message == nullptr) return;
  DBusMessage* error = dbus_message_new_error(message, error_name, text);
  if (error != nullptr) {
    dbus_connection_send(connection, error, nullptr);
    dbus_message_unref(error);
  }
  dbus_connection_flush(connection);
}

void SendEmptyReply(DBusConnection* connection, DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return;
  DBusMessage* reply = dbus_message_new_method_return(message);
  if (reply != nullptr) {
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
  }
  dbus_connection_flush(connection);
}

void AppendDictEntry(DBusMessageIter* dict,
                     const char* key,
                     const Variant& value) {
  const char* sig = VariantTypeSignature(value);
  if (sig == nullptr) return;
  DBusMessageIter entry;
  dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
  DBusMessageIter variant;
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, sig, &variant);
  AppendVariantValue(&variant, value);
  dbus_message_iter_close_container(&entry, &variant);
  dbus_message_iter_close_container(dict, &entry);
}

DBusMessage* BuildScreenshotReply(DBusMessage* call,
                                  dbus_uint32_t response,
                                  const std::string& uri) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return nullptr;
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &response);
  DBusMessageIter dict;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
  if (response == PortalDaemon::kResponseSuccess && !uri.empty()) {
    AppendDictEntry(&dict, "uri", Variant::String(uri));
  }
  dbus_message_iter_close_container(&iter, &dict);
  return reply;
}

DBusMessage* BuildPickColorReply(DBusMessage* call,
                                 dbus_uint32_t response,
                                 double r,
                                 double g,
                                 double b) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return nullptr;
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &response);
  DBusMessageIter dict;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
  if (response == PortalDaemon::kResponseSuccess) {
    AppendDictEntry(&dict, "color", Variant::DoubleTuple3(r, g, b));
  }
  dbus_message_iter_close_container(&iter, &dict);
  return reply;
}

DBusMessage* BuildWallpaperReply(DBusMessage* call, dbus_uint32_t response) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return nullptr;
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &response);
  return reply;
}

std::string PercentEncodePath(const std::string& path) {
  static const char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : path) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '_' ||
        c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0f]);
    }
  }
  return out;
}

bool ValidateOptionsDict(DBusMessageIter* iter,
                         std::string* set_on_out,
                         bool* show_preview_out,
                         std::string* reason_out) {
  if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_ARRAY ||
      dbus_message_iter_get_element_type(iter) != DBUS_TYPE_DICT_ENTRY) {
    return false;
  }
  DBusMessageIter options;
  dbus_message_iter_recurse(iter, &options);
  while (dbus_message_iter_get_arg_type(&options) != DBUS_TYPE_INVALID) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&options, &entry);
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) {
      return false;
    }
    const char* key_arg = nullptr;
    dbus_message_iter_get_basic(&entry, &key_arg);
    std::string key = key_arg != nullptr ? key_arg : "";
    if (!dbus_message_iter_next(&entry) ||
        dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
      return false;
    }
    DBusMessageIter var;
    dbus_message_iter_recurse(&entry, &var);
    int vtype = dbus_message_iter_get_arg_type(&var);
    if (set_on_out != nullptr && key == "set-on" && vtype == DBUS_TYPE_STRING) {
      const char* s = nullptr;
      dbus_message_iter_get_basic(&var, &s);
      if (s != nullptr) *set_on_out = s;
    } else if (show_preview_out != nullptr && key == "show-preview" &&
               vtype == DBUS_TYPE_BOOLEAN) {
      dbus_bool_t b = 1;
      dbus_message_iter_get_basic(&var, &b);
      *show_preview_out = (b != 0);
    } else if (reason_out != nullptr && key == "reason" &&
               vtype == DBUS_TYPE_STRING) {
      const char* s = nullptr;
      dbus_message_iter_get_basic(&var, &s);
      if (s != nullptr) *reason_out = s;
    }
    dbus_message_iter_next(&options);
  }
  return true;
}

std::string LogindServiceName() {
#ifdef AMELIA_PORTAL_TESTING
  const char* env = std::getenv("AMELIA_PORTAL_LOGIND_SERVICE");
  if (env != nullptr && env[0] != '\0') return env;
#endif
  return "org.freedesktop.login1";
}

std::string LogindObjectPath() {
#ifdef AMELIA_PORTAL_TESTING
  const char* env = std::getenv("AMELIA_PORTAL_LOGIND_PATH");
  if (env != nullptr && IsValidObjectPath(env)) return env;
#endif
  return "/org/freedesktop/login1";
}

std::string LogindManagerInterface() {
  return "org.freedesktop.login1.Manager";
}

DBusHandlerResult OnRequestMessage(DBusConnection* connection,
                                   DBusMessage* message,
                                   void* user_data) {
  PortalDaemon* daemon = static_cast<PortalDaemon*>(user_data);
  return daemon->HandleRequestMessage(connection, message);
}

const DBusObjectPathVTable& RequestVTable() {
  static DBusObjectPathVTable table = []() {
    DBusObjectPathVTable value{};
    value.message_function = &OnRequestMessage;
    return value;
  }();
  return table;
}

void LogCompletion(const std::string& handle, dbus_uint32_t response) {
  std::fprintf(stderr,
               "xdg-desktop-portal-ash: request %s completed response=%u\n",
               handle.c_str(), static_cast<unsigned int>(response));
  std::fflush(stderr);
}

}

const char PortalDaemon::kBusName[] = "org.freedesktop.impl.portal.desktop.ash";
const char PortalDaemon::kObjectPath[] = "/org/freedesktop/portal/desktop";
const char PortalDaemon::kInterfaceSettings[] =
    "org.freedesktop.impl.portal.Settings";
const char PortalDaemon::kInterfaceScreenshot[] =
    "org.freedesktop.impl.portal.Screenshot";
const char PortalDaemon::kInterfaceScreenCast[] =
    "org.freedesktop.impl.portal.ScreenCast";
const char PortalDaemon::kInterfaceInhibit[] =
    "org.freedesktop.impl.portal.Inhibit";
const char PortalDaemon::kInterfaceWallpaper[] =
    "org.freedesktop.impl.portal.Wallpaper";
const char PortalDaemon::kAppearanceNamespace[] = "org.freedesktop.appearance";
const char PortalDaemon::kPortalBridgeService[] = "org.amelia.Shell.PortalBridge";
const char PortalDaemon::kPortalBridgePath[] = "/org/amelia/Shell/PortalBridge";
const char PortalDaemon::kPortalBridgeInterface[] =
    "org.amelia.Shell.PortalBridge";

Variant Variant::Uint32(dbus_uint32_t value) {
  Variant v;
  v.kind = kUint32;
  v.uint_value = value;
  return v;
}

Variant Variant::String(std::string value) {
  Variant v;
  v.kind = kString;
  v.string_value = std::move(value);
  return v;
}

Variant Variant::Bool(bool value) {
  Variant v;
  v.kind = kBool;
  v.uint_value = value ? 1 : 0;
  return v;
}

Variant Variant::DoubleArray(std::vector<double> value) {
  Variant v;
  v.kind = kDoubleArray;
  v.double_array = std::move(value);
  return v;
}

Variant Variant::DoubleTuple3(double r, double g, double b) {
  Variant v;
  v.kind = kDoubleTuple3;
  v.double_array = {r, g, b};
  return v;
}

Variant Variant::StringArray(std::vector<std::string> value) {
  Variant v;
  v.kind = kStringArray;
  v.string_array = std::move(value);
  return v;
}

std::string Variant::ToDebugString() const {
  char buf[64];
  switch (kind) {
    case kEmpty:
      return "(empty)";
    case kUint32:
      std::snprintf(buf, sizeof(buf), "%u",
                    static_cast<unsigned int>(uint_value));
      return buf;
    case kString:
      return "'" + string_value + "'";
    case kBool:
      return uint_value ? "true" : "false";
    case kDoubleArray:
    case kDoubleTuple3: {
      std::string out = kind == kDoubleTuple3 ? "(" : "[";
      for (size_t i = 0; i < double_array.size(); ++i) {
        if (i != 0) out += ", ";
        std::snprintf(buf, sizeof(buf), "%.2f", double_array[i]);
        out += buf;
      }
      return out + (kind == kDoubleTuple3 ? ")" : "]");
    }
    case kStringArray: {
      std::string out = "[";
      for (size_t i = 0; i < string_array.size(); ++i) {
        if (i != 0) out += ", ";
        out += "'" + string_array[i] + "'";
      }
      return out + "]";
    }
  }
  return "(unknown)";
}

const char* VariantTypeSignature(const Variant& value) {
  switch (value.kind) {
    case Variant::kEmpty:
      return nullptr;
    case Variant::kUint32:
      return "u";
    case Variant::kString:
      return "s";
    case Variant::kBool:
      return "b";
    case Variant::kDoubleArray:
      return "ad";
    case Variant::kDoubleTuple3:
      return "(ddd)";
    case Variant::kStringArray:
      return "as";
  }
  return nullptr;
}

void AppendVariantValue(DBusMessageIter* parent, const Variant& value) {
  switch (value.kind) {
    case Variant::kEmpty:
      break;
    case Variant::kUint32:
      dbus_message_iter_append_basic(parent, DBUS_TYPE_UINT32, &value.uint_value);
      break;
    case Variant::kString: {
      const char* s = value.string_value.c_str();
      dbus_message_iter_append_basic(parent, DBUS_TYPE_STRING, &s);
      break;
    }
    case Variant::kBool: {
      dbus_bool_t b = (value.uint_value != 0);
      dbus_message_iter_append_basic(parent, DBUS_TYPE_BOOLEAN, &b);
      break;
    }
    case Variant::kDoubleArray: {
      DBusMessageIter arr;
      dbus_message_iter_open_container(parent, DBUS_TYPE_ARRAY, "d", &arr);
      for (double d : value.double_array) {
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_DOUBLE, &d);
      }
      dbus_message_iter_close_container(parent, &arr);
      break;
    }
    case Variant::kDoubleTuple3: {
      DBusMessageIter st;
      dbus_message_iter_open_container(parent, DBUS_TYPE_STRUCT, nullptr, &st);
      double r = value.double_array.size() > 0 ? value.double_array[0] : 0.10;
      double g = value.double_array.size() > 1 ? value.double_array[1] : 0.45;
      double b = value.double_array.size() > 2 ? value.double_array[2] : 0.91;
      dbus_message_iter_append_basic(&st, DBUS_TYPE_DOUBLE, &r);
      dbus_message_iter_append_basic(&st, DBUS_TYPE_DOUBLE, &g);
      dbus_message_iter_append_basic(&st, DBUS_TYPE_DOUBLE, &b);
      dbus_message_iter_close_container(parent, &st);
      break;
    }
    case Variant::kStringArray: {
      DBusMessageIter arr;
      dbus_message_iter_open_container(parent, DBUS_TYPE_ARRAY, "s", &arr);
      for (const std::string& s : value.string_array) {
        const char* p = s.c_str();
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &p);
      }
      dbus_message_iter_close_container(parent, &arr);
      break;
    }
  }
}

PortalDaemon::~PortalDaemon() { Shutdown(); }

void PortalDaemon::Initialize() {}

void PortalDaemon::SetConnection(DBusConnection* connection) {
  connection_ = connection;
  if (connection_ != nullptr) {
    QueryBridgeOwner();
    QueryBridgeAppearance();
  }
}

void PortalDaemon::SetSystemConnection(DBusConnection* system_connection) {
  system_connection_ = system_connection;
  system_connection_owned_ = false;
  system_connect_attempted_ = (system_connection != nullptr);
  ++system_connection_generation_;
}

void PortalDaemon::SetSystemConnectionWillCloseCallback(
    std::function<void(DBusConnection*)> callback) {
  system_conn_will_close_ = std::move(callback);
}

void PortalDaemon::EnsureSystemConnection() {
  if (system_connection_ != nullptr &&
      dbus_connection_get_is_connected(system_connection_)) {
    return;
  }
  if (system_connection_ != nullptr && system_conn_will_close_) {
    system_conn_will_close_(system_connection_);
  }
  if (system_connection_owned_ && system_connection_ != nullptr) {
    dbus_connection_close(system_connection_);
    dbus_connection_unref(system_connection_);
  }
  system_connection_ = nullptr;
  system_connection_owned_ = false;
  system_connect_attempted_ = true;
  DBusError err;
  dbus_error_init(&err);
  const char* custom_addr = nullptr;
#ifdef AMELIA_PORTAL_TESTING
  custom_addr = std::getenv("AMELIA_PORTAL_SYSTEM_BUS_ADDRESS");
#endif
  if (custom_addr == nullptr || custom_addr[0] == '\0') {
    custom_addr = std::getenv("DBUS_SYSTEM_BUS_ADDRESS");
  }
  DBusConnection* conn = nullptr;
  if (custom_addr != nullptr && custom_addr[0] != '\0') {
    conn = dbus_connection_open_private(custom_addr, &err);
    if (conn != nullptr && !dbus_bus_register(conn, &err)) {
      dbus_connection_close(conn);
      dbus_connection_unref(conn);
      conn = nullptr;
    }
  } else {
    conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
  }
  if (dbus_error_is_set(&err)) {
    dbus_error_free(&err);
  }
  if (conn != nullptr) {
    dbus_connection_set_exit_on_disconnect(conn, 0);
    system_connection_ = conn;
    system_connection_owned_ = true;
    ++system_connection_generation_;
  }
}

void PortalDaemon::CancelPendingTag(PendingCallTag* tag) {
  if (tag != nullptr) {
    tag->cancelled = true;
    tag->self = nullptr;
  }
}

void PortalDaemon::Shutdown() {
  if (bridge_owner_tag_ != nullptr) {
    CancelPendingTag(bridge_owner_tag_);
    bridge_owner_tag_ = nullptr;
  }
  if (bridge_owner_pending_ != nullptr) {
    dbus_pending_call_cancel(bridge_owner_pending_);
    dbus_pending_call_unref(bridge_owner_pending_);
    bridge_owner_pending_ = nullptr;
  }
  portal_bridge_owner_.clear();
  if (appearance_tag_ != nullptr) {
    CancelPendingTag(appearance_tag_);
    appearance_tag_ = nullptr;
  }
  if (appearance_pending_ != nullptr) {
    dbus_pending_call_cancel(appearance_pending_);
    dbus_pending_call_unref(appearance_pending_);
    appearance_pending_ = nullptr;
  }

  std::vector<std::string> screenshot_handles;
  for (const auto& entry : screenshot_requests_) {
    screenshot_handles.push_back(entry.first);
  }
  for (const std::string& handle : screenshot_handles) {
    FinishScreenshotRequest(connection_, handle, kResponseFailure, "");
  }

  std::vector<std::string> bridge_handles;
  for (const auto& entry : bridge_requests_) {
    bridge_handles.push_back(entry.first);
  }
  for (const std::string& handle : bridge_handles) {
    SendBridgeCancel(handle);
    FinishBridgeRequest(handle, kResponseFailure, 0.0, 0.0, 0.0);
  }

  std::vector<std::string> inhibit_handles;
  for (const auto& entry : inhibit_requests_) {
    inhibit_handles.push_back(entry.first);
  }
  for (const std::string& handle : inhibit_handles) {
    FinishInhibitRequest(handle);
  }

  for (auto& entry : logind_locks_) {
    if (entry.second.pending_tag != nullptr) {
      CancelPendingTag(entry.second.pending_tag);
      entry.second.pending_tag = nullptr;
    }
    if (entry.second.pending != nullptr) {
      dbus_pending_call_cancel(entry.second.pending);
      dbus_pending_call_unref(entry.second.pending);
      entry.second.pending = nullptr;
    }
    if (entry.second.fd >= 0) {
      ::close(entry.second.fd);
      entry.second.fd = -1;
    }
  }
  logind_locks_.clear();

  if (system_connection_owned_ && system_connection_ != nullptr) {
    dbus_connection_close(system_connection_);
    dbus_connection_unref(system_connection_);
  }
  system_connection_ = nullptr;
  system_connection_owned_ = false;
  connection_ = nullptr;
}

std::string PortalDaemon::CaptureSocketPath() {
#ifdef AMELIA_PORTAL_TESTING
  const char* socket_path = std::getenv("AMELIA_PORTAL_CAPTURE_SOCKET");
  if (socket_path != nullptr && socket_path[0] == '/') {
    return socket_path;
  }
#endif
  const char* session_dir = std::getenv("AMELIA_SESSION_DIR");
  if (session_dir == nullptr || session_dir[0] != '/') {
    return "";
  }
  return std::string(session_dir) + "/capture.sock";
}

int PortalDaemon::RequestTimeoutMs() {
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

void PortalDaemon::ApplyAppearance(dbus_uint32_t color_scheme,
                                   double r,
                                   double g,
                                   double b,
                                   dbus_uint32_t contrast,
                                   bool emit_signals) {
  const dbus_uint32_t clamped_scheme =
      (color_scheme == 1 || color_scheme == 2) ? color_scheme : 0;
  const dbus_uint32_t clamped_contrast = contrast == 1 ? 1 : 0;
  const double clamped_r =
      std::isfinite(r) ? std::clamp(r, 0.0, 1.0) : accent_r_;
  const double clamped_g =
      std::isfinite(g) ? std::clamp(g, 0.0, 1.0) : accent_g_;
  const double clamped_b =
      std::isfinite(b) ? std::clamp(b, 0.0, 1.0) : accent_b_;

  const bool scheme_changed = clamped_scheme != color_scheme_;
  const bool accent_changed = clamped_r != accent_r_ ||
                              clamped_g != accent_g_ ||
                              clamped_b != accent_b_;
  const bool contrast_changed = clamped_contrast != contrast_;

  color_scheme_ = clamped_scheme;
  accent_r_ = clamped_r;
  accent_g_ = clamped_g;
  accent_b_ = clamped_b;
  contrast_ = clamped_contrast;

  if (!emit_signals) return;
  if (scheme_changed) {
    EmitSettingChanged(kAppearanceNamespace, "color-scheme",
                       Variant::Uint32(color_scheme_));
  }
  if (accent_changed) {
    EmitSettingChanged(kAppearanceNamespace, "accent-color",
                       accent_color_variant());
  }
  if (contrast_changed) {
    EmitSettingChanged(kAppearanceNamespace, "contrast",
                       Variant::Uint32(contrast_));
  }
}

void PortalDaemon::QueryBridgeAppearance() {
  if (connection_ == nullptr || !dbus_connection_get_is_connected(connection_)) {
    return;
  }
  if (appearance_tag_ != nullptr) {
    CancelPendingTag(appearance_tag_);
    appearance_tag_ = nullptr;
  }
  if (appearance_pending_ != nullptr) {
    dbus_pending_call_cancel(appearance_pending_);
    dbus_pending_call_unref(appearance_pending_);
    appearance_pending_ = nullptr;
  }
  DBusMessage* call = dbus_message_new_method_call(
      kPortalBridgeService, kPortalBridgePath, kPortalBridgeInterface,
      "GetAppearance");
  if (call == nullptr) return;
  DBusPendingCall* pending = nullptr;
  if (!dbus_connection_send_with_reply(connection_, call, &pending, 2000) ||
      pending == nullptr) {
    dbus_message_unref(call);
    return;
  }
  dbus_message_unref(call);
  auto* tag = new PendingCallTag();
  tag->self = this;
  tag->is_appearance = true;
  appearance_tag_ = tag;
  appearance_pending_ = pending;
  dbus_pending_call_set_notify(
      pending, &PortalDaemon::OnGetAppearanceReply, tag,
      [](void* data) { delete static_cast<PendingCallTag*>(data); });
}

void PortalDaemon::OnGetAppearanceReply(DBusPendingCall* pending,
                                        void* user_data) {
  auto* tag = static_cast<PendingCallTag*>(user_data);
  if (tag == nullptr || tag->cancelled || tag->self == nullptr) return;
  PortalDaemon* self = tag->self;
  if (self->appearance_tag_ == tag) {
    self->appearance_tag_ = nullptr;
  }
  DBusMessage* reply = dbus_pending_call_steal_reply(pending);
  if (self->appearance_pending_ == pending) {
    dbus_pending_call_unref(self->appearance_pending_);
    self->appearance_pending_ = nullptr;
  }
  if (reply == nullptr) return;
  if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
    dbus_uint32_t scheme = 2;
    double r = 0.10, g = 0.45, b = 0.91;
    dbus_uint32_t contrast = 0;
    if (dbus_message_get_args(reply, nullptr, DBUS_TYPE_UINT32, &scheme,
                              DBUS_TYPE_DOUBLE, &r, DBUS_TYPE_DOUBLE, &g,
                              DBUS_TYPE_DOUBLE, &b, DBUS_TYPE_UINT32, &contrast,
                              DBUS_TYPE_INVALID)) {
      self->ApplyAppearance(scheme, r, g, b, contrast, true);
    }
  }
  dbus_message_unref(reply);
}

void PortalDaemon::QueryBridgeOwner() {
  if (connection_ == nullptr || !dbus_connection_get_is_connected(connection_)) {
    return;
  }
  if (bridge_owner_tag_ != nullptr) {
    CancelPendingTag(bridge_owner_tag_);
    bridge_owner_tag_ = nullptr;
  }
  if (bridge_owner_pending_ != nullptr) {
    dbus_pending_call_cancel(bridge_owner_pending_);
    dbus_pending_call_unref(bridge_owner_pending_);
    bridge_owner_pending_ = nullptr;
  }
  DBusMessage* call = dbus_message_new_method_call(
      "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
      "GetNameOwner");
  if (call == nullptr) return;
  const char* name_c = kPortalBridgeService;
  dbus_message_append_args(call, DBUS_TYPE_STRING, &name_c, DBUS_TYPE_INVALID);
  DBusPendingCall* pending = nullptr;
  if (!dbus_connection_send_with_reply(connection_, call, &pending, 2000) ||
      pending == nullptr) {
    dbus_message_unref(call);
    return;
  }
  dbus_message_unref(call);
  auto* tag = new PendingCallTag();
  tag->self = this;
  bridge_owner_tag_ = tag;
  bridge_owner_pending_ = pending;
  dbus_pending_call_set_notify(
      pending, &PortalDaemon::OnGetBridgeOwnerReply, tag,
      [](void* data) { delete static_cast<PendingCallTag*>(data); });
}

void PortalDaemon::OnGetBridgeOwnerReply(DBusPendingCall* pending,
                                         void* user_data) {
  auto* tag = static_cast<PendingCallTag*>(user_data);
  if (tag == nullptr || tag->cancelled || tag->self == nullptr) return;
  PortalDaemon* self = tag->self;
  if (self->bridge_owner_tag_ == tag) {
    self->bridge_owner_tag_ = nullptr;
  }
  DBusMessage* reply = dbus_pending_call_steal_reply(pending);
  if (self->bridge_owner_pending_ == pending) {
    dbus_pending_call_unref(self->bridge_owner_pending_);
    self->bridge_owner_pending_ = nullptr;
  }
  if (reply == nullptr) return;
  if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
    const char* owner = nullptr;
    if (dbus_message_get_args(reply, nullptr, DBUS_TYPE_STRING, &owner,
                              DBUS_TYPE_INVALID) &&
        owner != nullptr && owner[0] != '\0') {
      self->portal_bridge_owner_ = owner;
    }
  }
  dbus_message_unref(reply);
}

void PortalDaemon::OnAppearanceChangedSignal(DBusMessage* message) {
  if (message == nullptr) return;
  const char* path = dbus_message_get_path(message);
  if (path == nullptr || std::strcmp(path, kPortalBridgePath) != 0) {
    return;
  }
  const char* sender = dbus_message_get_sender(message);
  if (sender == nullptr || sender[0] == '\0') {
    return;
  }
  if (!portal_bridge_owner_.empty() && portal_bridge_owner_ != sender) {
    return;
  }
  if (portal_bridge_owner_.empty() &&
      std::strcmp(sender, kPortalBridgeService) != 0) {
    return;
  }
  dbus_uint32_t scheme = 2;
  double r = 0.10, g = 0.45, b = 0.91;
  dbus_uint32_t contrast = 0;
  if (dbus_message_get_args(message, nullptr, DBUS_TYPE_UINT32, &scheme,
                            DBUS_TYPE_DOUBLE, &r, DBUS_TYPE_DOUBLE, &g,
                            DBUS_TYPE_DOUBLE, &b, DBUS_TYPE_UINT32, &contrast,
                            DBUS_TYPE_INVALID)) {
    ApplyAppearance(scheme, r, g, b, contrast, true);
  }
}

void PortalDaemon::EmitSettingChanged(const std::string& namespace_name,
                                      const std::string& key,
                                      const Variant& value) {
  if (connection_ == nullptr || !dbus_connection_get_is_connected(connection_)) {
    return;
  }
  const char* sig = VariantTypeSignature(value);
  if (sig == nullptr) return;
  DBusMessage* msg =
      dbus_message_new_signal(kObjectPath, kInterfaceSettings, "SettingChanged");
  if (msg == nullptr) return;
  DBusMessageIter iter;
  dbus_message_iter_init_append(msg, &iter);
  const char* ns = namespace_name.c_str();
  const char* k = key.c_str();
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &ns);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &k);
  DBusMessageIter var;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, sig, &var);
  AppendVariantValue(&var, value);
  dbus_message_iter_close_container(&iter, &var);
  dbus_connection_send(connection_, msg, nullptr);
  dbus_message_unref(msg);
  dbus_connection_flush(connection_);
}

Variant PortalDaemon::accent_color_variant() const {
  return Variant::DoubleTuple3(accent_r_, accent_g_, accent_b_);
}

Variant PortalDaemon::SettingsRead(const std::string& ns,
                                   const std::string& key) const {
  if (ns == kAppearanceNamespace) {
    if (key == "color-scheme") return Variant::Uint32(color_scheme_);
    if (key == "accent-color") return accent_color_variant();
    if (key == "contrast") return Variant::Uint32(contrast_);
  }
  return Variant();
}

std::map<std::string, Dict> PortalDaemon::SettingsReadAll(
    const std::vector<std::string>& namespaces) const {
  std::map<std::string, Dict> out;
  bool match_appearance = namespaces.empty();
  for (const std::string& pattern : namespaces) {
    if (MatchesNamespacePattern(pattern, kAppearanceNamespace)) {
      match_appearance = true;
      break;
    }
  }
  if (match_appearance) {
    Dict dict;
    dict["color-scheme"] = Variant::Uint32(color_scheme_);
    dict["accent-color"] = accent_color_variant();
    dict["contrast"] = Variant::Uint32(contrast_);
    out[kAppearanceNamespace] = std::move(dict);
  }
  return out;
}

bool PortalDaemon::HandleSettingsMethod(DBusConnection* connection,
                                        DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return false;
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, kInterfaceSettings) != 0) {
    return false;
  }
  if (std::strcmp(member, "Read") == 0 ||
      std::strcmp(member, "ReadOne") == 0) {
    const char* ns_arg = nullptr;
    const char* key_arg = nullptr;
    if (!dbus_message_get_args(message, nullptr, DBUS_TYPE_STRING, &ns_arg,
                               DBUS_TYPE_STRING, &key_arg, DBUS_TYPE_INVALID) ||
        ns_arg == nullptr || key_arg == nullptr) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "expected namespace and key strings");
      return true;
    }
    Variant value = SettingsRead(ns_arg, key_arg);
    const char* sig = VariantTypeSignature(value);
    if (sig == nullptr) {
      SendDBusError(connection, message, "org.freedesktop.portal.Error.NotFound",
                    "Requested setting not found");
      return true;
    }
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (reply != nullptr) {
      DBusMessageIter out;
      dbus_message_iter_init_append(reply, &out);
      DBusMessageIter var;
      dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, sig, &var);
      AppendVariantValue(&var, value);
      dbus_message_iter_close_container(&out, &var);
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    return true;
  }
  if (std::strcmp(member, "ReadAll") == 0) {
    DBusMessageIter iter;
    std::vector<std::string> namespaces;
    if (!dbus_message_iter_init(message, &iter) ||
        dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY ||
        dbus_message_iter_get_element_type(&iter) != DBUS_TYPE_STRING) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "expected namespaces string array");
      return true;
    }
    DBusMessageIter arr;
    dbus_message_iter_recurse(&iter, &arr);
    while (dbus_message_iter_get_arg_type(&arr) != DBUS_TYPE_INVALID) {
      const char* s = nullptr;
      dbus_message_iter_get_basic(&arr, &s);
      if (s != nullptr) namespaces.emplace_back(s);
      dbus_message_iter_next(&arr);
    }
    if (dbus_message_iter_next(&iter) &&
        dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "unexpected trailing arguments");
      return true;
    }
    auto values = SettingsReadAll(namespaces);
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (reply != nullptr) {
      DBusMessageIter out;
      dbus_message_iter_init_append(reply, &out);
      DBusMessageIter outer;
      dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sa{sv}}",
                                       &outer);
      for (const auto& ns_entry : values) {
        DBusMessageIter entry;
        dbus_message_iter_open_container(&outer, DBUS_TYPE_DICT_ENTRY, nullptr,
                                         &entry);
        const char* ns_c = ns_entry.first.c_str();
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &ns_c);
        DBusMessageIter inner;
        dbus_message_iter_open_container(&entry, DBUS_TYPE_ARRAY, "{sv}",
                                         &inner);
        for (const auto& kv : ns_entry.second) {
          AppendDictEntry(&inner, kv.first.c_str(), kv.second);
        }
        dbus_message_iter_close_container(&entry, &inner);
        dbus_message_iter_close_container(&outer, &entry);
      }
      dbus_message_iter_close_container(&out, &outer);
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    return true;
  }
  return false;
}

bool PortalDaemon::HandlePropertiesMessage(DBusConnection* connection,
                                           DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return false;
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, "org.freedesktop.DBus.Properties") != 0) {
    return false;
  }
  auto version_for = [&](const std::string& target) -> dbus_uint32_t {
    if (target == kInterfaceScreenCast) return 6;
    if (target == kInterfaceSettings) return 2;
    if (target == kInterfaceScreenshot) return 2;
    if (target == kInterfaceWallpaper) return 1;
    if (target == kInterfaceInhibit) return 1;
    return 0;
  };
  if (std::strcmp(member, "Get") == 0) {
    const char* target_arg = nullptr;
    const char* prop_arg = nullptr;
    if (!dbus_message_get_args(message, nullptr, DBUS_TYPE_STRING, &target_arg,
                               DBUS_TYPE_STRING, &prop_arg, DBUS_TYPE_INVALID) ||
        target_arg == nullptr || prop_arg == nullptr) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "expected interface and property strings");
      return true;
    }
    std::string target = target_arg;
    std::string prop = prop_arg;
    dbus_uint32_t version = version_for(target);
    if (version == 0) {
      SendDBusError(connection, message,
                    "org.freedesktop.DBus.Error.UnknownInterface",
                    "unknown interface");
      return true;
    }
    dbus_uint32_t value = 0;
    if (prop == "version") {
      value = version;
    } else if (target == kInterfaceScreenCast &&
               (prop == "AvailableSourceTypes" ||
                prop == "AvailableCursorModes")) {
      value = 1;
    } else {
      SendDBusError(connection, message,
                    "org.freedesktop.DBus.Error.UnknownProperty",
                    "unknown property");
      return true;
    }
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (reply != nullptr) {
      DBusMessageIter out;
      dbus_message_iter_init_append(reply, &out);
      DBusMessageIter var;
      dbus_message_iter_open_container(&out, DBUS_TYPE_VARIANT, "u", &var);
      dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &value);
      dbus_message_iter_close_container(&out, &var);
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    return true;
  }
  if (std::strcmp(member, "GetAll") == 0) {
    const char* target_arg = nullptr;
    if (!dbus_message_get_args(message, nullptr, DBUS_TYPE_STRING, &target_arg,
                               DBUS_TYPE_INVALID) ||
        target_arg == nullptr) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "expected interface string");
      return true;
    }
    std::string target = target_arg;
    dbus_uint32_t version = version_for(target);
    if (version == 0) {
      SendDBusError(connection, message,
                    "org.freedesktop.DBus.Error.UnknownInterface",
                    "unknown interface");
      return true;
    }
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (reply != nullptr) {
      DBusMessageIter out;
      dbus_message_iter_init_append(reply, &out);
      DBusMessageIter dict;
      dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}", &dict);
      AppendDictEntry(&dict, "version", Variant::Uint32(version));
      if (target == kInterfaceScreenCast) {
        AppendDictEntry(&dict, "AvailableSourceTypes", Variant::Uint32(1));
        AppendDictEntry(&dict, "AvailableCursorModes", Variant::Uint32(1));
      }
      dbus_message_iter_close_container(&out, &dict);
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    return true;
  }
  if (std::strcmp(member, "Set") == 0) {
    DBusMessageIter iter;
    if (!dbus_message_iter_init(message, &iter) ||
        dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "expected interface string");
      return true;
    }
    const char* target_arg = nullptr;
    dbus_message_iter_get_basic(&iter, &target_arg);
    std::string target = target_arg != nullptr ? target_arg : "";
    if (!dbus_message_iter_next(&iter) ||
        dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
      SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                    "expected property string");
      return true;
    }
    const char* prop_arg = nullptr;
    dbus_message_iter_get_basic(&iter, &prop_arg);
    std::string prop = prop_arg != nullptr ? prop_arg : "";
    if (version_for(target) == 0) {
      SendDBusError(connection, message,
                    "org.freedesktop.DBus.Error.UnknownInterface",
                    "unknown interface");
      return true;
    }
    bool known = prop == "version" ||
                 (target == kInterfaceScreenCast &&
                  (prop == "AvailableSourceTypes" ||
                   prop == "AvailableCursorModes"));
    SendDBusError(connection, message,
                  known ? "org.freedesktop.DBus.Error.PropertyReadOnly"
                        : "org.freedesktop.DBus.Error.UnknownProperty",
                  known ? "property is read-only" : "unknown property");
    return true;
  }
  return false;
}

void PortalDaemon::ReplyScreenshotImmediately(DBusConnection* connection,
                                              DBusMessage* message,
                                              const std::string& handle,
                                              dbus_uint32_t response) {
  if (connection == nullptr || message == nullptr) return;
  DBusMessage* reply = BuildScreenshotReply(message, response, "");
  if (reply != nullptr) {
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
  }
  dbus_connection_flush(connection);
  LogCompletion(handle, response);
}

bool PortalDaemon::HandleScreenshotMethod(DBusConnection* connection,
                                          DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return false;
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, kInterfaceScreenshot) != 0 ||
      std::strcmp(member, "Screenshot") != 0) {
    return false;
  }
  std::string socket_path = CaptureSocketPath();

  auto reject = [&](const char* text) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                  text);
    return true;
  };

  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
    return reject("expected object path handle");
  }
  const char* arg = nullptr;
  dbus_message_iter_get_basic(&iter, &arg);
  std::string handle = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected app_id string");
  }
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected parent_window string");
  }
  if (!dbus_message_iter_next(&iter) ||
      !ValidateOptionsDict(&iter, nullptr, nullptr, nullptr)) {
    return reject("expected options dictionary");
  }
  if (dbus_message_iter_next(&iter) &&
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
    return reject("unexpected trailing arguments");
  }
  if (!IsValidObjectPath(handle) || handle == kObjectPath ||
      screenshot_requests_.count(handle) > 0 ||
      bridge_requests_.count(handle) > 0 ||
      inhibit_requests_.count(handle) > 0) {
    return reject("invalid or duplicate request handle");
  }
  if (socket_path.empty()) {
    ReplyScreenshotImmediately(connection, message, handle, kResponseFailure);
    return true;
  }

  const char* sender_arg = dbus_message_get_sender(message);
  std::string sender = sender_arg != nullptr ? sender_arg : "";

  int capture_fd =
      ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (capture_fd < 0) {
    ReplyScreenshotImmediately(connection, message, handle, kResponseFailure);
    return true;
  }
  struct sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (socket_path.size() >= sizeof(address.sun_path)) {
    ::close(capture_fd);
    ReplyScreenshotImmediately(connection, message, handle, kResponseFailure);
    return true;
  }
  std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
  bool connecting = false;
  bool connect_failed = false;
  int result = ::connect(capture_fd, reinterpret_cast<struct sockaddr*>(&address),
                         sizeof(address));
  if (result == 0) {
    if (!VerifyPeerUid(capture_fd)) {
      connect_failed = true;
      ::close(capture_fd);
      capture_fd = -1;
    } else {
      connecting = false;
    }
  } else if (errno == EINPROGRESS) {
    connecting = true;
  } else {
    connect_failed = true;
    ::close(capture_fd);
    capture_fd = -1;
  }

  auto request = std::make_unique<ScreenshotRequest>();
  request->call = dbus_message_ref(message);
  request->handle = handle;
  request->sender = sender;
  request->capture_fd = capture_fd;
  request->connecting = connecting;
  request->deadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(RequestTimeoutMs());

  if (!TryRegisterObjectPath(connection, handle, &RequestVTable(), this)) {
    dbus_message_unref(request->call);
    if (capture_fd >= 0) ::close(capture_fd);
    ReplyScreenshotImmediately(connection, message, handle, kResponseFailure);
    return true;
  }
  request->path_registered = true;
  screenshot_requests_.emplace(handle, std::move(request));
  if (connect_failed) {
    FinishScreenshotRequest(connection, handle, kResponseFailure, "");
  }
  return true;
}

bool PortalDaemon::HandlePickColorMethod(DBusConnection* connection,
                                         DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return false;
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, kInterfaceScreenshot) != 0 ||
      std::strcmp(member, "PickColor") != 0) {
    return false;
  }
  auto reject = [&](const char* text) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                  text);
    return true;
  };
  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
    return reject("expected object path handle");
  }
  const char* arg = nullptr;
  dbus_message_iter_get_basic(&iter, &arg);
  std::string handle = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected app_id string");
  }
  dbus_message_iter_get_basic(&iter, &arg);
  std::string app_id = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected parent_window string");
  }
  if (!dbus_message_iter_next(&iter) ||
      !ValidateOptionsDict(&iter, nullptr, nullptr, nullptr)) {
    return reject("expected options dictionary");
  }
  if (dbus_message_iter_next(&iter) &&
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
    return reject("unexpected trailing arguments");
  }
  if (!IsValidObjectPath(handle) || handle == kObjectPath ||
      screenshot_requests_.count(handle) > 0 ||
      bridge_requests_.count(handle) > 0 ||
      inhibit_requests_.count(handle) > 0) {
    return reject("invalid or duplicate request handle");
  }

  if (!TryRegisterObjectPath(connection, handle, &RequestVTable(), this)) {
    DBusMessage* reply = BuildPickColorReply(message, kResponseFailure, 0, 0, 0);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    LogCompletion(handle, kResponseFailure);
    return true;
  }

  DBusMessage* bridge_call = dbus_message_new_method_call(
      kPortalBridgeService, kPortalBridgePath, kPortalBridgeInterface,
      "PickColor");
  if (bridge_call == nullptr) {
    dbus_connection_unregister_object_path(connection, handle.c_str());
    DBusMessage* reply = BuildPickColorReply(message, kResponseFailure, 0, 0, 0);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    LogCompletion(handle, kResponseFailure);
    return true;
  }
  const char* h_c = handle.c_str();
  const char* a_c = app_id.c_str();
  dbus_message_append_args(bridge_call, DBUS_TYPE_STRING, &h_c,
                           DBUS_TYPE_STRING, &a_c, DBUS_TYPE_INVALID);
  const int timeout_ms = RequestTimeoutMs();
  DBusPendingCall* pending = nullptr;
  if (!dbus_connection_send_with_reply(connection, bridge_call, &pending,
                                       timeout_ms + 5000) ||
      pending == nullptr) {
    dbus_message_unref(bridge_call);
    dbus_connection_unregister_object_path(connection, handle.c_str());
    DBusMessage* reply = BuildPickColorReply(message, kResponseFailure, 0, 0, 0);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    LogCompletion(handle, kResponseFailure);
    return true;
  }
  dbus_message_unref(bridge_call);

  auto request = std::make_unique<BridgeRequest>();
  request->kind = BridgeRequest::Kind::kPickColor;
  request->call = dbus_message_ref(message);
  request->pending = pending;
  request->handle = handle;
  const char* sender_arg = dbus_message_get_sender(message);
  request->sender = sender_arg != nullptr ? sender_arg : "";
  request->deadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(timeout_ms);
  request->path_registered = true;
  auto* tag = new PendingCallTag();
  tag->self = this;
  tag->key = handle;
  request->pending_tag = tag;
  bridge_requests_.emplace(handle, std::move(request));
  dbus_pending_call_set_notify(
      pending, &PortalDaemon::OnBridgeRequestReply, tag,
      [](void* data) { delete static_cast<PendingCallTag*>(data); });
  return true;
}

bool PortalDaemon::HandleWallpaperMethod(DBusConnection* connection,
                                         DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return false;
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, kInterfaceWallpaper) != 0 ||
      std::strcmp(member, "SetWallpaperURI") != 0) {
    return false;
  }
  auto reject = [&](const char* text) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs",
                  text);
    return true;
  };
  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
    return reject("expected object path handle");
  }
  const char* arg = nullptr;
  dbus_message_iter_get_basic(&iter, &arg);
  std::string handle = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected app_id string");
  }
  dbus_message_iter_get_basic(&iter, &arg);
  std::string app_id = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected parent_window string");
  }
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected uri string");
  }
  dbus_message_iter_get_basic(&iter, &arg);
  std::string uri = arg != nullptr ? arg : "";
  std::string set_on = "both";
  bool show_preview = true;
  if (!dbus_message_iter_next(&iter) ||
      !ValidateOptionsDict(&iter, &set_on, &show_preview, nullptr)) {
    return reject("expected options dictionary");
  }
  if (dbus_message_iter_next(&iter) &&
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
    return reject("unexpected trailing arguments");
  }
  if (!IsValidObjectPath(handle) || handle == kObjectPath ||
      screenshot_requests_.count(handle) > 0 ||
      bridge_requests_.count(handle) > 0 ||
      inhibit_requests_.count(handle) > 0) {
    return reject("invalid or duplicate request handle");
  }

  DBusMessage* bridge_call = dbus_message_new_method_call(
      kPortalBridgeService, kPortalBridgePath, kPortalBridgeInterface,
      "SetWallpaper");
  if (bridge_call == nullptr) {
    DBusMessage* reply = BuildWallpaperReply(message, kResponseFailure);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    LogCompletion(handle, kResponseFailure);
    return true;
  }
  const char* h_c = handle.c_str();
  const char* a_c = app_id.c_str();
  const char* u_c = uri.c_str();
  const char* s_c = set_on.c_str();
  dbus_bool_t preview_b = show_preview ? 1 : 0;
  dbus_message_append_args(bridge_call, DBUS_TYPE_STRING, &h_c,
                           DBUS_TYPE_STRING, &a_c, DBUS_TYPE_STRING, &u_c,
                           DBUS_TYPE_STRING, &s_c, DBUS_TYPE_BOOLEAN,
                           &preview_b, DBUS_TYPE_INVALID);
  const int timeout_ms = RequestTimeoutMs();
  if (!TryRegisterObjectPath(connection, handle, &RequestVTable(), this)) {
    dbus_message_unref(bridge_call);
    DBusMessage* reply = BuildWallpaperReply(message, kResponseFailure);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    LogCompletion(handle, kResponseFailure);
    return true;
  }
  DBusPendingCall* pending = nullptr;
  if (!dbus_connection_send_with_reply(connection, bridge_call, &pending,
                                       timeout_ms + 5000) ||
      pending == nullptr) {
    dbus_message_unref(bridge_call);
    dbus_connection_unregister_object_path(connection, handle.c_str());
    DBusMessage* reply = BuildWallpaperReply(message, kResponseFailure);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
      dbus_connection_flush(connection);
    }
    LogCompletion(handle, kResponseFailure);
    return true;
  }
  dbus_message_unref(bridge_call);

  auto request = std::make_unique<BridgeRequest>();
  request->kind = BridgeRequest::Kind::kWallpaper;
  request->call = dbus_message_ref(message);
  request->pending = pending;
  request->handle = handle;
  const char* sender_arg = dbus_message_get_sender(message);
  request->sender = sender_arg != nullptr ? sender_arg : "";
  request->deadline = std::chrono::steady_clock::now() +
                      std::chrono::milliseconds(timeout_ms);
  request->path_registered = true;
  auto* tag = new PendingCallTag();
  tag->self = this;
  tag->key = handle;
  request->pending_tag = tag;
  bridge_requests_.emplace(handle, std::move(request));
  dbus_pending_call_set_notify(
      pending, &PortalDaemon::OnBridgeRequestReply, tag,
      [](void* data) { delete static_cast<PendingCallTag*>(data); });
  return true;
}

void PortalDaemon::OnBridgeRequestReply(DBusPendingCall* pending,
                                        void* user_data) {
  auto* tag = static_cast<PendingCallTag*>(user_data);
  if (tag == nullptr || tag->cancelled || tag->self == nullptr) return;
  PortalDaemon* self = tag->self;
  auto found = self->bridge_requests_.find(tag->key);
  if (found == self->bridge_requests_.end()) return;
  if (found->second->pending_tag == tag) {
    found->second->pending_tag = nullptr;
  }
  DBusMessage* reply = dbus_pending_call_steal_reply(pending);
  dbus_uint32_t response = kResponseFailure;
  double r = 0.0, g = 0.0, b = 0.0;
  if (reply != nullptr) {
    if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
      if (found->second->kind == BridgeRequest::Kind::kPickColor) {
        if (!dbus_message_get_args(reply, nullptr, DBUS_TYPE_UINT32, &response,
                                   DBUS_TYPE_DOUBLE, &r, DBUS_TYPE_DOUBLE, &g,
                                   DBUS_TYPE_DOUBLE, &b, DBUS_TYPE_INVALID)) {
          response = kResponseFailure;
        } else {
          r = std::isfinite(r) ? std::clamp(r, 0.0, 1.0) : 0.0;
          g = std::isfinite(g) ? std::clamp(g, 0.0, 1.0) : 0.0;
          b = std::isfinite(b) ? std::clamp(b, 0.0, 1.0) : 0.0;
        }
      } else {
        if (!dbus_message_get_args(reply, nullptr, DBUS_TYPE_UINT32, &response,
                                   DBUS_TYPE_INVALID)) {
          response = kResponseFailure;
        }
      }
    }
  }
  std::string handle = tag->key;
  bool send_cancel = (reply == nullptr) ||
                     (dbus_message_get_type(reply) !=
                      DBUS_MESSAGE_TYPE_METHOD_RETURN);
  if (reply != nullptr) {
    dbus_message_unref(reply);
  }
  if (send_cancel) {
    self->SendBridgeCancel(handle);
  }
  self->FinishBridgeRequest(handle, response, r, g, b);
}

void PortalDaemon::SendBridgeCancel(const std::string& handle) {
  if (connection_ == nullptr || !dbus_connection_get_is_connected(connection_)) {
    return;
  }
  DBusMessage* msg = dbus_message_new_method_call(
      kPortalBridgeService, kPortalBridgePath, kPortalBridgeInterface,
      "CancelRequest");
  if (msg == nullptr) return;
  const char* h_c = handle.c_str();
  dbus_message_append_args(msg, DBUS_TYPE_STRING, &h_c, DBUS_TYPE_INVALID);
  dbus_message_set_no_reply(msg, TRUE);
  dbus_connection_send(connection_, msg, nullptr);
  dbus_message_unref(msg);
  dbus_connection_flush(connection_);
}

void PortalDaemon::FinishBridgeRequest(const std::string& handle,
                                       dbus_uint32_t response,
                                       double r,
                                       double g,
                                       double b) {
  auto found = bridge_requests_.find(handle);
  if (found == bridge_requests_.end()) return;
  std::unique_ptr<BridgeRequest> request = std::move(found->second);
  bridge_requests_.erase(found);
  bool connected = connection_ != nullptr &&
                   dbus_connection_get_is_connected(connection_);
  if (request->pending_tag != nullptr) {
    CancelPendingTag(request->pending_tag);
    request->pending_tag = nullptr;
  }
  if (request->pending != nullptr) {
    dbus_pending_call_cancel(request->pending);
    dbus_pending_call_unref(request->pending);
    request->pending = nullptr;
  }
  if (request->path_registered && connected) {
    dbus_connection_unregister_object_path(connection_, handle.c_str());
  }
  if (connected && request->call != nullptr) {
    DBusMessage* reply =
        request->kind == BridgeRequest::Kind::kPickColor
            ? BuildPickColorReply(request->call, response, r, g, b)
            : BuildWallpaperReply(request->call, response);
    if (reply != nullptr) {
      dbus_connection_send(connection_, reply, nullptr);
      dbus_message_unref(reply);
    }
    dbus_connection_flush(connection_);
  }
  if (request->call != nullptr) {
    dbus_message_unref(request->call);
  }
  LogCompletion(handle, response);
}

bool PortalDaemon::HandleInhibitMethod(DBusConnection* connection,
                                       DBusMessage* message) {
  if (connection == nullptr || message == nullptr) return false;
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, kInterfaceInhibit) != 0 ||
      std::strcmp(member, "Inhibit") != 0) {
    return false;
  }
  auto reject = [&](const char* err_name, const char* text) {
    SendDBusError(connection, message, err_name, text);
    return true;
  };
  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "expected object path handle");
  }
  const char* arg = nullptr;
  dbus_message_iter_get_basic(&iter, &arg);
  std::string handle = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "expected app_id string");
  }
  dbus_message_iter_get_basic(&iter, &arg);
  std::string app_id = arg != nullptr ? arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "expected window string");
  }
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_UINT32) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "expected flags uint32");
  }
  dbus_uint32_t flags = 0;
  dbus_message_iter_get_basic(&iter, &flags);
  std::string reason = "Application inhibit";
  if (!dbus_message_iter_next(&iter) ||
      !ValidateOptionsDict(&iter, nullptr, nullptr, &reason)) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "expected options dictionary");
  }
  if (dbus_message_iter_next(&iter) &&
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "unexpected trailing arguments");
  }
  if (!IsValidObjectPath(handle) || handle == kObjectPath ||
      screenshot_requests_.count(handle) > 0 ||
      bridge_requests_.count(handle) > 0 ||
      inhibit_requests_.count(handle) > 0) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "invalid or duplicate request handle");
  }
  if (flags == 0 || (flags & ~kInhibitAllFlags) != 0) {
    return reject("org.freedesktop.DBus.Error.InvalidArgs",
                  "inhibit flags must be a valid non-zero mask");
  }
  if (inhibit_requests_.size() >= kMaxInhibitorsTotal) {
    return reject("org.freedesktop.DBus.Error.LimitsExceeded",
                  "maximum active inhibitors reached");
  }
  const char* sender_arg = dbus_message_get_sender(message);
  std::string sender = sender_arg != nullptr ? sender_arg : "";
  const std::string quota_key = app_id.empty() ? sender : app_id;
  size_t app_count = 0;
  for (const auto& entry : inhibit_requests_) {
    const std::string& entry_key =
        entry.second->app_id.empty() ? entry.second->sender
                                     : entry.second->app_id;
    if (entry_key == quota_key) ++app_count;
  }
  if (app_count >= kMaxInhibitorsPerApp) {
    return reject("org.freedesktop.DBus.Error.LimitsExceeded",
                  "maximum active inhibitors for app reached");
  }

  auto req = std::make_unique<InhibitRequest>();
  req->handle = handle;
  req->sender = sender;
  req->app_id = app_id;
  req->reason = reason;
  req->flags = flags;
  if (!TryRegisterObjectPath(connection, handle, &RequestVTable(), this)) {
    return reject("org.freedesktop.DBus.Error.Failed",
                  "cannot register request object path");
  }
  req->path_registered = true;
  inhibit_requests_.emplace(handle, std::move(req));
  AcquireLogindLocks(flags, app_id, reason);
  SendEmptyReply(connection, message);
  return true;
}

void PortalDaemon::AcquireLogindLocks(dbus_uint32_t flags,
                                      const std::string& app_id,
                                      const std::string& reason) {
  if (flags & kInhibitSuspend) RequestLogindLock("sleep", app_id, reason);
  if (flags & kInhibitIdle) RequestLogindLock("idle", app_id, reason);
  if (flags & kInhibitLogout) RequestLogindLock("shutdown", app_id, reason);
}

void PortalDaemon::RequestLogindLock(const std::string& what,
                                     const std::string& app_id,
                                     const std::string& reason) {
  LogindLock& lock = logind_locks_[what];
  lock.what = what;
  ++lock.refcount;
  if (lock.fd >= 0 || lock.pending != nullptr) {
    return;
  }
  EnsureSystemConnection();
  if (system_connection_ == nullptr ||
      !dbus_connection_get_is_connected(system_connection_)) {
    return;
  }
  std::string service = LogindServiceName();
  std::string path = LogindObjectPath();
  std::string iface = LogindManagerInterface();
  DBusMessage* call =
      dbus_message_new_method_call(service.c_str(), path.c_str(),
                                   iface.c_str(), "Inhibit");
  if (call == nullptr) return;
  const char* what_c = what.c_str();
  const char* who_c = app_id.empty() ? "amelia-portal" : app_id.c_str();
  const char* why_c = reason.empty() ? "Application inhibit" : reason.c_str();
  const char* mode_c = (what == "idle") ? "block" : "delay";
  dbus_message_append_args(call, DBUS_TYPE_STRING, &what_c, DBUS_TYPE_STRING,
                           &who_c, DBUS_TYPE_STRING, &why_c, DBUS_TYPE_STRING,
                           &mode_c, DBUS_TYPE_INVALID);
  DBusPendingCall* pending = nullptr;
  if (!dbus_connection_send_with_reply(system_connection_, call, &pending,
                                       5000) ||
      pending == nullptr) {
    dbus_message_unref(call);
    return;
  }
  dbus_message_unref(call);
  dbus_connection_flush(system_connection_);
  lock.pending = pending;
  auto* tag = new PendingCallTag();
  tag->self = this;
  tag->key = what;
  tag->is_logind = true;
  lock.pending_tag = tag;
  dbus_pending_call_set_notify(
      pending, &PortalDaemon::OnLogindInhibitReply, tag,
      [](void* data) { delete static_cast<PendingCallTag*>(data); });
}

void PortalDaemon::OnLogindInhibitReply(DBusPendingCall* pending,
                                        void* user_data) {
  auto* tag = static_cast<PendingCallTag*>(user_data);
  if (tag == nullptr || tag->cancelled || tag->self == nullptr) return;
  PortalDaemon* self = tag->self;
  auto found = self->logind_locks_.find(tag->key);
  DBusMessage* reply = dbus_pending_call_steal_reply(pending);
  int fd = -1;
  if (reply != nullptr) {
    if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
      dbus_message_get_args(reply, nullptr, DBUS_TYPE_UNIX_FD, &fd,
                            DBUS_TYPE_INVALID);
    }
    dbus_message_unref(reply);
  }
  if (found == self->logind_locks_.end()) {
    if (fd >= 0) ::close(fd);
    return;
  }
  if (found->second.pending_tag == tag) {
    found->second.pending_tag = nullptr;
  }
  if (found->second.pending == pending) {
    dbus_pending_call_unref(found->second.pending);
    found->second.pending = nullptr;
  }
  if (found->second.refcount <= 0) {
    if (fd >= 0) ::close(fd);
    self->logind_locks_.erase(found);
    return;
  }
  if (fd >= 0) {
    if (found->second.fd >= 0) ::close(found->second.fd);
    found->second.fd = fd;
  }
}

void PortalDaemon::ReleaseLogindLocks(dbus_uint32_t flags) {
  auto release = [&](const char* what) {
    auto found = logind_locks_.find(what);
    if (found == logind_locks_.end()) return;
    if (found->second.refcount > 0) --found->second.refcount;
    if (found->second.refcount <= 0) {
      if (found->second.pending_tag != nullptr) {
        CancelPendingTag(found->second.pending_tag);
        found->second.pending_tag = nullptr;
      }
      if (found->second.pending != nullptr) {
        dbus_pending_call_cancel(found->second.pending);
        dbus_pending_call_unref(found->second.pending);
        found->second.pending = nullptr;
      }
      if (found->second.fd >= 0) {
        ::close(found->second.fd);
        found->second.fd = -1;
      }
      logind_locks_.erase(found);
    }
  };
  if (flags & kInhibitSuspend) release("sleep");
  if (flags & kInhibitIdle) release("idle");
  if (flags & kInhibitLogout) release("shutdown");
}

void PortalDaemon::FinishInhibitRequest(const std::string& handle) {
  auto found = inhibit_requests_.find(handle);
  if (found == inhibit_requests_.end()) return;
  std::unique_ptr<InhibitRequest> req = std::move(found->second);
  inhibit_requests_.erase(found);
  bool connected = connection_ != nullptr &&
                   dbus_connection_get_is_connected(connection_);
  if (req->path_registered && connected) {
    dbus_connection_unregister_object_path(connection_, handle.c_str());
  }
  ReleaseLogindLocks(req->flags);
}

DBusHandlerResult PortalDaemon::HandleRequestMessage(DBusConnection* connection,
                                                     DBusMessage* message) {
  if (message == nullptr ||
      dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }
  const char* path_arg = dbus_message_get_path(message);
  std::string path = path_arg != nullptr ? path_arg : "";
  std::string expected_sender;
  int kind = 0;
  if (auto it = screenshot_requests_.find(path);
      it != screenshot_requests_.end()) {
    expected_sender = it->second->sender;
    kind = 1;
  } else if (auto it2 = bridge_requests_.find(path);
             it2 != bridge_requests_.end()) {
    expected_sender = it2->second->sender;
    kind = 2;
  } else if (auto it3 = inhibit_requests_.find(path);
             it3 != inhibit_requests_.end()) {
    expected_sender = it3->second->sender;
    kind = 3;
  } else {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }
  const char* iface = dbus_message_get_interface(message);
  const char* member = dbus_message_get_member(message);
  if (iface == nullptr || member == nullptr ||
      std::strcmp(iface, "org.freedesktop.impl.portal.Request") != 0 ||
      std::strcmp(member, "Close") != 0) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.UnknownMethod",
                  "no such request method");
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  const char* sender_arg = dbus_message_get_sender(message);
  std::string sender = sender_arg != nullptr ? sender_arg : "";
  if (sender != expected_sender) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.AccessDenied",
                  "request belongs to another caller");
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  SendEmptyReply(connection, message);
  if (kind == 1) {
    FinishScreenshotRequest(connection, path, kResponseCancelled, "");
  } else if (kind == 2) {
    SendBridgeCancel(path);
    FinishBridgeRequest(path, kResponseCancelled, 0.0, 0.0, 0.0);
  } else if (kind == 3) {
    FinishInhibitRequest(path);
  }
  return DBUS_HANDLER_RESULT_HANDLED;
}

void PortalDaemon::OnNameOwnerChanged(const std::string& name,
                                      const std::string& new_owner) {
  if (name.empty()) return;
  if (name == kPortalBridgeService) {
    portal_bridge_owner_ = new_owner;
    if (!new_owner.empty()) {
      QueryBridgeAppearance();
      return;
    }
    std::vector<std::string> lost_bridge;
    for (const auto& entry : bridge_requests_) {
      lost_bridge.push_back(entry.first);
    }
    for (const std::string& handle : lost_bridge) {
      FinishBridgeRequest(handle, kResponseFailure, 0.0, 0.0, 0.0);
    }
    return;
  }
  if (!new_owner.empty()) return;
  std::vector<std::string> screenshot_handles;
  for (const auto& entry : screenshot_requests_) {
    if (entry.second->sender == name) screenshot_handles.push_back(entry.first);
  }
  for (const std::string& handle : screenshot_handles) {
    FinishScreenshotRequest(connection_, handle, kResponseCancelled, "");
  }
  std::vector<std::string> bridge_handles;
  for (const auto& entry : bridge_requests_) {
    if (entry.second->sender == name) bridge_handles.push_back(entry.first);
  }
  for (const std::string& handle : bridge_handles) {
    SendBridgeCancel(handle);
    FinishBridgeRequest(handle, kResponseCancelled, 0.0, 0.0, 0.0);
  }
  std::vector<std::string> inhibit_handles;
  for (const auto& entry : inhibit_requests_) {
    if (entry.second->sender == name) inhibit_handles.push_back(entry.first);
  }
  for (const std::string& handle : inhibit_handles) {
    FinishInhibitRequest(handle);
  }
}

bool PortalDaemon::HasActiveCaptureWork() const {
  return !screenshot_requests_.empty();
}

int PortalDaemon::NextDeadlineMs() const {
  auto now = std::chrono::steady_clock::now();
  bool found = false;
  int best_ms = 0;
  auto consider = [&](std::chrono::steady_clock::time_point dl) {
    auto diff =
        std::chrono::duration_cast<std::chrono::milliseconds>(dl - now).count();
    int ms = diff <= 0 ? 0 : static_cast<int>(std::min<long long>(diff, 60000));
    if (!found || ms < best_ms) {
      best_ms = ms;
      found = true;
    }
  };
  for (const auto& entry : screenshot_requests_) {
    consider(entry.second->deadline);
  }
  for (const auto& entry : bridge_requests_) {
    consider(entry.second->deadline);
  }
  return found ? best_ms : -1;
}

void PortalDaemon::Tick(DBusConnection* connection) {
  if (connection == nullptr) return;
  struct Completion {
    std::string handle;
    dbus_uint32_t response;
    std::string uri;
  };
  std::vector<Completion> completions;
  for (auto& entry : screenshot_requests_) {
    dbus_uint32_t response = kResponseFailure;
    std::string uri;
    if (ProcessScreenshotRequest(entry.second.get(), &response, &uri)) {
      completions.push_back({entry.first, response, uri});
    }
  }
  for (const Completion& completion : completions) {
    FinishScreenshotRequest(connection, completion.handle, completion.response,
                            completion.uri);
  }
  auto now = std::chrono::steady_clock::now();
  std::vector<std::string> expired_bridge;
  for (const auto& entry : bridge_requests_) {
    if (now >= entry.second->deadline) {
      expired_bridge.push_back(entry.first);
    }
  }
  for (const std::string& handle : expired_bridge) {
    SendBridgeCancel(handle);
    FinishBridgeRequest(handle, kResponseFailure, 0.0, 0.0, 0.0);
  }
}

bool PortalDaemon::ProcessScreenshotRequest(ScreenshotRequest* request,
                                            dbus_uint32_t* response,
                                            std::string* uri) {
  if (request == nullptr || request->capture_fd < 0) {
    *response = kResponseFailure;
    return true;
  }
  if (std::chrono::steady_clock::now() >= request->deadline) {
    *response = kResponseFailure;
    return true;
  }
  if (request->connecting) {
    struct pollfd pfd{};
    pfd.fd = request->capture_fd;
    pfd.events = POLLOUT;
    int ready = ::poll(&pfd, 1, 0);
    if (ready < 0) {
      if (errno == EINTR) return false;
      *response = kResponseFailure;
      return true;
    }
    if (ready == 0) return false;
    int socket_error = 0;
    socklen_t length = sizeof(socket_error);
    if (getsockopt(request->capture_fd, SOL_SOCKET, SO_ERROR, &socket_error,
                   &length) != 0 ||
        socket_error != 0) {
      *response = kResponseFailure;
      return true;
    }
    if (!VerifyPeerUid(request->capture_fd)) {
      *response = kResponseFailure;
      return true;
    }
    request->connecting = false;
  }
  if (!request->request_sent) {
    static const char kCaptureRequest[] = "capture\n";
    constexpr size_t kCaptureRequestLength = sizeof(kCaptureRequest) - 1;
    while (request->request_written < kCaptureRequestLength) {
      ssize_t sent = ::send(request->capture_fd,
                            kCaptureRequest + request->request_written,
                            kCaptureRequestLength - request->request_written,
                            MSG_NOSIGNAL | MSG_DONTWAIT);
      if (sent < 0) {
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
        *response = kResponseFailure;
        return true;
      }
      if (sent == 0) {
        *response = kResponseFailure;
        return true;
      }
      request->request_written += static_cast<size_t>(sent);
    }
    request->request_sent = true;
  }
  struct pollfd pfd{};
  pfd.fd = request->capture_fd;
  pfd.events = POLLIN;
  int ready = ::poll(&pfd, 1, 0);
  if (ready < 0) {
    if (errno == EINTR) return false;
    *response = kResponseFailure;
    return true;
  }
  if (ready == 0) return false;
  char buffer[256];
  char control[CMSG_SPACE(sizeof(int))];
  struct iovec iov{};
  iov.iov_base = buffer;
  iov.iov_len = sizeof(buffer);
  struct msghdr header_message{};
  header_message.msg_iov = &iov;
  header_message.msg_iovlen = 1;
  header_message.msg_control = control;
  header_message.msg_controllen = sizeof(control);
  ssize_t received = ::recvmsg(request->capture_fd, &header_message,
                               MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
  if (received < 0) {
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return false;
    *response = kResponseFailure;
    return true;
  }
  bool truncated = (header_message.msg_flags & MSG_CTRUNC) != 0;
  for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header_message); cmsg != nullptr;
       cmsg = CMSG_NXTHDR(&header_message, cmsg)) {
    if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
      continue;
    }
    if (cmsg->cmsg_len < CMSG_LEN(0)) continue;
    size_t payload = cmsg->cmsg_len - CMSG_LEN(0);
    size_t count = payload / sizeof(int);
    int* descriptors = reinterpret_cast<int*>(CMSG_DATA(cmsg));
    for (size_t i = 0; i < count; ++i) {
      if (descriptors[i] < 0) continue;
      if (received > 0 && !truncated && request->image_fd < 0) {
        request->image_fd = descriptors[i];
      } else {
        ::close(descriptors[i]);
      }
    }
  }
  if (received == 0 || truncated) {
    *response = kResponseFailure;
    return true;
  }
  request->header_buffer.append(buffer, static_cast<size_t>(received));
  size_t newline = request->header_buffer.find('\n');
  if (newline == std::string::npos) {
    if (request->header_buffer.size() > kMaxScreenshotHeaderBytes) {
      *response = kResponseFailure;
      return true;
    }
    return false;
  }
  if (newline > kMaxScreenshotHeaderBytes) {
    *response = kResponseFailure;
    return true;
  }
  std::string line = request->header_buffer.substr(0, newline);
  if (!line.empty() && line.back() == '\r') line.pop_back();
  std::istringstream stream(line);
  std::string tag;
  stream >> tag;
  if (tag == "ERR") {
    std::string reason;
    stream >> reason;
    *response = (reason == "locked" || reason == "cancelled")
                    ? kResponseCancelled
                    : kResponseFailure;
    return true;
  }
  if (tag != "OK") {
    *response = kResponseFailure;
    return true;
  }
  long long width = 0;
  long long height = 0;
  long long length = 0;
  std::string extra;
  if (!(stream >> width >> height >> length) || (stream >> extra)) {
    *response = kResponseFailure;
    return true;
  }
  if (width <= 0 || height <= 0 || length <= 0 || width > 32768 ||
      height > 32768 ||
      static_cast<unsigned long long>(length) > kMaxScreenshotImageBytes) {
    *response = kResponseFailure;
    return true;
  }
  if (request->image_fd < 0) {
    *response = kResponseFailure;
    return true;
  }
  struct stat image_stat{};
  if (::fstat(request->image_fd, &image_stat) != 0 ||
      !S_ISREG(image_stat.st_mode) ||
      image_stat.st_size != static_cast<off_t>(length)) {
    *response = kResponseFailure;
    return true;
  }
  std::vector<uint8_t> image(static_cast<size_t>(length));
  size_t offset = 0;
  while (offset < image.size()) {
    ssize_t count = ::pread(request->image_fd, image.data() + offset,
                            image.size() - offset,
                            static_cast<off_t>(offset));
    if (count < 0) {
      if (errno == EINTR) continue;
      *response = kResponseFailure;
      return true;
    }
    if (count == 0) {
      *response = kResponseFailure;
      return true;
    }
    offset += static_cast<size_t>(count);
  }
  if (image.empty()) {
    *response = kResponseFailure;
    return true;
  }
  std::string file_uri;
  if (!PersistScreenshotImage(image, &file_uri) || file_uri.empty()) {
    *response = kResponseFailure;
    return true;
  }
  *response = kResponseSuccess;
  *uri = file_uri;
  return true;
}

void PortalDaemon::PruneOldScreenshots(const std::string& directory,
                                       const std::string& keep_path) {
  DIR* dir = ::opendir(directory.c_str());
  if (dir == nullptr) return;
  struct Entry {
    std::string path;
    time_t sec;
    long nsec;
  };
  std::vector<Entry> files;
  const std::string prefix = "amelia-screenshot-";
  const std::string suffix = ".png";
  while (struct dirent* ent = ::readdir(dir)) {
    std::string name = ent->d_name;
    if (name.size() <= prefix.size() + suffix.size() ||
        name.compare(0, prefix.size(), prefix) != 0 ||
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
      continue;
    }
    std::string full = directory + "/" + name;
    if (full == keep_path) continue;
    struct stat st{};
    if (::lstat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
      files.push_back({std::move(full), st.st_mtim.tv_sec, st.st_mtim.tv_nsec});
    }
  }
  ::closedir(dir);
  const size_t max_other =
      kMaxRetainedScreenshots > 0 ? kMaxRetainedScreenshots - 1 : 0;
  if (files.size() <= max_other) return;
  std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) {
    if (a.sec != b.sec) return a.sec < b.sec;
    return a.nsec < b.nsec;
  });
  size_t remove_count = files.size() - max_other;
  for (size_t i = 0; i < remove_count; ++i) {
    ::unlink(files[i].path.c_str());
  }
}

bool PortalDaemon::PersistScreenshotImage(const std::vector<uint8_t>& image,
                                          std::string* uri) {
  if (image.empty() || uri == nullptr) return false;
  std::string directory;
  const char* session_dir = std::getenv("AMELIA_SESSION_DIR");
  if (session_dir != nullptr && session_dir[0] == '/') {
    int base_fd =
        ::open(session_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (base_fd >= 0) {
      struct stat base_stat{};
      if (::fstat(base_fd, &base_stat) == 0 && S_ISDIR(base_stat.st_mode) &&
          base_stat.st_uid == geteuid() && (base_stat.st_mode & 0077) == 0) {
        std::string sub = std::string(session_dir) + "/screenshots";
        if (::mkdir(sub.c_str(), 0700) == 0 || errno == EEXIST) {
          int sub_fd =
              ::open(sub.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
          if (sub_fd >= 0) {
            struct stat sub_stat{};
            if (::fstat(sub_fd, &sub_stat) == 0 && S_ISDIR(sub_stat.st_mode) &&
                sub_stat.st_uid == geteuid() &&
                (sub_stat.st_mode & 0077) == 0) {
              directory = sub;
            }
            ::close(sub_fd);
          }
        }
      }
      ::close(base_fd);
    }
  }
  if (directory.empty()) {
    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    if (runtime_dir == nullptr || runtime_dir[0] != '/') return false;
    int dir_fd =
        ::open(runtime_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd < 0) return false;
    struct stat directory_stat{};
    bool ok = ::fstat(dir_fd, &directory_stat) == 0 &&
              S_ISDIR(directory_stat.st_mode) &&
              directory_stat.st_uid == geteuid() &&
              (directory_stat.st_mode & 0077) == 0;
    ::close(dir_fd);
    if (!ok) return false;
    directory = runtime_dir;
  }
  std::string pattern = directory + "/amelia-screenshot-XXXXXX.png";
  std::vector<char> path(pattern.begin(), pattern.end());
  path.push_back('\0');
  int fd = ::mkostemps(path.data(), 4, O_CLOEXEC);
  if (fd < 0) return false;
  if (::fchmod(fd, 0600) != 0) {
    ::close(fd);
    ::unlink(path.data());
    return false;
  }
  size_t offset = 0;
  while (offset < image.size()) {
    ssize_t written = ::write(fd, image.data() + offset, image.size() - offset);
    if (written < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      ::unlink(path.data());
      return false;
    }
    if (written == 0) {
      ::close(fd);
      ::unlink(path.data());
      return false;
    }
    offset += static_cast<size_t>(written);
  }
  if (::close(fd) != 0) {
    ::unlink(path.data());
    return false;
  }
  std::string final_path(path.data());
  PruneOldScreenshots(directory, final_path);
  *uri = "file://" + PercentEncodePath(final_path);
  return true;
}

void PortalDaemon::FinishScreenshotRequest(DBusConnection* connection,
                                           const std::string& handle,
                                           dbus_uint32_t response,
                                           const std::string& uri) {
  auto found = screenshot_requests_.find(handle);
  if (found == screenshot_requests_.end()) return;
  std::unique_ptr<ScreenshotRequest> request = std::move(found->second);
  screenshot_requests_.erase(found);
  bool connected = connection != nullptr &&
                   dbus_connection_get_is_connected(connection);
  if (request->path_registered && connected) {
    dbus_connection_unregister_object_path(connection, handle.c_str());
  }
  if (request->capture_fd >= 0) {
    ::close(request->capture_fd);
    request->capture_fd = -1;
  }
  if (request->image_fd >= 0) {
    ::close(request->image_fd);
    request->image_fd = -1;
  }
  if (connected && request->call != nullptr) {
    DBusMessage* reply = BuildScreenshotReply(request->call, response, uri);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
    }
    dbus_connection_flush(connection);
  }
  if (request->call != nullptr) {
    dbus_message_unref(request->call);
  }
  LogCompletion(handle, response);
}

std::string PortalDaemon::ScreenCastCreateSession() {
  return "/org/freedesktop/portal/screencast/session/1";
}

std::string PortalDaemon::GenerateIntrospectionXML() const {
  std::string xml = "<node>\n";
  xml += "  <interface name=\"org.freedesktop.DBus.Peer\">\n";
  xml += "    <method name=\"Ping\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.DBus.Introspectable\">\n";
  xml += "    <method name=\"Introspect\">\n";
  xml += "      <arg name=\"xml_data\" type=\"s\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.DBus.Properties\">\n";
  xml += "    <method name=\"Get\">\n";
  xml += "      <arg name=\"interface_name\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"property_name\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"GetAll\">\n";
  xml += "      <arg name=\"interface_name\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"properties\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"Set\">\n";
  xml += "      <arg name=\"interface_name\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"property_name\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\" direction=\"in\"/>\n";
  xml += "    </method>\n";
  xml += "  </interface>\n";
  const std::string impl_name = "org.freedesktop.impl.portal.";
  xml += "  <interface name=\"";
  xml += kInterfaceSettings;
  xml += "\">\n";
  xml += "    <method name=\"ReadAll\">\n";
  xml += "      <arg name=\"namespaces\" type=\"as\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"a{sa{sv}}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"Read\">\n";
  xml += "      <arg name=\"namespace\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"key\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"ReadOne\">\n";
  xml += "      <arg name=\"namespace\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"key\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <signal name=\"SettingChanged\">\n";
  xml += "      <arg name=\"namespace\" type=\"s\"/>\n";
  xml += "      <arg name=\"key\" type=\"s\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\"/>\n";
  xml += "    </signal>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"";
  xml += kInterfaceScreenshot;
  xml += "\">\n";
  xml += "    <method name=\"Screenshot\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"parent_window\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "      <arg name=\"results\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"PickColor\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"parent_window\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "      <arg name=\"results\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"";
  xml += kInterfaceWallpaper;
  xml += "\">\n";
  xml += "    <method name=\"SetWallpaperURI\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"parent_window\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"uri\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"";
  xml += kInterfaceInhibit;
  xml += "\">\n";
  xml += "    <method name=\"Inhibit\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"window\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"flags\" type=\"u\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "    </method>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"";
  xml += kInterfaceScreenCast;
  xml += "\">\n";
  xml += "    <method name=\"CreateSession\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"session_handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "      <arg name=\"results\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"SelectSources\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"session_handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "      <arg name=\"results\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"Start\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"session_handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"parent_window\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "      <arg name=\"results\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <property name=\"AvailableSourceTypes\" type=\"u\" access=\"read\"/>\n";
  xml += "    <property name=\"AvailableCursorModes\" type=\"u\" access=\"read\"/>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"";
  xml += impl_name + "Session";
  xml += "\">\n";
  xml += "    <method name=\"Close\"/>\n";
  xml += "    <signal name=\"Closed\"/>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"";
  xml += impl_name + "Request";
  xml += "\">\n";
  xml += "    <method name=\"Close\"/>\n";
  xml += "  </interface>\n";
  xml += "</node>\n";
  return xml;
}

}
