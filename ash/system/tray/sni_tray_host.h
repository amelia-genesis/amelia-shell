// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_SYSTEM_TRAY_SNI_TRAY_HOST_H_
#define ASH_SYSTEM_TRAY_SNI_TRAY_HOST_H_

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/object_path.h"
#include "ui/gfx/image/image_skia.h"

namespace dbus {
class Bus;
class MessageReader;
class ObjectProxy;
class Response;
class Signal;
}  // namespace dbus

namespace ui {
class SimpleMenuModel;
}  // namespace ui

namespace ash {

class ImagedTrayIcon;
class SniTrayHost;
class StatusAreaWidget;

// A node of a com.canonical.dbusmenu tree, as returned by
// StatusNotifierItemClient::FetchLayout().
struct SniMenuNode {
  int32_t id = 0;
  std::u16string label;
  bool visible = true;
  bool is_separator = false;
};

// Client proxy of a third-party "org.kde.StatusNotifierItem": reads
// IconName()/IconPixmap()/Tooltip() over D-Bus and dispatches the
// com.canonical.dbusmenu calls (AboutToShow/Event).
class StatusNotifierItemClient {
 public:
  // Details of a registered SNI item, read over D-Bus.
  struct ItemDetails {
    std::string item_path;
    std::string status;
    std::string icon_theme_path;
    std::u16string icon_name;
    std::u16string summary;
    std::u16string body;
    gfx::ImageSkia image;
  };

  StatusNotifierItemClient(dbus::Bus* bus,
                           const std::string& item_service_or_path,
                           const std::string& sender,
                           base::RepeatingClosure on_changed = base::RepeatingClosure());
  ~StatusNotifierItemClient() = default;

  // Reads IconName/IconPixmap/Tooltip and runs |done| with the details.
  void FetchDetails(base::OnceCallback<void(ItemDetails)> done);

  // Calls the org.kde.StatusNotifierItem "Activate" method.
  void RequestActivation();

  // Calls com.canonical.dbusmenu.GetLayout(parent_id, -1, {}) and runs |done|
  // with the flattened menu nodes.
  void FetchLayout(
      int32_t parent_id,
      base::OnceCallback<void(std::vector<SniMenuNode>)> done);

  // Calls com.canonical.dbusmenu.AboutToShow(node_id).
  void AboutToShow(int32_t node_id);

  // Calls com.canonical.dbusmenu.Event(node_id, event_type, variant, ts).
  void RequestEvent(const std::string& event_type,
                    int32_t node_id,
                    uint64_t timestamp);

  const dbus::ObjectPath& object_path() const { return object_path_; }
  const std::string& destination() const { return destination_; }

 private:
  void OnGetAllPropertiesResponse(base::OnceCallback<void(ItemDetails)> done,
                                  dbus::Response* response);
  void OnSignalChanged(dbus::Signal* signal);
  void OnSignalConnected(const std::string& interface_name,
                         const std::string& signal_name,
                         bool success);
  void OnLayoutResponse(
      base::OnceCallback<void(std::vector<SniMenuNode>)> done,
      dbus::Response* response);
  void OnMenuChildren(dbus::MessageReader* children_reader,
                      std::vector<SniMenuNode>* nodes);
  void OnVoidResponse(dbus::Response* response);

  static gfx::ImageSkia ConvertArgbPixmap(int32_t width,
                                          int32_t height,
                                          base::span<const uint8_t> data);

  raw_ptr<dbus::Bus> bus_ = nullptr;
  raw_ptr<dbus::ObjectProxy> proxy_ = nullptr;
  raw_ptr<dbus::ObjectProxy> menu_proxy_ = nullptr;
  std::string destination_;
  dbus::ObjectPath object_path_;
  dbus::ObjectPath menu_object_path_{"/MenuBar"};
  base::RepeatingClosure on_changed_;
  bool signals_connected_ = false;
  base::WeakPtrFactory<StatusNotifierItemClient> weak_ptr_factory_{this};
};

// The SNI host: owns the org.kde.StatusNotifierWatcher and
// org.kde.StatusNotifierHost services and mounts a status tray icon per
// registered item.
class SniTrayHost {
 public:
  // Creates the watcher and host services on the session bus. Returns the
  // host instance.
  static std::unique_ptr<SniTrayHost> Create();

  SniTrayHost(const SniTrayHost&) = delete;
  SniTrayHost& operator=(const SniTrayHost&) = delete;
  ~SniTrayHost();

  // Called by the watcher when an item registers; mounts a tray icon.
  void OnItemRegistered(const std::string& item_service_or_path,
                        const std::string& sender);

  // Called by the watcher when an SNI host registers.
  void OnHostRegistered();

  const std::vector<std::string>& registered_items() const {
    return registered_items_;
  }
  bool is_host_registered() const { return host_registered_; }
  base::WeakPtr<SniTrayHost> GetWeakPtr() {
    return weak_ptr_factory_.GetWeakPtr();
  }

 private:
  class SniRemoteMenuDelegate;

  struct ItemState {
    std::string registration_key;
    int64_t display_id = -1;
    bool mounted = false;
    std::unique_ptr<StatusNotifierItemClient> client;
    base::RepeatingClosure activate;
    std::unique_ptr<SniRemoteMenuDelegate> menu_delegate;
  };

  explicit SniTrayHost(scoped_refptr<dbus::Bus> bus);

  void RefreshItem(int64_t tray_id);
  void OnNameOwnerChanged(dbus::Signal* signal);
  void OnDBusSignalConnected(const std::string& interface_name,
                             const std::string& signal_name,
                             bool success);
  // Mounts the tray icon described by |details| and attaches the SNI context
  // menu / activate dispatch when the icon is found.
  void MountItem(int64_t tray_id,
                 const StatusNotifierItemClient::ItemDetails& details);
  void OnDetails(int64_t tray_id,
                 StatusNotifierItemClient::ItemDetails details);
  void OnLayout(int64_t tray_id, std::vector<SniMenuNode> nodes);
  ImagedTrayIcon* FindIcon(int64_t display_id, int64_t tray_id);
  void RequestItemActivation(int64_t tray_id);
  void RequestItemEvent(int64_t tray_id,
                        const std::string& event_type,
                        int32_t node_id,
                        uint64_t timestamp);

  // `bus_` is declared first so it is destroyed after the services that
  // reference it.
  scoped_refptr<dbus::Bus> bus_;
  std::unique_ptr<CrosDBusService> watcher_service_;
  std::unique_ptr<CrosDBusService> host_service_;
  std::vector<std::string> registered_items_;
  bool host_registered_ = false;
  int64_t next_tray_id_ = 100000;
  std::map<int64_t, std::unique_ptr<ItemState>> items_;
  base::WeakPtrFactory<SniTrayHost> weak_ptr_factory_{this};
};

}  // namespace ash

#endif  // ASH_SYSTEM_TRAY_SNI_TRAY_HOST_H_
