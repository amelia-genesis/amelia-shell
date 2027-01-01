#ifndef XDG_DESKTOP_PORTAL_ASH_SCREENCAST_SESSION_H
#define XDG_DESKTOP_PORTAL_ASH_SCREENCAST_SESSION_H

#include <dbus/dbus.h>

#include <memory>
#include <string>

namespace ash {

struct ScreencastManagerImpl;

class ScreencastManager {
 public:
  ScreencastManager();
  ~ScreencastManager();

  ScreencastManager(const ScreencastManager&) = delete;
  ScreencastManager& operator=(const ScreencastManager&) = delete;

  void SetConnection(DBusConnection* connection);
  bool HandleMainPathMessage(DBusConnection* connection, DBusMessage* message);
  DBusHandlerResult HandleObjectMessage(DBusConnection* connection, DBusMessage* message);
  void OnNameOwnerChanged(const std::string& name, const std::string& new_owner);
  void Tick(DBusConnection* connection);
  bool HasActiveSessions() const;
  void Shutdown();

 private:
  std::unique_ptr<ScreencastManagerImpl> impl_;
};

}

#endif