#include "daemon.h"

#if __has_include("screencast_session.h")
#include "screencast_session.h"
#endif

#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

namespace ash {
namespace {

struct DaemonRuntime {
  PortalDaemon* daemon = nullptr;
#if __has_include("screencast_session.h")
  ScreencastManager* screencast = nullptr;
#endif
};

volatile sig_atomic_t g_running = 1;

void HandleSignal(int) { g_running = 0; }

// ---- D-Bus plumbing ----

std::string ParseStringArg(DBusMessageIter* iter) {
  const char* s = nullptr;
  dbus_message_iter_get_basic(iter, &s);
  return s != nullptr ? std::string(s) : std::string();
}

// Parses the "a{sv}" argument at "iter".
Dict ParseDictArg(DBusMessageIter* iter) {
  Dict dict;
  if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_ARRAY) return dict;
  DBusMessageIter arr;
  dbus_message_iter_recurse(iter, &arr);
  while (dbus_message_iter_get_arg_type(&arr) != DBUS_TYPE_INVALID) {
    DBusMessageIter entry;
    dbus_message_iter_recurse(&arr, &entry);
    const char* key = nullptr;
    dbus_message_iter_get_basic(&entry, &key);
    dbus_message_iter_next(&entry);
    if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
      DBusMessageIter var;
      dbus_message_iter_recurse(&entry, &var);
      Variant v;
      switch (dbus_message_iter_get_arg_type(&var)) {
        case DBUS_TYPE_UINT32: {
          dbus_uint32_t x = 0;
          dbus_message_iter_get_basic(&var, &x);
          v = Variant::Uint32(x);
          break;
        }
        case DBUS_TYPE_STRING: {
          const char* s = nullptr;
          dbus_message_iter_get_basic(&var, &s);
          if (s != nullptr) v = Variant::String(s);
          break;
        }
        case DBUS_TYPE_BOOLEAN: {
          dbus_bool_t b = 0;
          dbus_message_iter_get_basic(&var, &b);
          v = Variant::Bool(b != 0);
          break;
        }
        default:
          break;
      }
      if (key != nullptr) dict[std::string(key)] = v;
    }
    dbus_message_iter_next(&arr);
  }
  return dict;
}

// Appends a "key"/value pair as an a{sv} entry of the open array "arr".
void AppendDictEntry(DBusMessageIter* arr, const char* key, const Variant& value) {
  DBusMessageIter entry;
  dbus_message_iter_open_container(arr, DBUS_TYPE_DICT_ENTRY, nullptr, &entry);
  const char* k = key;
  dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k);
  DBusMessageIter var;
  dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, VariantTypeSignature(value), &var);
  AppendVariantValue(&var, value);
  dbus_message_iter_close_container(&entry, &var);
  dbus_message_iter_close_container(arr, &entry);
}

// Replies with an "a{sv}" dict.
void AppendDictReply(DBusMessage* reply, const Dict& dict) {
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  DBusMessageIter arr;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &arr);
  for (const auto& kv : dict) AppendDictEntry(&arr, kv.first.c_str(), kv.second);
  dbus_message_iter_close_container(&iter, &arr);
}

// Replies with a single out argument of type "v" (the Variant).
void AppendReadReply(DBusMessage* reply, const Variant& value_in) {
  Variant value = value_in;
  const char* sig = VariantTypeSignature(value);
  if (sig == nullptr) {
    value = Variant::String("");
    sig = VariantTypeSignature(value);
  }
  DBusMessageIter iter;
  dbus_message_iter_init_append(reply, &iter);
  DBusMessageIter var;
  dbus_message_iter_open_container(&iter, DBUS_TYPE_VARIANT, sig, &var);
  AppendVariantValue(&var, value);
  dbus_message_iter_close_container(&iter, &var);
}

void SendReply(DBusConnection* conn, DBusMessage* reply) {
  dbus_connection_send(conn, reply, nullptr);
  dbus_message_unref(reply);
}

void ReplyError(DBusConnection* conn, DBusMessage* msg) {
  std::string text = "no such method: " + std::string(dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "");
  DBusMessage* err = dbus_message_new_error(msg, "org.freedesktop.DBus.Error.UnknownMethod", text.c_str());
  if (err != nullptr) {
    dbus_connection_send(conn, err, nullptr);
    dbus_message_unref(err);
  }
}

DBusHandlerResult OnMessage(DBusConnection* conn, DBusMessage* msg, void* user_data) {
  DaemonRuntime* runtime = static_cast<DaemonRuntime*>(user_data);
  PortalDaemon* daemon = runtime->daemon;
  const std::string iface = dbus_message_get_interface(msg) ? dbus_message_get_interface(msg) : "";
  const std::string member = dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "";

  // ---- org.freedesktop.DBus.Peer.Ping ----
  if (iface == "org.freedesktop.DBus.Peer" && member == "Ping") {
    SendReply(conn, dbus_message_new_method_return(msg));
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  // ---- org.freedesktop.DBus.Introspectable.Introspect ----
  if (iface == "org.freedesktop.DBus.Introspectable" && member == "Introspect") {
    DBusMessage* reply = dbus_message_new_method_return(msg);
    std::string xml = daemon->GenerateIntrospectionXML();
    const char* data = xml.c_str();
    DBusMessageIter iter;
    dbus_message_iter_init_append(reply, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &data);
    SendReply(conn, reply);
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  if (iface == PortalDaemon::kInterfaceScreenshot && member == "Screenshot") {
    if (daemon->HandleScreenshotMethod(conn, msg)) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
  }

#if __has_include("screencast_session.h")
  if (runtime->screencast != nullptr &&
      runtime->screencast->HandleMainPathMessage(conn, msg)) {
    return DBUS_HANDLER_RESULT_HANDLED;
  }
#endif

  ReplyError(conn, msg);
  return DBUS_HANDLER_RESULT_HANDLED;
}

DBusHandlerResult OnSignalFilter(DBusConnection* conn, DBusMessage* msg, void* user_data) {
  (void)conn;
  DaemonRuntime* runtime = static_cast<DaemonRuntime*>(user_data);
  if (dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged")) {
    const char* name = nullptr;
    const char* old_owner = nullptr;
    const char* new_owner = nullptr;
    if (dbus_message_get_args(msg, nullptr,
                              DBUS_TYPE_STRING, &name,
                              DBUS_TYPE_STRING, &old_owner,
                              DBUS_TYPE_STRING, &new_owner,
                              DBUS_TYPE_INVALID)) {
      if (name != nullptr && new_owner != nullptr) {
        runtime->daemon->OnNameOwnerChanged(name, new_owner);
#if __has_include("screencast_session.h")
        if (runtime->screencast != nullptr) {
          runtime->screencast->OnNameOwnerChanged(name, new_owner);
        }
#endif
      }
    }
  }
  return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

}  // namespace

int RunDaemon(PortalDaemon* daemon) {
  DaemonRuntime runtime;
  runtime.daemon = daemon;
#if __has_include("screencast_session.h")
  ScreencastManager screencast;
  runtime.screencast = &screencast;
#endif
  DBusError err;
  dbus_error_init(&err);
  DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
  if (conn == nullptr) {
    std::fprintf(stderr, "xdg-desktop-portal-ash: cannot connect to the session bus: %s\n",
                 err.message != nullptr ? err.message : "unknown error");
    dbus_error_free(&err);
    return 1;
  }
  dbus_connection_set_exit_on_disconnect(conn, 0);

  DBusObjectPathVTable vtable;
  std::memset(&vtable, 0, sizeof(vtable));
  vtable.message_function = &OnMessage;
  if (!dbus_connection_register_object_path(conn, PortalDaemon::kObjectPath, &vtable, &runtime)) {
    std::fprintf(stderr, "xdg-desktop-portal-ash: failed to register %s\n", PortalDaemon::kObjectPath);
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    dbus_error_free(&err);
    return 1;
  }
  daemon->SetConnection(conn);
#if __has_include("screencast_session.h")
  screencast.SetConnection(conn);
#endif

  DBusError name_err;
  dbus_error_init(&name_err);
  dbus_bus_request_name(conn, PortalDaemon::kBusName, DBUS_NAME_FLAG_DO_NOT_QUEUE, &name_err);
  if (dbus_error_is_set(&name_err)) {
    std::fprintf(stderr, "xdg-desktop-portal-ash: warning: %s\n",
                 name_err.message != nullptr ? name_err.message : "could not become the owner of the name");
    dbus_error_free(&name_err);
  }

  std::fprintf(stderr, "xdg-desktop-portal-ash: serving %s on %s\n",
               PortalDaemon::kBusName, PortalDaemon::kObjectPath);

  const char* kNameOwnerMatch =
      "type='signal',sender='org.freedesktop.DBus',"
      "interface='org.freedesktop.DBus',member='NameOwnerChanged'";
  DBusError match_err;
  dbus_error_init(&match_err);
  dbus_bus_add_match(conn, kNameOwnerMatch, &match_err);
  if (dbus_error_is_set(&match_err)) {
    std::fprintf(stderr, "xdg-desktop-portal-ash: warning: %s\n",
                 match_err.message != nullptr ? match_err.message : "could not watch caller disconnects");
    dbus_error_free(&match_err);
  }
  dbus_connection_add_filter(conn, &OnSignalFilter, &runtime, nullptr);

  std::signal(SIGTERM, HandleSignal);
  std::signal(SIGINT, HandleSignal);

  while (g_running) {
    daemon->Tick(conn);
#if __has_include("screencast_session.h")
    screencast.Tick(conn);
#endif
    dbus_connection_read_write(conn, 20);
    while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
    }
    daemon->Tick(conn);
#if __has_include("screencast_session.h")
    screencast.Tick(conn);
#endif
  }

  dbus_connection_remove_filter(conn, &OnSignalFilter, &runtime);
#if __has_include("screencast_session.h")
  screencast.Shutdown();
#endif
  daemon->Shutdown();
  dbus_bus_remove_match(conn, kNameOwnerMatch, nullptr);
  dbus_bus_release_name(conn, PortalDaemon::kBusName, nullptr);
  dbus_connection_close(conn);
  dbus_connection_unref(conn);
  dbus_error_free(&err);
  return 0;
}

}  // namespace ash
