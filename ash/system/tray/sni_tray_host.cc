// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/system/tray/sni_tray_host.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "ash/shell.h"
#include "ash/system/status_area_widget.h"
#include "ash/system/tray/imaged_tray_icon.h"
#include "base/functional/callback_helpers.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/utf_string_conversions.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/bus.h"
#include "dbus/exported_object.h"
#include "dbus/message.h"
#include "dbus/object_proxy.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/view.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"

namespace ash {
namespace {

constexpr char kSNIWatcherInterface[] = "org.kde.StatusNotifierWatcher";
constexpr char kSNIWatcherServiceName[] = "org.kde.StatusNotifierWatcher";
constexpr char kSNIWatcherObjectPath[] = "/StatusNotifierWatcher";
constexpr char kSNIItemInterface[] = "org.kde.StatusNotifierItem";
constexpr char kSNIMenuInterface[] = "com.canonical.dbusmenu";
constexpr char kSNIHostInterface[] = "org.kde.StatusNotifierHost";
constexpr char kSNIHostServiceName[] = "org.kde.StatusNotifierHost";
constexpr char kSNIHostObjectPath[] = "/StatusNotifierHost";
constexpr char kDefaultSNIItemObjectPath[] = "/StatusNotifierItem";
constexpr int64_t kCustomTrayIconViewIdOffset = 10000;
constexpr int kSNICallTimeoutMs = 5000;

// ---------------------------------------------------------------------------
// org.kde.StatusNotifierWatcher service.
// ---------------------------------------------------------------------------

class SniStatusNotifierWatcher
    : public CrosDBusService::ServiceProviderInterface {
 public:
  explicit SniStatusNotifierWatcher(base::WeakPtr<SniTrayHost> host)
      : host_(std::move(host)) {}

  void Start(scoped_refptr<dbus::ExportedObject> exported_object) override {
    exported_object_ = exported_object;
    exported_object->ExportMethod(
        kSNIWatcherInterface, "RegisterStatusNotifierItem",
        base::BindRepeating(&SniStatusNotifierWatcher::RegisterStatusNotifierItem,
                            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierWatcher::OnExported));
    exported_object->ExportMethod(
        kSNIWatcherInterface, "RegisterStatusNotifierHost",
        base::BindRepeating(&SniStatusNotifierWatcher::RegisterStatusNotifierHost,
                            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierWatcher::OnExported));
  }

 private:
  static void OnExported(const std::string& interface_name,
                         const std::string& method_name,
                         bool success) {
    if (!success) {
      LOG(ERROR) << "Failed to export " << interface_name << "."
                 << method_name;
    }
  }

  void EmitItemRegistered(const std::string& item) {
    dbus::Signal signal(kSNIWatcherInterface, "StatusNotifierItemRegistered");
    dbus::MessageWriter writer(&signal);
    writer.AppendString(item);
    exported_object_->SendSignal(&signal);
  }

  void RegisterStatusNotifierItem(
      dbus::MethodCall* method_call,
      dbus::ExportedObject::ResponseSender response_sender) {
    std::string service_or_path;
    dbus::MessageReader reader(method_call);
    if (reader.HasMoreData()) {
      reader.PopString(&service_or_path);
    }
    if (std::find(registered_items_.begin(), registered_items_.end(),
                  service_or_path) == registered_items_.end()) {
      registered_items_.push_back(service_or_path);
      EmitItemRegistered(service_or_path);
      if (auto* host = host_.get()) {
        host->OnItemRegistered(service_or_path, method_call->GetSender());
      }
    }
    std::move(response_sender).Run(dbus::Response::FromMethodCall(method_call));
  }

  void RegisterStatusNotifierHost(
      dbus::MethodCall* method_call,
      dbus::ExportedObject::ResponseSender response_sender) {
    std::string service;
    dbus::MessageReader reader(method_call);
    if (reader.HasMoreData()) {
      reader.PopString(&service);
    }
    host_registered_ = true;
    if (auto* host = host_.get()) {
      host->OnHostRegistered();
    }
    std::move(response_sender).Run(dbus::Response::FromMethodCall(method_call));
  }

  base::WeakPtr<SniTrayHost> host_;
  std::vector<std::string> registered_items_;
  bool host_registered_ = false;
  scoped_refptr<dbus::ExportedObject> exported_object_;
  base::WeakPtrFactory<SniStatusNotifierWatcher> weak_ptr_factory_{this};
};

// ---------------------------------------------------------------------------
// org.kde.StatusNotifierHost service.
// ---------------------------------------------------------------------------

class SniStatusNotifierHost
    : public CrosDBusService::ServiceProviderInterface {
 public:
  explicit SniStatusNotifierHost(base::WeakPtr<SniTrayHost> host)
      : host_(std::move(host)) {}

  void Start(scoped_refptr<dbus::ExportedObject> exported_object) override {
    exported_object->ExportMethod(
        kSNIHostInterface, "IsRegistered",
        base::BindRepeating(&SniStatusNotifierHost::IsRegistered,
                            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierHost::OnExported));
  }

 private:
  static void OnExported(const std::string& interface_name,
                         const std::string& method_name,
                         bool success) {
    if (!success) {
      LOG(ERROR) << "Failed to export " << interface_name << "."
                 << method_name;
    }
  }

  void IsRegistered(dbus::MethodCall* method_call,
                    dbus::ExportedObject::ResponseSender response_sender) {
    auto response = dbus::Response::FromMethodCall(method_call);
    dbus::MessageWriter writer(response.get());
    writer.AppendBool(host_ && host_->is_host_registered());
    std::move(response_sender).Run(std::move(response));
  }

  base::WeakPtr<SniTrayHost> host_;
  scoped_refptr<dbus::ExportedObject> exported_object_;
  base::WeakPtrFactory<SniStatusNotifierHost> weak_ptr_factory_{this};
};

}  // namespace

// ---------------------------------------------------------------------------
// SniTrayHost::SniRemoteMenuDelegate: turns SNI menu events into Activates.
// ---------------------------------------------------------------------------

class SniTrayHost::SniRemoteMenuDelegate
    : public ui::SimpleMenuModel::Delegate {
 public:
  SniRemoteMenuDelegate(base::WeakPtr<SniTrayHost> host, int64_t tray_id)
      : host_(std::move(host)), tray_id_(tray_id) {}

  void ExecuteCommand(int command_id, int event_flags) override {
    if (auto* host = host_.get()) {
      host->RequestItemEvent(tray_id_, "clicked", command_id, 0);
    }
  }

 private:
  base::WeakPtr<SniTrayHost> host_;
  int64_t tray_id_;
};

// ---------------------------------------------------------------------------
// SniTrayHost
// ---------------------------------------------------------------------------

std::unique_ptr<SniTrayHost> SniTrayHost::Create() {
  dbus::Bus::Options options;
  options.bus_type = dbus::Bus::SESSION;
  options.connection_type = dbus::Bus::PRIVATE;
  options.disconnected_callback = base::DoNothing();
  auto host = std::unique_ptr<SniTrayHost>(
      new SniTrayHost(base::MakeRefCounted<dbus::Bus>(std::move(options))));
  host->watcher_service_ = CrosDBusService::Create(
      host->bus_.get(), kSNIWatcherServiceName,
      dbus::ObjectPath(kSNIWatcherObjectPath),
      CrosDBusService::CreateServiceProviderList(
          std::make_unique<SniStatusNotifierWatcher>(host->GetWeakPtr())));
  host->host_service_ = CrosDBusService::Create(
      host->bus_.get(), kSNIHostServiceName,
      dbus::ObjectPath(kSNIHostObjectPath),
      CrosDBusService::CreateServiceProviderList(
          std::make_unique<SniStatusNotifierHost>(host->GetWeakPtr())));
  return host;
}

SniTrayHost::SniTrayHost(scoped_refptr<dbus::Bus> bus) : bus_(std::move(bus)) {}

SniTrayHost::~SniTrayHost() {
  // Item clients and services go away before `bus_`, which is destroyed last.
  items_.clear();
  watcher_service_.reset();
  host_service_.reset();
}

void SniTrayHost::OnItemRegistered(const std::string& item_service_or_path,
                                   const std::string& sender) {
  if (std::find(registered_items_.begin(), registered_items_.end(),
                item_service_or_path) != registered_items_.end()) {
    return;
  }
  registered_items_.push_back(item_service_or_path);

  const int64_t tray_id = next_tray_id_++;
  auto state = std::make_unique<ItemState>();
  state->client = std::make_unique<StatusNotifierItemClient>(
      bus_.get(), item_service_or_path, sender);
  state->activate = base::BindRepeating(
      [](base::WeakPtr<SniTrayHost> host, int64_t id) {
        if (auto* tray_host = host.get()) {
          tray_host->RequestItemActivation(id);
        }
      },
      GetWeakPtr(), tray_id);
  auto* client = state->client.get();
  items_.emplace(tray_id, std::move(state));
  client->FetchDetails(
      base::BindOnce(&SniTrayHost::OnDetails, GetWeakPtr(), tray_id));
}

void SniTrayHost::OnHostRegistered() {
  host_registered_ = true;
}

void SniTrayHost::OnDetails(int64_t tray_id,
                            StatusNotifierItemClient::ItemDetails details) {
  auto it = items_.find(tray_id);
  if (it == items_.end() || !it->second->client) {
    return;
  }
  if (auto* screen = display::Screen::Get()) {
    it->second->display_id = screen->GetPrimaryDisplay().id();
  }
  MountItem(tray_id, details);
  it->second->client->FetchLayout(
      0, base::BindOnce(&SniTrayHost::OnLayout, GetWeakPtr(), tray_id));
}

void SniTrayHost::MountItem(
    int64_t tray_id,
    const StatusNotifierItemClient::ItemDetails& details) {
  auto it = items_.find(tray_id);
  if (it == items_.end()) {
    return;
  }
  const int64_t display_id = it->second->display_id;
  auto* root_window = Shell::Get()->GetRootWindowForDisplayId(display_id);
  if (!root_window) {
    return;
  }
  auto* status_area = StatusAreaWidget::ForWindow(root_window);
  if (!status_area) {
    return;
  }

  TrayIconConfiguration configuration;
  configuration.id = tray_id;
  if (!details.image.isNull()) {
    configuration.image = details.image;
  }
  configuration.tool_tip =
      details.summary.empty() ? details.icon_name : details.summary;
  Shell::Get()->AddStatusTrayIcon(configuration, display_id,
                                  it->second->activate);

  if (auto* icon = FindIcon(display_id, tray_id)) {
    icon->SetActivatedCallback(it->second->activate);
  }
}

void SniTrayHost::OnLayout(int64_t tray_id, std::vector<SniMenuNode> nodes) {
  auto it = items_.find(tray_id);
  if (it == items_.end() || !it->second->client) {
    return;
  }
  if (ImagedTrayIcon* icon = FindIcon(it->second->display_id, tray_id)) {
    it->second->menu_delegate =
        std::make_unique<SniRemoteMenuDelegate>(GetWeakPtr(), tray_id);
    auto model =
        std::make_unique<ui::SimpleMenuModel>(it->second->menu_delegate.get());
    for (const auto& node : nodes) {
      if (node.visible) {
        model->AddItem(node.id, node.label);
      }
    }
    icon->SetContextMenuModel(std::move(model),
                              it->second->menu_delegate.get());
  }
}

ImagedTrayIcon* SniTrayHost::FindIcon(int64_t display_id, int64_t tray_id) {
  auto* root_window = Shell::Get()->GetRootWindowForDisplayId(display_id);
  if (!root_window) {
    return nullptr;
  }
  auto* status_area = StatusAreaWidget::ForWindow(root_window);
  if (!status_area) {
    return nullptr;
  }
  // Mirrors StatusAreaWidget::GetCustomIconId() for ImagedTrayIcon ids.
  const int64_t view_id = tray_id + kCustomTrayIconViewIdOffset;
  auto* view =
      status_area->GetContentsView()->GetViewByID(static_cast<int>(view_id));
  if (!view) {
    return nullptr;
  }
  return static_cast<ImagedTrayIcon*>(view);
}

void SniTrayHost::RequestItemActivation(int64_t tray_id) {
  auto it = items_.find(tray_id);
  if (it != items_.end() && it->second->client) {
    it->second->client->RequestActivation();
  }
}

void SniTrayHost::RequestItemEvent(int64_t tray_id,
                                   const std::string& event_type,
                                   int32_t node_id,
                                   uint64_t timestamp) {
  auto it = items_.find(tray_id);
  if (it != items_.end() && it->second->client) {
    it->second->client->RequestEvent(event_type, node_id, timestamp);
  }
}

// ---------------------------------------------------------------------------
// StatusNotifierItemClient
// ---------------------------------------------------------------------------

StatusNotifierItemClient::StatusNotifierItemClient(
    dbus::Bus* bus,
    const std::string& item_service_or_path,
    const std::string& sender) {
  if (!item_service_or_path.empty() && item_service_or_path[0] == '/') {
    // Registered by object path: the sender is the item's bus name.
    destination_ = sender;
    object_path_ = dbus::ObjectPath(item_service_or_path);
  } else {
    destination_ = item_service_or_path;
    object_path_ = dbus::ObjectPath(kDefaultSNIItemObjectPath);
  }
  if (!destination_.empty()) {
    proxy_ = bus->GetObjectProxy(destination_, object_path_);
  }
}

void StatusNotifierItemClient::FetchDetails(
    base::OnceCallback<void(ItemDetails)> done) {
  dbus::MethodCall method_call(kSNIItemInterface, "IconName");
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnIconNameResponse,
                     weak_ptr_factory_.GetWeakPtr(), std::move(done)));
}

void StatusNotifierItemClient::OnIconNameResponse(
    base::OnceCallback<void(ItemDetails)> done,
    dbus::Response* response) {
  ItemDetails details;
  if (response) {
    details.item_path = object_path_.value();
    std::string icon_name;
    dbus::MessageReader reader(response);
    reader.PopString(&icon_name);
    details.icon_name = base::UTF8ToUTF16(icon_name);
  }
  CallIconPixmap(base::BindOnce(&StatusNotifierItemClient::OnIconPixmapRead,
                                weak_ptr_factory_.GetWeakPtr(),
                                std::move(done), std::move(details)));
}

void StatusNotifierItemClient::CallIconPixmap(
    base::OnceCallback<void(gfx::ImageSkia)> done) {
  dbus::MethodCall method_call(kSNIItemInterface, "IconPixmap");
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnIconPixmapResponse,
                     weak_ptr_factory_.GetWeakPtr(), std::move(done)));
}

void StatusNotifierItemClient::OnIconPixmapRead(
    base::OnceCallback<void(ItemDetails)> done,
    ItemDetails details,
    gfx::ImageSkia image) {
  details.image = std::move(image);
  CallTooltip(std::move(done), std::move(details));
}

void StatusNotifierItemClient::CallTooltip(
    base::OnceCallback<void(ItemDetails)> done,
    ItemDetails details) {
  dbus::MethodCall method_call(kSNIItemInterface, "Tooltip");
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnTooltipResponse,
                     weak_ptr_factory_.GetWeakPtr(), std::move(done),
                     std::move(details)));
}

void StatusNotifierItemClient::OnTooltipResponse(
    base::OnceCallback<void(ItemDetails)> done,
    ItemDetails details,
    dbus::Response* response) {
  if (response) {
    dbus::MessageReader reader(response);
    std::string summary, body;
    bool has_summary = reader.PopString(&summary);
    if (has_summary) {
      reader.PopString(&body);
    } else {
      dbus::MessageReader struct_reader(nullptr);
      if (reader.PopStruct(&struct_reader)) {
        struct_reader.PopString(&summary);
        struct_reader.PopString(&body);
      }
    }
    details.summary = base::UTF8ToUTF16(summary);
    details.body = base::UTF8ToUTF16(body);
  }
  std::move(done).Run(std::move(details));
}

void StatusNotifierItemClient::OnIconPixmapResponse(
    base::OnceCallback<void(gfx::ImageSkia)> done,
    dbus::Response* response) {
  int32_t best_width = 0, best_height = 0;
  std::vector<uint8_t> best_data;
  if (response) {
    dbus::MessageReader reader(response);
    dbus::MessageReader pixmaps_reader(nullptr);
    if (reader.PopArray(&pixmaps_reader)) {
      while (pixmaps_reader.HasMoreData()) {
        dbus::MessageReader struct_reader(nullptr);
        if (!pixmaps_reader.PopStruct(&struct_reader)) {
          break;
        }
        int32_t width = 0, height = 0;
        base::span<const uint8_t> data;
        if (!struct_reader.PopInt32(&width) ||
            !struct_reader.PopInt32(&height) ||
            !struct_reader.PopArrayOfBytes(&data)) {
          continue;
        }
        if (width > best_width) {
          best_width = width;
          best_height = height;
          best_data.assign(data.begin(), data.end());
        }
      }
    }
  }
  gfx::ImageSkia image =
      best_width > 0 ? ConvertArgbPixmap(best_width, best_height,
                                         base::span<const uint8_t>(best_data))
                     : gfx::ImageSkia();
  std::move(done).Run(std::move(image));
}

gfx::ImageSkia StatusNotifierItemClient::ConvertArgbPixmap(
    int32_t width,
    int32_t height,
    base::span<const uint8_t> data) {
  if (width <= 0 || height <= 0 ||
      data.size() != static_cast<size_t>(width) * height * 4) {
    return gfx::ImageSkia();
  }
  SkBitmap bitmap;
  bitmap.setInfo(SkImageInfo::Make(width, height, kBGRA_8888_SkColorType,
                                   kPremul_SkAlphaType));
  if (!bitmap.tryAllocPixels()) {
    return gfx::ImageSkia();
  }
  auto* words = static_cast<uint32_t*>(bitmap.getPixels());
  const int pixel_count = width * height;
  for (int i = 0; i < pixel_count; ++i) {
    // Each pixel is a big-endian ARGB32 word: A in the high byte, then R, G,
    // B.
    const uint8_t a = data[i * 4 + 0];
    const uint8_t r = data[i * 4 + 1];
    const uint8_t g = data[i * 4 + 2];
    const uint8_t b = data[i * 4 + 3];
    words[i] = SkColorSetARGB(a, r, g, b);
  }
  return gfx::ImageSkia::CreateFrom1xBitmap(bitmap);
}

void StatusNotifierItemClient::FetchLayout(
    int32_t parent_id,
    base::OnceCallback<void(std::vector<SniMenuNode>)> done) {
  dbus::MethodCall method_call(kSNIMenuInterface, "GetLayout");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(parent_id);
  writer.AppendInt32(-1);  // recursion_depth; -1 = unlimited.
  dbus::MessageWriter properties_writer(nullptr);
  writer.OpenArray("a{sv}", &properties_writer);
  writer.CloseContainer(&properties_writer);
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnLayoutResponse,
                     weak_ptr_factory_.GetWeakPtr(), std::move(done)));
}

void StatusNotifierItemClient::OnLayoutResponse(
    base::OnceCallback<void(std::vector<SniMenuNode>)> done,
    dbus::Response* response) {
  std::vector<SniMenuNode> nodes;
  if (response) {
    dbus::MessageReader reader(response);
    uint32_t revision = 0;
    reader.PopUint32(&revision);
    dbus::MessageReader layout_reader(nullptr);
    if (reader.PopStruct(&layout_reader)) {
      dbus::MessageReader children_reader(nullptr);
      if (layout_reader.PopArray(&children_reader)) {
        OnMenuChildren(&children_reader, &nodes);
      }
    }
  }
  std::move(done).Run(std::move(nodes));
}

void StatusNotifierItemClient::OnMenuChildren(
    dbus::MessageReader* children_reader,
    std::vector<SniMenuNode>* nodes) {
  while (children_reader->HasMoreData()) {
    dbus::MessageReader variant_reader(nullptr);
    if (!children_reader->PopVariant(&variant_reader)) {
      break;
    }
    dbus::MessageReader node_reader(nullptr);
    if (!variant_reader.PopStruct(&node_reader)) {
      continue;
    }
    SniMenuNode node;
    node_reader.PopInt32(&node.id);
    dbus::MessageReader props_reader(nullptr);
    if (node_reader.PopArray(&props_reader)) {
      while (props_reader.HasMoreData()) {
        dbus::MessageReader entry_reader(nullptr);
        if (!props_reader.PopDictEntry(&entry_reader)) {
          break;
        }
        std::string key;
        if (!entry_reader.PopString(&key)) {
          break;
        }
        dbus::MessageReader value_reader(nullptr);
        if (!entry_reader.PopVariant(&value_reader)) {
          break;
        }
        if (key == "label") {
          std::string label;
          if (value_reader.PopVariantOfString(&label)) {
            node.label = base::UTF8ToUTF16(label);
          }
        } else if (key == "visible") {
          if (!value_reader.PopVariantOfBool(&node.visible)) {
            node.visible = true;
          }
        }
      }
    }
    dbus::MessageReader children(nullptr);
    if (node_reader.PopArray(&children)) {
      OnMenuChildren(&children, nodes);
    }
    if (node.visible) {
      nodes->push_back(std::move(node));
    }
  }
}

void StatusNotifierItemClient::AboutToShow(int32_t node_id) {
  dbus::MethodCall method_call(kSNIMenuInterface, "AboutToShow");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(node_id);
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnVoidResponse,
                     weak_ptr_factory_.GetWeakPtr()));
}

void StatusNotifierItemClient::RequestEvent(const std::string& event_type,
                                             int32_t node_id,
                                             uint64_t timestamp) {
  dbus::MethodCall method_call(kSNIMenuInterface, "Event");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(node_id);
  writer.AppendString(event_type);
  writer.AppendVariantOfString("");
  writer.AppendUint32(static_cast<uint32_t>(timestamp));
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnVoidResponse,
                     weak_ptr_factory_.GetWeakPtr()));
}

void StatusNotifierItemClient::RequestActivation() {
  dbus::MethodCall method_call(kSNIItemInterface, "Activate");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(0);
  writer.AppendInt32(0);
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnVoidResponse,
                     weak_ptr_factory_.GetWeakPtr()));
}

void StatusNotifierItemClient::OnVoidResponse(dbus::Response* response) {}

}  // namespace ash
