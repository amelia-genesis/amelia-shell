// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/system/tray/sni_tray_host.h"

#include <dbus/dbus.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <utility>
#include <vector>

#include "ash/shell.h"
#include "ash/system/status_area_widget.h"
#include "ash/system/tray/imaged_tray_icon.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/i18n/case_conversion.h"
#include "base/logging.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "cc/paint/paint_flags.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/bus.h"
#include "dbus/exported_object.h"
#include "dbus/message.h"
#include "dbus/object_proxy.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/view.h"

namespace ash {
namespace {

constexpr char kDBusPropertiesInterface[] = "org.freedesktop.DBus.Properties";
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
constexpr int kTrayIconSizePx = 20;

std::string MakeItemRegistrationKey(const std::string& item_service_or_path,
                                    const std::string& sender) {
  if (!item_service_or_path.empty() && item_service_or_path[0] == '/') {
    return sender + item_service_or_path;
  }
  return item_service_or_path + kDefaultSNIItemObjectPath;
}

std::string StripMenuMnemonic(const std::string& label) {
  std::string out;
  out.reserve(label.size());
  for (size_t i = 0; i < label.size(); ++i) {
    if (label[i] == '_') {
      if (i + 1 < label.size() && label[i + 1] == '_') {
        out.push_back('_');
        ++i;
      }
      continue;
    }
    out.push_back(label[i]);
  }
  return out;
}

gfx::ImageSkia ResizeTrayIcon(const gfx::ImageSkia& src) {
  if (src.isNull()) {
    return src;
  }
  if (src.width() == kTrayIconSizePx && src.height() == kTrayIconSizePx) {
    return src;
  }
  return gfx::ImageSkiaOperations::CreateResizedImage(
      src, skia::ImageOperations::RESIZE_GOOD,
      gfx::Size(kTrayIconSizePx, kTrayIconSizePx));
}

gfx::ImageSkia LoadSniThemeIconPng(const std::string& icon_name,
                                   const std::string& icon_theme_path) {
  if (icon_name.empty()) {
    return gfx::ImageSkia();
  }
  auto try_load_png = [](const base::FilePath& path) -> gfx::ImageSkia {
    if (!base::PathExists(path)) {
      return gfx::ImageSkia();
    }
    std::optional<std::vector<uint8_t>> bytes = base::ReadFileToBytes(path);
    if (!bytes || bytes->empty()) {
      return gfx::ImageSkia();
    }
    SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
    if (bmp.drawsNothing()) {
      return gfx::ImageSkia();
    }
    return ResizeTrayIcon(gfx::ImageSkia::CreateFrom1xBitmap(bmp));
  };

  if (icon_name.find('/') != std::string::npos) {
    gfx::ImageSkia img = try_load_png(base::FilePath(icon_name));
    if (!img.isNull()) {
      return img;
    }
  }

  std::vector<std::string> names = {icon_name};
  if (!base::EndsWith(icon_name, "-symbolic",
                      base::CompareCase::INSENSITIVE_ASCII)) {
    names.push_back(icon_name + "-symbolic");
  }

  std::vector<base::FilePath> search_roots;
  if (!icon_theme_path.empty()) {
    search_roots.emplace_back(icon_theme_path);
  }
  if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
    base::FilePath home_dir(home);
    search_roots.push_back(home_dir.Append(".local/share/icons"));
    search_roots.push_back(home_dir.Append(".icons"));
  }
  search_roots.emplace_back("/usr/share/icons/Papirus");
  search_roots.emplace_back("/usr/share/icons/Papirus-Dark");
  search_roots.emplace_back("/usr/share/icons/hicolor");
  search_roots.emplace_back("/usr/share/icons/Adwaita");

  constexpr const char* kSizes[] = {"24x24", "32x32", "48x48", "22x22",
                                    "16x16", "64x64", "128x128"};
  constexpr const char* kCats[] = {"apps", "panel", "status", "categories"};

  for (const base::FilePath& root : search_roots) {
    if (!base::DirectoryExists(root)) {
      continue;
    }
    for (const std::string& candidate : names) {
      if (gfx::ImageSkia direct =
              try_load_png(root.Append(candidate + ".png"));
          !direct.isNull()) {
        return direct;
      }
      for (const char* sz : kSizes) {
        for (const char* cat : kCats) {
          if (gfx::ImageSkia img = try_load_png(
                  root.Append(sz).Append(cat).Append(candidate + ".png"));
              !img.isNull()) {
            return img;
          }
        }
      }
    }
  }

  for (const std::string& candidate : names) {
    if (gfx::ImageSkia pix = try_load_png(
            base::FilePath("/usr/share/pixmaps").Append(candidate + ".png"));
        !pix.isNull()) {
      return pix;
    }
  }
  return gfx::ImageSkia();
}

gfx::ImageSkia CreateTrayBadgeIcon(const std::u16string& label_hint) {
  std::u16string letter = u"A";
  for (char16_t ch : label_hint) {
    if (!base::IsAsciiWhitespace(ch)) {
      letter = base::i18n::ToUpper(std::u16string(1, ch));
      break;
    }
  }
  gfx::Canvas canvas(gfx::Size(kTrayIconSizePx, kTrayIconSizePx), 2.0f, false);
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setColor(SkColorSetARGB(255, 68, 71, 78));
  canvas.DrawRoundRect(gfx::Rect(1, 1, 18, 18), 5, flags);
  canvas.DrawStringRectWithFlags(
      letter,
      gfx::FontList({"Roboto"}, gfx::Font::NORMAL, 11,
                    gfx::Font::Weight::BOLD),
      SK_ColorWHITE, gfx::Rect(0, 0, kTrayIconSizePx, kTrayIconSizePx),
      gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_SUBPIXEL_RENDERING);
  return gfx::ImageSkia::CreateFromBitmap(canvas.GetBitmap(), 2.0f);
}

class SniStatusNotifierWatcher
    : public CrosDBusService::ServiceProviderInterface {
 public:
  explicit SniStatusNotifierWatcher(base::WeakPtr<SniTrayHost> host)
      : host_(std::move(host)) {}

  void Start(scoped_refptr<dbus::ExportedObject> exported_object) override {
    exported_object_ = exported_object;
    exported_object->ExportMethod(
        kSNIWatcherInterface, "RegisterStatusNotifierItem",
        base::BindRepeating(
            &SniStatusNotifierWatcher::RegisterStatusNotifierItem,
            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierWatcher::OnExported));
    exported_object->ExportMethod(
        kSNIWatcherInterface, "RegisterStatusNotifierHost",
        base::BindRepeating(
            &SniStatusNotifierWatcher::RegisterStatusNotifierHost,
            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierWatcher::OnExported));
    exported_object->ExportMethod(
        kDBusPropertiesInterface, "Get",
        base::BindRepeating(&SniStatusNotifierWatcher::GetProperty,
                            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierWatcher::OnExported));
    exported_object->ExportMethod(
        kDBusPropertiesInterface, "GetAll",
        base::BindRepeating(&SniStatusNotifierWatcher::GetAllProperties,
                            weak_ptr_factory_.GetWeakPtr()),
        base::BindOnce(&SniStatusNotifierWatcher::OnExported));
  }

  void EmitItemUnregistered(const std::string& item_key) {
    if (!exported_object_) {
      return;
    }
    dbus::Signal signal(kSNIWatcherInterface,
                        "StatusNotifierItemUnregistered");
    dbus::MessageWriter writer(&signal);
    writer.AppendString(item_key);
    exported_object_->SendSignal(&signal);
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
    if (!exported_object_) {
      return;
    }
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
    const std::string sender = method_call->GetSender();
    const std::string reg_key =
        MakeItemRegistrationKey(service_or_path, sender);
    if (auto* host = host_.get()) {
      const auto& items = host->registered_items();
      if (std::find(items.begin(), items.end(), reg_key) == items.end()) {
        host->OnItemRegistered(service_or_path, sender);
        EmitItemRegistered(reg_key);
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
    if (auto* host = host_.get()) {
      host->OnHostRegistered();
    }
    std::move(response_sender).Run(dbus::Response::FromMethodCall(method_call));
  }

  void GetProperty(dbus::MethodCall* method_call,
                   dbus::ExportedObject::ResponseSender response_sender) {
    dbus::MessageReader reader(method_call);
    std::string interface_name;
    std::string prop_name;
    if (!reader.PopString(&interface_name) || !reader.PopString(&prop_name) ||
        (!interface_name.empty() && interface_name != kSNIWatcherInterface)) {
      std::move(response_sender)
          .Run(dbus::ErrorResponse::FromMethodCall(
              method_call, DBUS_ERROR_INVALID_ARGS, "Unknown interface"));
      return;
    }
    auto response = dbus::Response::FromMethodCall(method_call);
    dbus::MessageWriter writer(response.get());
    const std::vector<std::string> items =
        host_ ? host_->registered_items() : std::vector<std::string>();
    const bool host_reg = host_ ? host_->is_host_registered() : true;
    if (prop_name == "RegisteredStatusNotifierItems") {
      dbus::MessageWriter variant(nullptr);
      writer.OpenVariant("as", &variant);
      variant.AppendArrayOfStrings(items);
      writer.CloseContainer(&variant);
    } else if (prop_name == "IsStatusNotifierHostRegistered") {
      writer.AppendVariantOfBool(host_reg);
    } else if (prop_name == "ProtocolVersion") {
      writer.AppendVariantOfInt32(0);
    } else {
      std::move(response_sender)
          .Run(dbus::ErrorResponse::FromMethodCall(
              method_call, DBUS_ERROR_INVALID_ARGS, "Unknown property"));
      return;
    }
    std::move(response_sender).Run(std::move(response));
  }

  void GetAllProperties(dbus::MethodCall* method_call,
                        dbus::ExportedObject::ResponseSender response_sender) {
    dbus::MessageReader reader(method_call);
    std::string interface_name;
    if (!reader.PopString(&interface_name) ||
        (!interface_name.empty() && interface_name != kSNIWatcherInterface)) {
      std::move(response_sender)
          .Run(dbus::ErrorResponse::FromMethodCall(
              method_call, DBUS_ERROR_INVALID_ARGS, "Unknown interface"));
      return;
    }
    auto response = dbus::Response::FromMethodCall(method_call);
    dbus::MessageWriter writer(response.get());
    dbus::MessageWriter dict_writer(nullptr);
    writer.OpenArray("{sv}", &dict_writer);

    const std::vector<std::string> items =
        host_ ? host_->registered_items() : std::vector<std::string>();
    const bool host_reg = host_ ? host_->is_host_registered() : true;

    {
      dbus::MessageWriter entry(nullptr);
      dict_writer.OpenDictEntry(&entry);
      entry.AppendString("RegisteredStatusNotifierItems");
      dbus::MessageWriter variant(nullptr);
      entry.OpenVariant("as", &variant);
      variant.AppendArrayOfStrings(items);
      entry.CloseContainer(&variant);
      dict_writer.CloseContainer(&entry);
    }
    {
      dbus::MessageWriter entry(nullptr);
      dict_writer.OpenDictEntry(&entry);
      entry.AppendString("IsStatusNotifierHostRegistered");
      entry.AppendVariantOfBool(host_reg);
      dict_writer.CloseContainer(&entry);
    }
    {
      dbus::MessageWriter entry(nullptr);
      dict_writer.OpenDictEntry(&entry);
      entry.AppendString("ProtocolVersion");
      entry.AppendVariantOfInt32(0);
      dict_writer.CloseContainer(&entry);
    }

    writer.CloseContainer(&dict_writer);
    std::move(response_sender).Run(std::move(response));
  }

  base::WeakPtr<SniTrayHost> host_;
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

  SniTrayHost::SniTrayHost(scoped_refptr<dbus::Bus> bus)
      : bus_(std::move(bus)), host_registered_(true) {
    if (dbus::ObjectProxy* dbus_proxy = bus_->GetObjectProxy(
            "org.freedesktop.DBus",
            dbus::ObjectPath("/org/freedesktop/DBus"))) {
      dbus_proxy->ConnectToSignal(
          "org.freedesktop.DBus", "NameOwnerChanged",
          base::BindRepeating(&SniTrayHost::OnNameOwnerChanged,
                              weak_ptr_factory_.GetWeakPtr()),
          base::BindOnce(&SniTrayHost::OnDBusSignalConnected,
                         weak_ptr_factory_.GetWeakPtr()));
    }
  }

  SniTrayHost::~SniTrayHost() {
    items_.clear();
    watcher_service_.reset();
    host_service_.reset();
  }

  void SniTrayHost::OnItemRegistered(const std::string& item_service_or_path,
                                     const std::string& sender) {
    const std::string reg_key =
        MakeItemRegistrationKey(item_service_or_path, sender);
    if (std::find(registered_items_.begin(), registered_items_.end(),
                  reg_key) != registered_items_.end()) {
      return;
    }
    registered_items_.push_back(reg_key);

    const int64_t tray_id = next_tray_id_++;
    auto state = std::make_unique<ItemState>();
    state->registration_key = reg_key;
    state->client = std::make_unique<StatusNotifierItemClient>(
        bus_.get(), item_service_or_path, sender,
        base::BindRepeating(&SniTrayHost::RefreshItem, GetWeakPtr(), tray_id));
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

  void SniTrayHost::RefreshItem(int64_t tray_id) {
    auto it = items_.find(tray_id);
    if (it == items_.end() || !it->second->client) {
      return;
    }
    it->second->client->FetchDetails(
        base::BindOnce(&SniTrayHost::OnDetails, GetWeakPtr(), tray_id));
  }

  void SniTrayHost::OnNameOwnerChanged(dbus::Signal* signal) {
    if (!signal) {
      return;
    }
    dbus::MessageReader reader(signal);
    std::string name;
    std::string old_owner;
    std::string new_owner;
    if (!reader.PopString(&name) || !reader.PopString(&old_owner) ||
        !reader.PopString(&new_owner)) {
      return;
    }
    if (!new_owner.empty()) {
      return;
    }
    std::vector<int64_t> gone_ids;
    for (const auto& [tray_id, state] : items_) {
      if (state->client && (state->client->destination() == name ||
                            (!old_owner.empty() &&
                             state->client->destination() == old_owner))) {
        gone_ids.push_back(tray_id);
      }
    }
    for (int64_t tray_id : gone_ids) {
      auto it = items_.find(tray_id);
      if (it == items_.end()) {
        continue;
      }
      if (it->second->mounted && Shell::HasInstance()) {
        TrayIconConfiguration config;
        config.id = tray_id;
        Shell::Get()->RemoveStatusTrayIcon(config, it->second->display_id);
      }
      std::erase(registered_items_, it->second->registration_key);
      items_.erase(it);
    }
  }

  void SniTrayHost::OnDBusSignalConnected(const std::string& interface_name,
                                          const std::string& signal_name,
                                          bool success) {}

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
  if (!Shell::HasInstance()) {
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
  } else {
    configuration.image = CreateTrayBadgeIcon(
        details.summary.empty() ? details.icon_name : details.summary);
  }
  configuration.tool_tip =
      details.summary.empty() ? details.icon_name : details.summary;
  if (!it->second->mounted) {
    it->second->mounted = Shell::Get()->AddStatusTrayIcon(
        configuration, display_id, it->second->activate);
  } else {
    Shell::Get()->UpdateStatusTrayIcon(configuration, display_id);
  }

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
      if (!node.visible) {
        continue;
      }
      if (node.is_separator) {
        model->AddSeparator(ui::NORMAL_SEPARATOR);
      } else if (!node.label.empty()) {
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
    const std::string& sender,
    base::RepeatingClosure on_changed)
    : bus_(bus), on_changed_(std::move(on_changed)) {
  if (!item_service_or_path.empty() && item_service_or_path[0] == '/') {
    destination_ = sender;
    object_path_ = dbus::ObjectPath(item_service_or_path);
  } else {
    destination_ = item_service_or_path;
    object_path_ = dbus::ObjectPath(kDefaultSNIItemObjectPath);
  }
  if (bus_ && !destination_.empty()) {
    proxy_ = bus_->GetObjectProxy(destination_, object_path_);
    menu_proxy_ = bus_->GetObjectProxy(destination_, menu_object_path_);
  }
}

void StatusNotifierItemClient::FetchDetails(
    base::OnceCallback<void(ItemDetails)> done) {
  if (!proxy_) {
    std::move(done).Run(ItemDetails());
    return;
  }
  if (!signals_connected_) {
    signals_connected_ = true;
    for (const char* sig : {"NewIcon", "NewToolTip", "NewStatus", "NewTitle"}) {
      proxy_->ConnectToSignal(
          kSNIItemInterface, sig,
          base::BindRepeating(&StatusNotifierItemClient::OnSignalChanged,
                              weak_ptr_factory_.GetWeakPtr()),
          base::BindOnce(&StatusNotifierItemClient::OnSignalConnected,
                         weak_ptr_factory_.GetWeakPtr()));
    }
  }
  dbus::MethodCall method_call(kDBusPropertiesInterface, "GetAll");
  dbus::MessageWriter writer(&method_call);
  writer.AppendString(kSNIItemInterface);
  proxy_->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnGetAllPropertiesResponse,
                     weak_ptr_factory_.GetWeakPtr(), std::move(done)));
}

void StatusNotifierItemClient::OnSignalChanged(dbus::Signal* signal) {
  if (on_changed_) {
    on_changed_.Run();
  }
}

void StatusNotifierItemClient::OnSignalConnected(
    const std::string& interface_name,
    const std::string& signal_name,
    bool success) {}

void StatusNotifierItemClient::OnGetAllPropertiesResponse(
    base::OnceCallback<void(ItemDetails)> done,
    dbus::Response* response) {
  ItemDetails details;
  details.item_path = object_path_.value();
  std::string icon_name_utf8;
  std::string title_utf8;
  int32_t best_width = 0;
  int32_t best_height = 0;
  std::vector<uint8_t> best_data;

  if (response) {
    dbus::MessageReader reader(response);
    dbus::MessageReader props_reader(nullptr);
    if (reader.PopArray(&props_reader)) {
      while (props_reader.HasMoreData()) {
        dbus::MessageReader entry_reader(nullptr);
        if (!props_reader.PopDictEntry(&entry_reader)) {
          break;
        }
        std::string key;
        if (!entry_reader.PopString(&key)) {
          break;
        }
        dbus::MessageReader val_reader(nullptr);
        if (!entry_reader.PopVariant(&val_reader)) {
          break;
        }
        if (key == "IconName") {
          val_reader.PopString(&icon_name_utf8);
        } else if (key == "IconThemePath") {
          val_reader.PopString(&details.icon_theme_path);
        } else if (key == "Status") {
          val_reader.PopString(&details.status);
        } else if (key == "Title") {
          val_reader.PopString(&title_utf8);
        } else if (key == "Menu") {
          dbus::ObjectPath menu_path;
          if (val_reader.PopObjectPath(&menu_path) && menu_path.IsValid()) {
            menu_object_path_ = menu_path;
            if (bus_) {
              menu_proxy_ =
                  bus_->GetObjectProxy(destination_, menu_object_path_);
            }
          }
        } else if (key == "ToolTip") {
          dbus::MessageReader tt_reader(nullptr);
          if (val_reader.PopStruct(&tt_reader)) {
            std::string tt_icon;
            std::string tt_title;
            std::string tt_body;
            tt_reader.PopString(&tt_icon);
            dbus::MessageReader tt_pix(nullptr);
            tt_reader.PopArray(&tt_pix);
            tt_reader.PopString(&tt_title);
            tt_reader.PopString(&tt_body);
            if (!tt_title.empty()) {
              details.summary = base::UTF8ToUTF16(tt_title);
            }
            if (!tt_body.empty()) {
              details.body = base::UTF8ToUTF16(tt_body);
            }
            if (icon_name_utf8.empty() && !tt_icon.empty()) {
              icon_name_utf8 = tt_icon;
            }
          }
        } else if (key == "IconPixmap") {
          dbus::MessageReader pixmaps_reader(nullptr);
          if (val_reader.PopArray(&pixmaps_reader)) {
            while (pixmaps_reader.HasMoreData()) {
              dbus::MessageReader struct_reader(nullptr);
              if (!pixmaps_reader.PopStruct(&struct_reader)) {
                break;
              }
              int32_t width = 0;
              int32_t height = 0;
              base::span<const uint8_t> data;
              if (!struct_reader.PopInt32(&width) ||
                  !struct_reader.PopInt32(&height) ||
                  !struct_reader.PopArrayOfBytes(&data)) {
                continue;
              }
              const bool better =
                  best_width == 0 ||
                  (best_width < kTrayIconSizePx && width > best_width) ||
                  (width >= kTrayIconSizePx &&
                   (best_width < kTrayIconSizePx || width < best_width));
              if (width > 0 && height > 0 && better) {
                best_width = width;
                best_height = height;
                best_data.assign(data.begin(), data.end());
              }
            }
          }
        }
      }
    }
  }

  details.icon_name = base::UTF8ToUTF16(icon_name_utf8);
  if (details.summary.empty() && !title_utf8.empty()) {
    details.summary = base::UTF8ToUTF16(title_utf8);
  }
  if (best_width > 0 && best_height > 0) {
    details.image = ResizeTrayIcon(ConvertArgbPixmap(
        best_width, best_height, base::span<const uint8_t>(best_data)));
  }
  if (details.image.isNull() && !icon_name_utf8.empty()) {
    details.image =
        LoadSniThemeIconPng(icon_name_utf8, details.icon_theme_path);
  }
  if (details.image.isNull()) {
    details.image = CreateTrayBadgeIcon(
        details.summary.empty() ? details.icon_name : details.summary);
  }
  std::move(done).Run(std::move(details));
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
    const uint8_t a = data[i * 4 + 0];
    uint8_t r = data[i * 4 + 1];
    uint8_t g = data[i * 4 + 2];
    uint8_t b = data[i * 4 + 3];
    if (a == 0) {
      r = 0;
      g = 0;
      b = 0;
    } else if (a < 255) {
      r = static_cast<uint8_t>((static_cast<uint32_t>(r) * a + 127) / 255);
      g = static_cast<uint8_t>((static_cast<uint32_t>(g) * a + 127) / 255);
      b = static_cast<uint8_t>((static_cast<uint32_t>(b) * a + 127) / 255);
    }
    words[i] = SkColorSetARGB(a, r, g, b);
  }
  return gfx::ImageSkia::CreateFrom1xBitmap(bitmap);
}

void StatusNotifierItemClient::FetchLayout(
    int32_t parent_id,
    base::OnceCallback<void(std::vector<SniMenuNode>)> done) {
  dbus::ObjectProxy* target = menu_proxy_ ? menu_proxy_.get() : proxy_.get();
  if (!target) {
    std::move(done).Run({});
    return;
  }
  dbus::MethodCall method_call(kSNIMenuInterface, "GetLayout");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(parent_id);
  writer.AppendInt32(-1);
  writer.AppendArrayOfStrings(std::vector<std::string>());
  target->CallMethod(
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
      int32_t root_id = 0;
      layout_reader.PopInt32(&root_id);
      dbus::MessageReader root_props(nullptr);
      layout_reader.PopArray(&root_props);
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
          if (value_reader.PopString(&label)) {
            node.label = base::UTF8ToUTF16(StripMenuMnemonic(label));
          }
        } else if (key == "visible") {
          if (!value_reader.PopBool(&node.visible)) {
            node.visible = true;
          }
        } else if (key == "type") {
          std::string type;
          if (value_reader.PopString(&type) && type == "separator") {
            node.is_separator = true;
          }
        }
      }
    }
    if (node.visible && (node.is_separator || !node.label.empty())) {
      nodes->push_back(node);
    }
    dbus::MessageReader children(nullptr);
    if (node_reader.PopArray(&children)) {
      OnMenuChildren(&children, nodes);
    }
  }
}

void StatusNotifierItemClient::AboutToShow(int32_t node_id) {
  dbus::ObjectProxy* target = menu_proxy_ ? menu_proxy_.get() : proxy_.get();
  if (!target) {
    return;
  }
  dbus::MethodCall method_call(kSNIMenuInterface, "AboutToShow");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(node_id);
  target->CallMethod(
      &method_call, kSNICallTimeoutMs,
      base::BindOnce(&StatusNotifierItemClient::OnVoidResponse,
                     weak_ptr_factory_.GetWeakPtr()));
}

void StatusNotifierItemClient::RequestEvent(const std::string& event_type,
                                             int32_t node_id,
                                             uint64_t timestamp) {
  dbus::ObjectProxy* target = menu_proxy_ ? menu_proxy_.get() : proxy_.get();
  if (!target) {
    return;
  }
  dbus::MethodCall method_call(kSNIMenuInterface, "Event");
  dbus::MessageWriter writer(&method_call);
  writer.AppendInt32(node_id);
  writer.AppendString(event_type);
  writer.AppendVariantOfString("");
  writer.AppendUint32(static_cast<uint32_t>(timestamp));
  target->CallMethod(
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
