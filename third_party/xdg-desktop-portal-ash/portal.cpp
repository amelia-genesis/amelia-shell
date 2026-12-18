#include "portal.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace ash {
namespace {

constexpr size_t kMaxScreenshotHeaderBytes = 128;
constexpr size_t kMaxScreenshotImageBytes = 64 * 1024 * 1024;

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

void SendDBusError(DBusConnection* connection, DBusMessage* message,
                   const char* error_name, const char* text) {
  if (connection == nullptr || message == nullptr) return;
  DBusMessage* error = dbus_message_new_error(message, error_name, text);
  if (error != nullptr) {
    dbus_connection_send(connection, error, nullptr);
    dbus_message_unref(error);
  }
  dbus_connection_flush(connection);
}

DBusMessage* BuildScreenshotReply(DBusMessage* call, dbus_uint32_t response,
                                  const std::string& uri) {
  DBusMessage* reply = dbus_message_new_method_return(call);
  if (reply == nullptr) return nullptr;
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &response);
  DBusMessageIter dict;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
  if (response == PortalDaemon::kScreenshotSuccess && !uri.empty()) {
    DBusMessageIter entry;
    dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
    const char* key = "uri";
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    DBusMessageIter variant;
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &variant);
    const char* value = uri.c_str();
    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(&dict, &entry);
  }
  dbus_message_iter_close_container(&iter, &dict);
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

DBusHandlerResult OnRequestMessage(DBusConnection* connection,
                                   DBusMessage* message, void* user_data) {
  PortalDaemon* daemon = static_cast<PortalDaemon*>(user_data);
  return daemon->HandleRequestMessage(connection, message);
}

const DBusObjectPathVTable& RequestVTable() {
  static DBusObjectPathVTable table = []() {
    DBusObjectPathVTable value {};
    value.message_function = &OnRequestMessage;
    return value;
  }();
  return table;
}

}

const char PortalDaemon::kBusName[] = "org.freedesktop.impl.portal.desktop.ash";
const char PortalDaemon::kObjectPath[] = "/org/freedesktop/portal/desktop";
const char PortalDaemon::kInterfaceSettings[] = "org.freedesktop.impl.portal.Settings";
const char PortalDaemon::kInterfaceScreenshot[] = "org.freedesktop.impl.portal.Screenshot";
const char PortalDaemon::kInterfaceScreenCast[] = "org.freedesktop.impl.portal.ScreenCast";
const char PortalDaemon::kInterfaceInhibit[] = "org.freedesktop.impl.portal.Inhibit";
const char PortalDaemon::kInterfaceWallpaper[] = "org.freedesktop.impl.portal.Wallpaper";
const char PortalDaemon::kInterfaceGlobalShortcuts[] = "org.freedesktop.impl.portal.GlobalShortcuts";
const char PortalDaemon::kAppearanceNamespace[] = "org.freedesktop.appearance";
const char PortalDaemon::kWmPreferencesNamespace[] =
    "org.gnome.desktop.wm.preferences";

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
      std::snprintf(buf, sizeof(buf), "%u", static_cast<unsigned int>(uint_value));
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
      for (double d : value.double_array) dbus_message_iter_append_basic(&arr, DBUS_TYPE_DOUBLE, &d);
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

// ---- appearance.json ----

std::string PortalDaemon::ReadFileToString(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return "";
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string PortalDaemon::AppearanceFilePath() {
  const char* home = std::getenv("HOME");
  return std::string(home ? home : "") + "/.config/ash-de/appearance.json";
}

std::string PortalDaemon::JsonValueText(const std::string& json, const std::string& key) {
  const std::string pattern = "\"" + key + "\"";
  size_t pos = json.find(pattern);
  if (pos == std::string::npos) return "";
  size_t colon = json.find(':', pos + pattern.size());
  if (colon == std::string::npos) return "";
  size_t v = colon + 1;
  while (v < json.size() && std::isspace(static_cast<unsigned char>(json[v]))) ++v;
  if (v >= json.size()) return "";
  if (json[v] == '\"') {
    size_t e = v + 1;
    while (e < json.size()) {
      if (json[e] == '\\' && e + 1 < json.size()) {
        e += 2;
        continue;
      }
      if (json[e] == '\"') break;
      ++e;
    }
    if (e >= json.size()) return "";
    std::string out;
    for (size_t i = v + 1; i < e; ++i) {
      if (json[i] == '\\' && i + 1 < e) {
        ++i;
        out.push_back(json[i]);
      } else {
        out.push_back(json[i]);
      }
    }
    return out;
  }
  size_t e = v;
  while (e < json.size() && std::isspace(static_cast<unsigned char>(json[e])) == 0 &&
         std::strchr(",}]", json[e]) == nullptr) {
    ++e;
  }
  return json.substr(v, e - v);
}

void PortalDaemon::LoadAppearance() {
  std::string json = ReadFileToString(AppearanceFilePath());

  std::string scheme_text;
  for (const char* key : {"color-scheme", "colorScheme"}) {
    scheme_text = JsonValueText(json, key);
    if (!scheme_text.empty()) break;
  }
  int scheme = 0;
  if (scheme_text == "dark") scheme = 2;
  else if (scheme_text == "light") scheme = 1;
  else if (!scheme_text.empty()) scheme = std::atoi(scheme_text.c_str());

  std::string accent_text;
  for (const char* key : {"accent-color", "accentColor"}) {
    accent_text = JsonValueText(json, key);
    if (!accent_text.empty()) break;
  }

  std::string contrast_text = JsonValueText(json, "contrast");

  color_scheme_ = (scheme == 1 || scheme == 2) ? scheme : 2;
  accent_color_ = accent_text.empty() ? std::string("blue") : accent_text;
  int contrast = 0;
  if (contrast_text.empty() || contrast_text == "none") contrast = 0;
  else if (contrast_text == "high") contrast = 1;
  else if (contrast_text == "low") contrast = 2;
  else contrast = std::atoi(contrast_text.c_str());
  contrast_ = (contrast >= 0 && contrast <= 2) ? contrast : 0;
}

void PortalDaemon::Initialize() { LoadAppearance(); }

void PortalDaemon::PollAppearance(std::vector<std::string>* changed) {
  if (changed != nullptr) changed->clear();
  int old_scheme = color_scheme_;
  std::string old_accent = accent_color_;
  int old_contrast = contrast_;
  LoadAppearance();
  if (changed != nullptr) {
    if (color_scheme_ != old_scheme) changed->push_back("color-scheme");
    if (accent_color_ != old_accent) changed->push_back("accent-color");
    if (contrast_ != old_contrast) changed->push_back("contrast");
  }
}

void PortalDaemon::SetConnection(DBusConnection* connection) { connection_ = connection; }

void PortalDaemon::EmitSettingChanged(const std::string& namespace_name, const std::string& key,
                                       const Variant& value) {
  if (connection_ == nullptr) return;
  DBusMessage* msg = dbus_message_new_signal(kObjectPath, kInterfaceSettings, "SettingChanged");
  if (msg == nullptr) return;
  DBusMessageIter iter;
  dbus_message_iter_init_append(msg, &iter);
  const char* ns = namespace_name.c_str();
  const char* k = key.c_str();
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &ns);
  dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &k);
  DBusMessageIter var;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, VariantTypeSignature(value), &var);
  AppendVariantValue(&var, value);
  dbus_message_iter_close_container(&iter, &var);
  dbus_connection_send(connection_, msg, nullptr);
  dbus_message_unref(msg);
  dbus_connection_flush(connection_);
}

// ---- Settings ----

Variant PortalDaemon::accent_color_variant() const {
  if (accent_color_.size() == 7 && accent_color_[0] == '#') {
    unsigned int r = 0, g = 0, b = 0;
    if (std::sscanf(accent_color_.c_str() + 1, "%2x%2x%2x", &r, &g, &b) == 3) {
      return Variant::DoubleTuple3(r / 255.0, g / 255.0, b / 255.0);
    }
  }
  if (accent_color_ == "teal") return Variant::DoubleTuple3(0.0, 0.54, 0.48);
  if (accent_color_ == "green") return Variant::DoubleTuple3(0.18, 0.49, 0.20);
  if (accent_color_ == "orange") return Variant::DoubleTuple3(0.96, 0.49, 0.0);
  if (accent_color_ == "red") return Variant::DoubleTuple3(0.85, 0.11, 0.38);
  if (accent_color_ == "purple") return Variant::DoubleTuple3(0.36, 0.42, 0.75);
  return Variant::DoubleTuple3(0.10, 0.45, 0.91);
}

Variant PortalDaemon::SettingsRead(const std::string& ns, const std::string& key) {
  if (ns == kAppearanceNamespace) {
    if (key == "color-scheme") return Variant::Uint32(color_scheme_);
    if (key == "accent-color") return accent_color_variant();
    if (key == "contrast") return Variant::Uint32(contrast_);
  } else if (ns == kWmPreferencesNamespace) {
    if (key == "button-layout") {
      return Variant::String(":minimize,maximize,close");
    }
  }
  return Variant();
}

Dict PortalDaemon::SettingsReadAll(const std::string& ns) {
  Dict dict;
  if (ns == kAppearanceNamespace) {
    dict["color-scheme"] = Variant::Uint32(color_scheme_);
    dict["accent-color"] = accent_color_variant();
    dict["contrast"] = Variant::Uint32(contrast_);
  } else if (ns == kWmPreferencesNamespace) {
    dict["button-layout"] = Variant::String(":minimize,maximize,close");
  }
  return dict;
}

// ---- Screenshot ----

Dict PortalDaemon::Screenshot() { return Dict(); }

Dict PortalDaemon::PickColor() {
  Dict dict;
  dict["color"] = Variant::DoubleArray({0.5, 0.5, 0.5});
  return dict;
}

PortalDaemon::~PortalDaemon() { Shutdown(); }

std::string PortalDaemon::CaptureSocketPath() {
  const char* socket_path = std::getenv("AMELIA_PORTAL_CAPTURE_SOCKET");
  if (socket_path != nullptr && socket_path[0] == '/') {
    return socket_path;
  }
  const char* session_dir = std::getenv("AMELIA_SESSION_DIR");
  if (session_dir == nullptr || session_dir[0] != '/') {
    return "";
  }
  return std::string(session_dir) + "/capture.sock";
}

int PortalDaemon::ScreenshotTimeoutMs() {
  const char* value = std::getenv("AMELIA_PORTAL_REQUEST_TIMEOUT_MS");
  if (value == nullptr || value[0] == '\0') return 5000;
  char* end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0') return 5000;
  if (parsed < 50) parsed = 50;
  if (parsed > 60000) parsed = 60000;
  return static_cast<int>(parsed);
}

void PortalDaemon::Shutdown() {
  std::vector<std::string> handles;
  for (const auto& entry : screenshot_requests_) {
    handles.push_back(entry.first);
  }
  for (const std::string& handle : handles) {
    FinishScreenshotRequest(connection_, handle, kScreenshotFailure, "");
  }
  connection_ = nullptr;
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
  std::fprintf(stderr, "xdg-desktop-portal-ash: request %s completed response=%u\n",
               handle.c_str(), static_cast<unsigned int>(response));
  std::fflush(stderr);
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
  if (socket_path.empty()) return false;

  auto reject = [&](const char* text) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.InvalidArgs", text);
    return true;
  };

  DBusMessageIter iter;
  if (!dbus_message_iter_init(message, &iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_OBJECT_PATH) {
    return reject("expected object path handle");
  }
  const char* handle_arg = nullptr;
  dbus_message_iter_get_basic(&iter, &handle_arg);
  std::string handle = handle_arg != nullptr ? handle_arg : "";
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected app_id string");
  }
  dbus_message_iter_get_basic(&iter, &handle_arg);
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_STRING) {
    return reject("expected parent_window string");
  }
  dbus_message_iter_get_basic(&iter, &handle_arg);
  if (!dbus_message_iter_next(&iter) ||
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_ARRAY ||
      dbus_message_iter_get_element_type(&iter) != DBUS_TYPE_DICT_ENTRY) {
    return reject("expected options dictionary");
  }
  DBusMessageIter options;
  dbus_message_iter_recurse(&iter, &options);
  while (dbus_message_iter_get_arg_type(&options) != DBUS_TYPE_INVALID) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&options, &entry);
    if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_STRING) {
      return reject("expected options string key");
    }
    if (!dbus_message_iter_next(&entry) ||
        dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_VARIANT) {
      return reject("expected options variant value");
    }
    dbus_message_iter_next(&options);
  }
  if (dbus_message_iter_next(&iter) &&
      dbus_message_iter_get_arg_type(&iter) != DBUS_TYPE_INVALID) {
    return reject("unexpected trailing arguments");
  }

  if (!IsValidObjectPath(handle) || handle == kObjectPath ||
      screenshot_requests_.find(handle) != screenshot_requests_.end()) {
    return reject("invalid or duplicate request handle");
  }

  const char* sender_arg = dbus_message_get_sender(message);
  std::string sender = sender_arg != nullptr ? sender_arg : "";

  int capture_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (capture_fd < 0) {
    ReplyScreenshotImmediately(connection, message, handle, kScreenshotFailure);
    return true;
  }
  struct sockaddr_un address {};
  address.sun_family = AF_UNIX;
  if (socket_path.size() >= sizeof(address.sun_path)) {
    ::close(capture_fd);
    ReplyScreenshotImmediately(connection, message, handle, kScreenshotFailure);
    return true;
  }
  std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
  bool connecting = false;
  bool connect_failed = false;
  int result = ::connect(capture_fd, reinterpret_cast<struct sockaddr*>(&address),
                         sizeof(address));
  if (result == 0) {
    connecting = false;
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
                      std::chrono::milliseconds(ScreenshotTimeoutMs());

  if (!dbus_connection_register_object_path(connection, handle.c_str(),
                                            &RequestVTable(), this)) {
    dbus_message_unref(request->call);
    ReplyScreenshotImmediately(connection, message, handle, kScreenshotFailure);
    return true;
  }
  request->path_registered = true;
  screenshot_requests_.emplace(handle, std::move(request));
  if (connect_failed) {
    FinishScreenshotRequest(connection, handle, kScreenshotFailure, "");
  }
  return true;
}

DBusHandlerResult PortalDaemon::HandleRequestMessage(DBusConnection* connection,
                                                     DBusMessage* message) {
  if (message == nullptr ||
      dbus_message_get_type(message) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }
  const char* path_arg = dbus_message_get_path(message);
  std::string path = path_arg != nullptr ? path_arg : "";
  auto found = screenshot_requests_.find(path);
  if (found == screenshot_requests_.end()) {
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
  if (sender != found->second->sender) {
    SendDBusError(connection, message, "org.freedesktop.DBus.Error.AccessDenied",
                  "request belongs to another caller");
    return DBUS_HANDLER_RESULT_HANDLED;
  }
  if (connection != nullptr) {
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (reply != nullptr) {
      dbus_connection_send(connection, reply, nullptr);
      dbus_message_unref(reply);
    }
    dbus_connection_flush(connection);
  }
  FinishScreenshotRequest(connection, path, kScreenshotCancelled, "");
  return DBUS_HANDLER_RESULT_HANDLED;
}

void PortalDaemon::OnNameOwnerChanged(const std::string& name,
                                      const std::string& new_owner) {
  if (name.empty() || !new_owner.empty()) return;
  std::vector<std::string> handles;
  for (const auto& entry : screenshot_requests_) {
    if (entry.second->sender == name) handles.push_back(entry.first);
  }
  for (const std::string& handle : handles) {
    FinishScreenshotRequest(connection_, handle, kScreenshotCancelled, "");
  }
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
    dbus_uint32_t response = kScreenshotFailure;
    std::string uri;
    if (ProcessScreenshotRequest(entry.second.get(), &response, &uri)) {
      completions.push_back({entry.first, response, uri});
    }
  }
  for (const Completion& completion : completions) {
    FinishScreenshotRequest(connection, completion.handle, completion.response,
                            completion.uri);
  }
}

bool PortalDaemon::ProcessScreenshotRequest(ScreenshotRequest* request,
                                            dbus_uint32_t* response,
                                            std::string* uri) {
  if (request == nullptr || request->capture_fd < 0) {
    *response = kScreenshotFailure;
    return true;
  }
  if (std::chrono::steady_clock::now() >= request->deadline) {
    *response = kScreenshotFailure;
    return true;
  }
  if (request->connecting) {
    struct pollfd pfd {};
    pfd.fd = request->capture_fd;
    pfd.events = POLLOUT;
    int ready = ::poll(&pfd, 1, 0);
    if (ready < 0) {
      if (errno == EINTR) return false;
      *response = kScreenshotFailure;
      return true;
    }
    if (ready == 0) return false;
    int socket_error = 0;
    socklen_t length = sizeof(socket_error);
    if (getsockopt(request->capture_fd, SOL_SOCKET, SO_ERROR, &socket_error,
                   &length) != 0 ||
        socket_error != 0) {
      *response = kScreenshotFailure;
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
        *response = kScreenshotFailure;
        return true;
      }
      if (sent == 0) {
        *response = kScreenshotFailure;
        return true;
      }
      request->request_written += static_cast<size_t>(sent);
    }
    request->request_sent = true;
  }
  struct pollfd pfd {};
  pfd.fd = request->capture_fd;
  pfd.events = POLLIN;
  int ready = ::poll(&pfd, 1, 0);
  if (ready < 0) {
    if (errno == EINTR) return false;
    *response = kScreenshotFailure;
    return true;
  }
  if (ready == 0) return false;
  char buffer[256];
  char control[CMSG_SPACE(sizeof(int))];
  struct iovec iov {};
  iov.iov_base = buffer;
  iov.iov_len = sizeof(buffer);
  struct msghdr header_message {};
  header_message.msg_iov = &iov;
  header_message.msg_iovlen = 1;
  header_message.msg_control = control;
  header_message.msg_controllen = sizeof(control);
  ssize_t received = ::recvmsg(request->capture_fd, &header_message,
                               MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
  if (received < 0) {
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return false;
    *response = kScreenshotFailure;
    return true;
  }
  if (received == 0 || (header_message.msg_flags & MSG_CTRUNC) != 0) {
    *response = kScreenshotFailure;
    return true;
  }
  for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header_message); cmsg != nullptr;
       cmsg = CMSG_NXTHDR(&header_message, cmsg)) {
    if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
    if (cmsg->cmsg_len < CMSG_LEN(0)) continue;
    size_t payload = cmsg->cmsg_len - CMSG_LEN(0);
    size_t count = payload / sizeof(int);
    int* descriptors = reinterpret_cast<int*>(CMSG_DATA(cmsg));
    for (size_t i = 0; i < count; ++i) {
      if (descriptors[i] < 0) continue;
      if (request->image_fd < 0) {
        request->image_fd = descriptors[i];
      } else {
        ::close(descriptors[i]);
      }
    }
  }
  request->header_buffer.append(buffer, static_cast<size_t>(received));
  size_t newline = request->header_buffer.find('\n');
  if (newline == std::string::npos) {
    if (request->header_buffer.size() > kMaxScreenshotHeaderBytes) {
      *response = kScreenshotFailure;
      return true;
    }
    return false;
  }
  if (newline > kMaxScreenshotHeaderBytes) {
    *response = kScreenshotFailure;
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
                    ? kScreenshotCancelled
                    : kScreenshotFailure;
    return true;
  }
  if (tag != "OK") {
    *response = kScreenshotFailure;
    return true;
  }
  long long width = 0;
  long long height = 0;
  long long length = 0;
  std::string extra;
  if (!(stream >> width >> height >> length) || (stream >> extra)) {
    *response = kScreenshotFailure;
    return true;
  }
  if (width <= 0 || height <= 0 || length <= 0 || width > 32768 ||
      height > 32768 ||
      static_cast<unsigned long long>(length) > kMaxScreenshotImageBytes) {
    *response = kScreenshotFailure;
    return true;
  }
  if (request->image_fd < 0) {
    *response = kScreenshotFailure;
    return true;
  }
  struct stat image_stat {};
  if (::fstat(request->image_fd, &image_stat) != 0 ||
      image_stat.st_size != static_cast<off_t>(length)) {
    *response = kScreenshotFailure;
    return true;
  }
  std::vector<uint8_t> image(static_cast<size_t>(length));
  size_t offset = 0;
  while (offset < image.size()) {
    ssize_t count = ::read(request->image_fd, image.data() + offset,
                           image.size() - offset);
    if (count < 0) {
      if (errno == EINTR) continue;
      *response = kScreenshotFailure;
      return true;
    }
    if (count == 0) {
      *response = kScreenshotFailure;
      return true;
    }
    offset += static_cast<size_t>(count);
  }
  if (image.empty()) {
    *response = kScreenshotFailure;
    return true;
  }
  std::string file_uri;
  if (!PersistScreenshotImage(image, &file_uri) || file_uri.empty()) {
    *response = kScreenshotFailure;
    return true;
  }
  *response = kScreenshotSuccess;
  *uri = file_uri;
  return true;
}

bool PortalDaemon::PersistScreenshotImage(const std::vector<uint8_t>& image,
                                          std::string* uri) {
  if (image.empty() || uri == nullptr) return false;
  std::string directory = "/tmp";
  const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
  if (runtime_dir != nullptr && runtime_dir[0] == '/') {
    struct stat directory_stat {};
    if (::stat(runtime_dir, &directory_stat) == 0 &&
        S_ISDIR(directory_stat.st_mode) &&
        directory_stat.st_uid == geteuid() &&
        (directory_stat.st_mode & 0077) == 0) {
      directory = runtime_dir;
    }
  }
  std::string pattern = directory + "/amelia-screenshot-XXXXXX";
  std::vector<char> path(pattern.begin(), pattern.end());
  path.push_back('\0');
  int fd = ::mkstemp(path.data());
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
  *uri = "file://" + PercentEncodePath(std::string(path.data()));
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
  std::fprintf(stderr, "xdg-desktop-portal-ash: request %s completed response=%u\n",
               handle.c_str(), static_cast<unsigned int>(response));
  std::fflush(stderr);
}

// ---- ScreenCast ----

std::string PortalDaemon::ScreenCastCreateSession() {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "/org/freedesktop/portal/screencast/session/%u", next_screencast_session_id_++);
  return buf;
}

Dict PortalDaemon::ScreenCastSelectSources(const std::string& session_id) {
  (void)session_id;
  return Dict();
}

Dict PortalDaemon::ScreenCastStart(const std::string& session_id, const std::string& parent_window_id) {
  (void)session_id;
  (void)parent_window_id;
  return Dict();
}

// ---- Inhibit ----

dbus_uint32_t PortalDaemon::Inhibit(const std::string& app_id, const std::string& reason,
                                    const Dict& options) {
  (void)app_id;
  (void)reason;
  dbus_uint32_t id = next_inhibit_id_++;
  static const char* kFlagKeys[] = {"idle", "suspend", "lock"};
  int flags = 0;
  for (const char* key : kFlagKeys) {
    auto it = options.find(key);
    if (it != options.end() && it->second.kind == Variant::kBool && it->second.uint_value != 0) ++flags;
  }
  if (flags > 0) ++active_inhibitors_;
  return id;
}

// ---- Wallpaper ----

void PortalDaemon::SetWallpaperURI(const std::string& parent_window_id, const std::string& uri,
                                   const Dict& options) {
  (void)parent_window_id;
  (void)options;
  wallpaper_uri_ = uri;
}

// ---- GlobalShortcuts ----

std::string PortalDaemon::GlobalShortcutsCreateSession(const std::string& app_id) {
  (void)app_id;
  char buf[96];
  std::snprintf(buf, sizeof(buf), "/org/freedesktop/portal/global-shortcut/session/%u",
                next_globalshortcuts_session_id_++);
  return buf;
}

dbus_uint32_t PortalDaemon::GlobalShortcutsBindShortcuts(const std::string& session_id,
                                                          const std::string& app_id,
                                                          const std::vector<Shortcut>& shortcuts,
                                                          dbus_uint32_t flags) {
  (void)session_id;
  (void)flags;
  dbus_uint32_t bound = 0;
  for (const Shortcut& s : shortcuts) {
    Shortcut entry = s;
    entry.app_id = app_id;
    globalshortcuts_shortcuts_.push_back(entry);
    ++bound;
  }
  return bound;
}

std::vector<Shortcut> PortalDaemon::GlobalShortcutsListShortcuts(const std::string& app_id) {
  std::vector<Shortcut> out;
  for (const Shortcut& s : globalshortcuts_shortcuts_) {
    if (s.app_id == app_id) out.push_back(s);
  }
  return out;
}

// ---- Introspection ----

std::string PortalDaemon::GenerateIntrospectionXML() const {
  std::string xml = "<node>\n";
  xml += "  <interface name=\"org.freedesktop.DBus.Introspectable\">\n";
  xml += "    <method name=\"Introspect\">\n";
  xml += "      <arg name=\"xml_data\" type=\"s\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.Settings\">\n";
  xml += "    <method name=\"Read\">\n";
  xml += "      <arg name=\"namespace\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"key\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <method name=\"ReadAll\">\n";
  xml += "      <arg name=\"namespace\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"value\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "    <signal name=\"SettingChanged\">\n";
  xml += "      <arg name=\"namespace\" type=\"s\"/>\n";
  xml += "      <arg name=\"key\" type=\"s\"/>\n";
  xml += "      <arg name=\"value\" type=\"v\"/>\n";
  xml += "    </signal>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.Screenshot\">\n";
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
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.ScreenCast\">\n";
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
  xml += "  <interface name=\"org.freedesktop.impl.portal.Inhibit\">\n";
  xml += "    <method name=\"Inhibit\">\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"reason\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"inhibit_id\" type=\"u\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.Wallpaper\">\n";
  xml += "    <method name=\"SetWallpaperURI\">\n";
  xml += "      <arg name=\"parent_window\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"uri\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "    </method>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.GlobalShortcuts\">\n";
  xml += "    <method name=\"CreateSession\">\n";
  xml += "      <arg name=\"handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"session_handle\" type=\"o\" direction=\"in\"/>\n";
  xml += "      <arg name=\"app_id\" type=\"s\" direction=\"in\"/>\n";
  xml += "      <arg name=\"options\" type=\"a{sv}\" direction=\"in\"/>\n";
  xml += "      <arg name=\"response\" type=\"u\" direction=\"out\"/>\n";
  xml += "      <arg name=\"results\" type=\"a{sv}\" direction=\"out\"/>\n";
  xml += "    </method>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.Session\">\n";
  xml += "    <method name=\"Close\"/>\n";
  xml += "    <signal name=\"Closed\"/>\n";
  xml += "    <property name=\"version\" type=\"u\" access=\"read\"/>\n";
  xml += "  </interface>\n";
  xml += "  <interface name=\"org.freedesktop.impl.portal.Request\">\n";
  xml += "    <method name=\"Close\"/>\n";
  xml += "  </interface>\n";
  xml += "</node>\n";
  return xml;
}

}  // namespace ash
