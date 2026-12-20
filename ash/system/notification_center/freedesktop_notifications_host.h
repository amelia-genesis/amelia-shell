// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_SYSTEM_NOTIFICATION_CENTER_FREEDESKTOP_NOTIFICATIONS_HOST_H_
#define ASH_SYSTEM_NOTIFICATION_CENTER_FREEDESKTOP_NOTIFICATIONS_HOST_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ash/ash_export.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/object_path.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/message_center/message_center_observer.h"

namespace dbus {
class Bus;
class ExportedObject;
class MethodCall;
}  // namespace dbus

namespace ash {

ASH_EXPORT std::u16string SanitizeNotificationMarkup(std::string_view raw_body);

class ASH_EXPORT FreedesktopNotificationsHost
    : public message_center::MessageCenterObserver {
 public:
  // Creates and starts the host service. Returns the host instance.
  static std::unique_ptr<FreedesktopNotificationsHost> Create();

  FreedesktopNotificationsHost(const FreedesktopNotificationsHost&) = delete;
  FreedesktopNotificationsHost& operator=(
      const FreedesktopNotificationsHost&) = delete;
  ~FreedesktopNotificationsHost() override;

  base::WeakPtr<FreedesktopNotificationsHost> GetWeakPtr() {
    return weak_ptr_factory_.GetWeakPtr();
  }

  // MessageCenterObserver:
  void OnNotificationRemoved(const std::string& notification_id,
                             bool by_user) override;
  void OnNotificationClicked(
      const std::string& notification_id,
      const std::optional<int>& button_index,
      const std::optional<std::u16string>& reply) override;

 private:
  class FreedesktopNotificationsHostService;

  explicit FreedesktopNotificationsHost(scoped_refptr<dbus::Bus> bus);

  void EmitActionInvoked(uint32_t id, const std::string& action_id);
  void EmitNotificationClosed(uint32_t id, uint32_t reason);
  std::optional<uint32_t> ParseId(const std::string& id);
  uint32_t OnNotify(dbus::MethodCall* call);

  scoped_refptr<dbus::Bus> bus_;
  std::unique_ptr<CrosDBusService> service_;
  scoped_refptr<dbus::ExportedObject> exported_object_;
  std::map<std::string, std::vector<std::string>> actions_by_id_;
  std::map<std::string, uint32_t> close_reasons_;
  uint32_t next_id_ = 1;
  base::WeakPtrFactory<FreedesktopNotificationsHost> weak_ptr_factory_{this};
};

}  // namespace ash

#endif  // ASH_SYSTEM_NOTIFICATION_CENTER_FREEDESKTOP_NOTIFICATIONS_HOST_H_
