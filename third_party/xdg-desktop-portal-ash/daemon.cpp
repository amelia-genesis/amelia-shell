#include "daemon.h"

#if __has_include("screencast_session.h")
#include "screencast_session.h"
#endif

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace ash {
namespace {

struct WatchList {
  std::vector<DBusWatch*> watches;
};

struct TimeoutEntry {
  DBusTimeout* timeout = nullptr;
  std::chrono::steady_clock::time_point deadline;
};

struct TimeoutList {
  std::vector<TimeoutEntry> timeouts;
};

struct DaemonRuntime {
  PortalDaemon* daemon = nullptr;
#if __has_include("screencast_session.h")
  ScreencastManager* screencast = nullptr;
#endif
  WatchList session_watches;
  WatchList system_watches;
  TimeoutList session_timeouts;
  TimeoutList system_timeouts;
  DBusConnection* attached_system_conn = nullptr;
  uint64_t attached_system_gen = 0;
};

volatile sig_atomic_t g_running = 1;
volatile sig_atomic_t g_signal_pipe_write_fd = -1;

void HandleSignal(int) {
  int saved_errno = errno;
  g_running = 0;
  int fd = static_cast<int>(g_signal_pipe_write_fd);
  if (fd >= 0) {
    char b = 1;
    ssize_t ignored = ::write(fd, &b, 1);
    (void)ignored;
  }
  errno = saved_errno;
}

dbus_bool_t AddWatch(DBusWatch* watch, void* data) {
  auto* list = static_cast<WatchList*>(data);
  if (list != nullptr && watch != nullptr) {
    list->watches.push_back(watch);
  }
  return TRUE;
}

void RemoveWatch(DBusWatch* watch, void* data) {
  auto* list = static_cast<WatchList*>(data);
  if (list == nullptr || watch == nullptr) return;
  auto it = std::find(list->watches.begin(), list->watches.end(), watch);
  if (it != list->watches.end()) {
    list->watches.erase(it);
  }
}

void ToggleWatch(DBusWatch*, void*) {}

dbus_bool_t AddTimeout(DBusTimeout* timeout, void* data) {
  auto* list = static_cast<TimeoutList*>(data);
  if (list != nullptr && timeout != nullptr) {
    TimeoutEntry entry;
    entry.timeout = timeout;
    entry.deadline = std::chrono::steady_clock::now() +
                     std::chrono::milliseconds(dbus_timeout_get_interval(timeout));
    list->timeouts.push_back(entry);
  }
  return TRUE;
}

void RemoveTimeout(DBusTimeout* timeout, void* data) {
  auto* list = static_cast<TimeoutList*>(data);
  if (list == nullptr || timeout == nullptr) return;
  auto it = std::find_if(
      list->timeouts.begin(), list->timeouts.end(),
      [timeout](const TimeoutEntry& e) { return e.timeout == timeout; });
  if (it != list->timeouts.end()) {
    list->timeouts.erase(it);
  }
}

void ToggleTimeout(DBusTimeout* timeout, void* data) {
  auto* list = static_cast<TimeoutList*>(data);
  if (list == nullptr || timeout == nullptr) return;
  for (auto& entry : list->timeouts) {
    if (entry.timeout == timeout) {
      entry.deadline =
          std::chrono::steady_clock::now() +
          std::chrono::milliseconds(dbus_timeout_get_interval(timeout));
      break;
    }
  }
}

void AttachIO(DBusConnection* conn, WatchList* watches, TimeoutList* timeouts) {
  if (conn == nullptr) return;
  if (watches != nullptr) {
    dbus_connection_set_watch_functions(conn, &AddWatch, &RemoveWatch,
                                        &ToggleWatch, watches, nullptr);
  }
  if (timeouts != nullptr) {
    dbus_connection_set_timeout_functions(conn, &AddTimeout, &RemoveTimeout,
                                          &ToggleTimeout, timeouts, nullptr);
  }
}

void DetachIO(DBusConnection* conn, WatchList* watches, TimeoutList* timeouts) {
  if (conn != nullptr) {
    dbus_connection_set_watch_functions(conn, nullptr, nullptr, nullptr,
                                        nullptr, nullptr);
    dbus_connection_set_timeout_functions(conn, nullptr, nullptr, nullptr,
                                          nullptr, nullptr);
  }
  if (watches != nullptr) watches->watches.clear();
  if (timeouts != nullptr) timeouts->timeouts.clear();
}

void SyncSystemIO(DaemonRuntime* runtime) {
  DBusConnection* sys_conn = runtime->daemon->system_connection();
  uint64_t gen = runtime->daemon->system_connection_generation();
  if (sys_conn != runtime->attached_system_conn ||
      gen != runtime->attached_system_gen) {
    if (runtime->attached_system_conn != nullptr) {
      DetachIO(runtime->attached_system_conn, &runtime->system_watches,
               &runtime->system_timeouts);
    }
    runtime->attached_system_conn = sys_conn;
    runtime->attached_system_gen = gen;
    if (sys_conn != nullptr) {
      AttachIO(sys_conn, &runtime->system_watches, &runtime->system_timeouts);
    }
  }
}

void HandleReadyWatches(const WatchList& list,
                        const std::vector<struct pollfd>& pfds,
                        const std::vector<std::pair<size_t, DBusWatch*>>& map) {
  for (const auto& entry : map) {
    short revents = pfds[entry.first].revents;
    if (revents == 0) continue;
    if (std::find(list.watches.begin(), list.watches.end(), entry.second) ==
        list.watches.end()) {
      continue;
    }
    if (!dbus_watch_get_enabled(entry.second)) continue;
    unsigned int flags = 0;
    if (revents & POLLIN) flags |= DBUS_WATCH_READABLE;
    if (revents & POLLOUT) flags |= DBUS_WATCH_WRITABLE;
    if (revents & POLLERR) flags |= DBUS_WATCH_ERROR;
    if (revents & POLLHUP) flags |= DBUS_WATCH_HANGUP;
    if (flags != 0) {
      dbus_watch_handle(entry.second, flags);
    }
  }
}

void DispatchExpiredTimeouts(TimeoutList* list) {
  if (list == nullptr || list->timeouts.empty()) return;
  auto now = std::chrono::steady_clock::now();
  std::vector<DBusTimeout*> expired;
  for (const auto& entry : list->timeouts) {
    if (dbus_timeout_get_enabled(entry.timeout) && now >= entry.deadline) {
      expired.push_back(entry.timeout);
    }
  }
  for (DBusTimeout* timeout : expired) {
    auto it = std::find_if(
        list->timeouts.begin(), list->timeouts.end(),
        [timeout](const TimeoutEntry& e) { return e.timeout == timeout; });
    if (it == list->timeouts.end() || !dbus_timeout_get_enabled(timeout)) {
      continue;
    }
    it->deadline = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(dbus_timeout_get_interval(timeout));
    dbus_timeout_handle(timeout);
  }
}

int NextTimeoutMs(const TimeoutList& list) {
  if (list.timeouts.empty()) return -1;
  auto now = std::chrono::steady_clock::now();
  bool found = false;
  int best = 0;
  for (const auto& entry : list.timeouts) {
    if (!dbus_timeout_get_enabled(entry.timeout)) continue;
    auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(
                    entry.deadline - now)
                    .count();
    int ms = diff <= 0 ? 0 : static_cast<int>(std::min<long long>(diff, 60000));
    if (!found || ms < best) {
      best = ms;
      found = true;
    }
  }
  return found ? best : -1;
}

void SendReply(DBusConnection* conn, DBusMessage* reply) {
  dbus_connection_send(conn, reply, nullptr);
  dbus_message_unref(reply);
}

void ReplyError(DBusConnection* conn, DBusMessage* msg) {
  std::string text =
      "no such method: " +
      std::string(dbus_message_get_member(msg) ? dbus_message_get_member(msg)
                                               : "");
  DBusMessage* err = dbus_message_new_error(
      msg, "org.freedesktop.DBus.Error.UnknownMethod", text.c_str());
  if (err != nullptr) {
    dbus_connection_send(conn, err, nullptr);
    dbus_message_unref(err);
  }
}

DBusHandlerResult OnMessage(DBusConnection* conn,
                            DBusMessage* msg,
                            void* user_data) {
  if (msg == nullptr ||
      dbus_message_get_type(msg) != DBUS_MESSAGE_TYPE_METHOD_CALL) {
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }
  DaemonRuntime* runtime = static_cast<DaemonRuntime*>(user_data);
  PortalDaemon* daemon = runtime->daemon;
  const std::string iface =
      dbus_message_get_interface(msg) ? dbus_message_get_interface(msg) : "";
  const std::string member =
      dbus_message_get_member(msg) ? dbus_message_get_member(msg) : "";

  if (iface == "org.freedesktop.DBus.Peer" && member == "Ping") {
    SendReply(conn, dbus_message_new_method_return(msg));
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  if (iface == "org.freedesktop.DBus.Introspectable" &&
      member == "Introspect") {
    DBusMessage* reply = dbus_message_new_method_return(msg);
    std::string xml = daemon->GenerateIntrospectionXML();
    const char* data = xml.c_str();
    DBusMessageIter iter;
    dbus_message_iter_init_append(reply, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &data);
    SendReply(conn, reply);
    return DBUS_HANDLER_RESULT_HANDLED;
  }

  if (iface == "org.freedesktop.DBus.Properties") {
    if (daemon->HandlePropertiesMessage(conn, msg)) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
  }

  if (iface == PortalDaemon::kInterfaceSettings) {
    if (daemon->HandleSettingsMethod(conn, msg)) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
  }

  if (iface == PortalDaemon::kInterfaceScreenshot && member == "Screenshot") {
    if (daemon->HandleScreenshotMethod(conn, msg)) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
  }

  if (iface == PortalDaemon::kInterfaceScreenshot && member == "PickColor") {
    if (daemon->HandlePickColorMethod(conn, msg)) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
  }

  if (iface == PortalDaemon::kInterfaceWallpaper &&
      member == "SetWallpaperURI") {
    if (daemon->HandleWallpaperMethod(conn, msg)) {
      return DBUS_HANDLER_RESULT_HANDLED;
    }
  }

  if (iface == PortalDaemon::kInterfaceInhibit && member == "Inhibit") {
    if (daemon->HandleInhibitMethod(conn, msg)) {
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

DBusHandlerResult OnSignalFilter(DBusConnection* conn,
                                 DBusMessage* msg,
                                 void* user_data) {
  (void)conn;
  DaemonRuntime* runtime = static_cast<DaemonRuntime*>(user_data);
  if (dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged")) {
    const char* name = nullptr;
    const char* old_owner = nullptr;
    const char* new_owner = nullptr;
    if (dbus_message_get_args(msg, nullptr, DBUS_TYPE_STRING, &name,
                              DBUS_TYPE_STRING, &old_owner, DBUS_TYPE_STRING,
                              &new_owner, DBUS_TYPE_INVALID)) {
      if (name != nullptr && new_owner != nullptr) {
        runtime->daemon->OnNameOwnerChanged(name, new_owner);
#if __has_include("screencast_session.h")
        if (runtime->screencast != nullptr) {
          runtime->screencast->OnNameOwnerChanged(name, new_owner);
        }
#endif
      }
    }
  } else if (dbus_message_is_signal(msg, PortalDaemon::kPortalBridgeInterface,
                                    "AppearanceChanged")) {
    runtime->daemon->OnAppearanceChangedSignal(msg);
  }
  return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

void DrainConnection(DBusConnection* conn) {
  if (conn == nullptr) return;
  while (dbus_connection_dispatch(conn) == DBUS_DISPATCH_DATA_REMAINS) {
  }
  dbus_connection_flush(conn);
}

int MinTimeout(int a, int b) {
  if (a < 0) return b;
  if (b < 0) return a;
  return std::min(a, b);
}

}

int RunDaemon(PortalDaemon* daemon) {
  DaemonRuntime runtime;
  runtime.daemon = daemon;
#if __has_include("screencast_session.h")
  ScreencastManager screencast;
  runtime.screencast = &screencast;
#endif
  int sig_pipe[2] = {-1, -1};
  if (::pipe(sig_pipe) == 0) {
    ::fcntl(sig_pipe[0], F_SETFL, O_NONBLOCK);
    ::fcntl(sig_pipe[1], F_SETFL, O_NONBLOCK);
    ::fcntl(sig_pipe[0], F_SETFD, FD_CLOEXEC);
    ::fcntl(sig_pipe[1], F_SETFD, FD_CLOEXEC);
    g_signal_pipe_write_fd = sig_pipe[1];
  }

  DBusError err;
  dbus_error_init(&err);
  DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
  if (conn == nullptr) {
    std::fprintf(
        stderr, "xdg-desktop-portal-ash: cannot connect to the session bus: %s\n",
        err.message != nullptr ? err.message : "unknown error");
    dbus_error_free(&err);
    if (sig_pipe[0] >= 0) ::close(sig_pipe[0]);
    if (sig_pipe[1] >= 0) ::close(sig_pipe[1]);
    g_signal_pipe_write_fd = -1;
    return 1;
  }
  dbus_connection_set_exit_on_disconnect(conn, 0);

  DBusObjectPathVTable vtable;
  std::memset(&vtable, 0, sizeof(vtable));
  vtable.message_function = &OnMessage;
  if (!dbus_connection_register_object_path(conn, PortalDaemon::kObjectPath,
                                            &vtable, &runtime)) {
    std::fprintf(stderr, "xdg-desktop-portal-ash: failed to register %s\n",
                 PortalDaemon::kObjectPath);
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    dbus_error_free(&err);
    if (sig_pipe[0] >= 0) ::close(sig_pipe[0]);
    if (sig_pipe[1] >= 0) ::close(sig_pipe[1]);
    g_signal_pipe_write_fd = -1;
    return 1;
  }

  const char* kNameOwnerMatch =
      "type='signal',sender='org.freedesktop.DBus',"
      "interface='org.freedesktop.DBus',member='NameOwnerChanged'";
  const char* kAppearanceMatch =
      "type='signal',sender='org.amelia.Shell.PortalBridge',"
      "path='/org/amelia/Shell/PortalBridge',"
      "interface='org.amelia.Shell.PortalBridge',"
      "member='AppearanceChanged'";

  AttachIO(conn, &runtime.session_watches, &runtime.session_timeouts);
  dbus_connection_add_filter(conn, &OnSignalFilter, &runtime, nullptr);
  DBusError match_err;
  dbus_error_init(&match_err);
  dbus_bus_add_match(conn, kNameOwnerMatch, &match_err);
  if (dbus_error_is_set(&match_err)) {
    dbus_error_free(&match_err);
  }
  dbus_error_init(&match_err);
  dbus_bus_add_match(conn, kAppearanceMatch, &match_err);
  if (dbus_error_is_set(&match_err)) {
    dbus_error_free(&match_err);
  }

  daemon->SetSystemConnectionWillCloseCallback([&runtime](DBusConnection* c) {
    if (c != nullptr && c == runtime.attached_system_conn) {
      DetachIO(c, &runtime.system_watches, &runtime.system_timeouts);
      runtime.attached_system_conn = nullptr;
    }
  });
  daemon->SetConnection(conn);
#if __has_include("screencast_session.h")
  screencast.SetConnection(conn);
#endif

  DBusError name_err;
  dbus_error_init(&name_err);
  int name_rc = dbus_bus_request_name(conn, PortalDaemon::kBusName,
                                      DBUS_NAME_FLAG_DO_NOT_QUEUE, &name_err);
  if (dbus_error_is_set(&name_err) ||
      name_rc != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
    std::fprintf(stderr, "xdg-desktop-portal-ash: could not acquire %s: %s\n",
                 PortalDaemon::kBusName,
                 dbus_error_is_set(&name_err) && name_err.message != nullptr
                     ? name_err.message
                     : "name already owned");
    if (dbus_error_is_set(&name_err)) {
      dbus_error_free(&name_err);
    }
    dbus_connection_remove_filter(conn, &OnSignalFilter, &runtime);
#if __has_include("screencast_session.h")
    screencast.Shutdown();
#endif
    daemon->Shutdown();
    DetachIO(conn, &runtime.session_watches, &runtime.session_timeouts);
    if (dbus_connection_get_is_connected(conn)) {
      dbus_bus_remove_match(conn, kAppearanceMatch, nullptr);
      dbus_bus_remove_match(conn, kNameOwnerMatch, nullptr);
    }
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    dbus_error_free(&err);
    if (sig_pipe[0] >= 0) ::close(sig_pipe[0]);
    if (sig_pipe[1] >= 0) ::close(sig_pipe[1]);
    g_signal_pipe_write_fd = -1;
    return 1;
  }

  std::fprintf(stderr, "xdg-desktop-portal-ash: serving %s on %s\n",
               PortalDaemon::kBusName, PortalDaemon::kObjectPath);
  std::fflush(stderr);

  g_running = 1;
  std::signal(SIGTERM, HandleSignal);
  std::signal(SIGINT, HandleSignal);

  while (g_running && dbus_connection_get_is_connected(conn)) {
    SyncSystemIO(&runtime);

    daemon->Tick(conn);
#if __has_include("screencast_session.h")
    screencast.Tick(conn);
#endif
    DrainConnection(conn);
    SyncSystemIO(&runtime);
    if (runtime.attached_system_conn != nullptr) {
      DrainConnection(runtime.attached_system_conn);
    }
    DispatchExpiredTimeouts(&runtime.session_timeouts);
    DispatchExpiredTimeouts(&runtime.system_timeouts);
    SyncSystemIO(&runtime);

    if (!dbus_connection_get_is_connected(conn)) {
      break;
    }

    if (dbus_connection_get_dispatch_status(conn) ==
            DBUS_DISPATCH_DATA_REMAINS ||
        (runtime.attached_system_conn != nullptr &&
         dbus_connection_get_dispatch_status(runtime.attached_system_conn) ==
             DBUS_DISPATCH_DATA_REMAINS)) {
      continue;
    }

    std::vector<struct pollfd> pfds;
    std::vector<std::pair<size_t, DBusWatch*>> session_map;
    std::vector<std::pair<size_t, DBusWatch*>> system_map;

    size_t sig_idx = static_cast<size_t>(-1);
    if (sig_pipe[0] >= 0) {
      sig_idx = pfds.size();
      pfds.push_back({sig_pipe[0], POLLIN, 0});
    }

    auto push_watches = [&](const WatchList& list,
                            std::vector<std::pair<size_t, DBusWatch*>>* out) {
      for (DBusWatch* watch : list.watches) {
        if (!dbus_watch_get_enabled(watch)) continue;
        int fd = dbus_watch_get_unix_fd(watch);
        if (fd < 0) continue;
        unsigned int flags = dbus_watch_get_flags(watch);
        short events = 0;
        if (flags & DBUS_WATCH_READABLE) events |= POLLIN;
        if (flags & DBUS_WATCH_WRITABLE) events |= POLLOUT;
        if (events == 0) continue;
        out->push_back({pfds.size(), watch});
        pfds.push_back({fd, events, 0});
      }
    };

    push_watches(runtime.session_watches, &session_map);
    push_watches(runtime.system_watches, &system_map);

    int timeout_ms = daemon->NextDeadlineMs();
    timeout_ms = MinTimeout(timeout_ms, NextTimeoutMs(runtime.session_timeouts));
    timeout_ms = MinTimeout(timeout_ms, NextTimeoutMs(runtime.system_timeouts));
    if (daemon->HasActiveCaptureWork()) {
      timeout_ms = MinTimeout(timeout_ms, 15);
    }
#if __has_include("screencast_session.h")
    if (screencast.HasActiveSessions()) {
      timeout_ms = MinTimeout(timeout_ms, 20);
    }
#endif
    if (pfds.empty() && timeout_ms < 0) {
      timeout_ms = 250;
    }

    int ready = ::poll(pfds.data(), pfds.size(), timeout_ms);
    if (ready > 0) {
      if (sig_idx != static_cast<size_t>(-1) &&
          (pfds[sig_idx].revents & POLLIN)) {
        char buf[16];
        while (::read(sig_pipe[0], buf, sizeof(buf)) > 0) {
        }
      }
      HandleReadyWatches(runtime.session_watches, pfds, session_map);
      SyncSystemIO(&runtime);
      HandleReadyWatches(runtime.system_watches, pfds, system_map);
    }

    DispatchExpiredTimeouts(&runtime.session_timeouts);
    DispatchExpiredTimeouts(&runtime.system_timeouts);
    DrainConnection(conn);
    SyncSystemIO(&runtime);
    if (runtime.attached_system_conn != nullptr) {
      DrainConnection(runtime.attached_system_conn);
    }
    daemon->Tick(conn);
#if __has_include("screencast_session.h")
    screencast.Tick(conn);
#endif
  }

  std::signal(SIGTERM, SIG_DFL);
  std::signal(SIGINT, SIG_DFL);
  dbus_connection_remove_filter(conn, &OnSignalFilter, &runtime);
#if __has_include("screencast_session.h")
  screencast.Shutdown();
#endif
  if (runtime.attached_system_conn != nullptr) {
    DetachIO(runtime.attached_system_conn, &runtime.system_watches,
             &runtime.system_timeouts);
    runtime.attached_system_conn = nullptr;
  }
  daemon->Shutdown();
  DetachIO(conn, &runtime.session_watches, &runtime.session_timeouts);
  if (dbus_connection_get_is_connected(conn)) {
    dbus_bus_remove_match(conn, kAppearanceMatch, nullptr);
    dbus_bus_remove_match(conn, kNameOwnerMatch, nullptr);
    dbus_bus_release_name(conn, PortalDaemon::kBusName, nullptr);
  }
  dbus_connection_close(conn);
  dbus_connection_unref(conn);
  dbus_error_free(&err);
  g_signal_pipe_write_fd = -1;
  if (sig_pipe[0] >= 0) ::close(sig_pipe[0]);
  if (sig_pipe[1] >= 0) ::close(sig_pipe[1]);
  return 0;
}

}
