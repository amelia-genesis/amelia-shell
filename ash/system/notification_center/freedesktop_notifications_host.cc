// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/system/notification_center/freedesktop_notifications_host.h"

#include <limits>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "base/functional/callback_helpers.h"
#include "base/functional/bind.h"
#include "base/containers/span.h"
#include "base/logging.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/files/file_util.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/bus.h"
#include "dbus/exported_object.h"
#include "dbus/message.h"
#include "ui/message_center/message_center.h"  // IWYU pragma: keep
#include "ui/message_center/message_center_observer.h"  // IWYU pragma: keep
#include "ui/message_center/public/cpp/notification.h"
#include "ui/message_center/public/cpp/notification_types.h"
#include "ui/message_center/public/cpp/notifier_id.h"
#include "ui/base/models/image_model.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "url/gurl.h"

namespace ash {
namespace {

constexpr char kFdNotificationsInterface[] = "org.freedesktop.Notifications";
constexpr char kFdNotificationsServiceName[] = "org.freedesktop.Notifications";
constexpr char kFdNotificationsObjectPath[] = "/org/freedesktop/Notifications";

// Freedesktop urgency values, mapped onto message_center's severity scale.
constexpr int kFdUrgencyNormal = 1;
constexpr int kFdUrgencyHigh = 2;

// ---------------------------------------------------------------------------
// Icon loading: absolute paths are loaded directly; themed names are searched
// under $XDG_DATA_DIRS.
// ---------------------------------------------------------------------------

std::optional<gfx::Image> LoadImageFromPath(const base::FilePath& path) {
  std::string data;
  if (!base::ReadFileToString(path, &data)) {
    return std::nullopt;
  }
  SkBitmap bitmap = gfx::PNGCodec::Decode(base::as_byte_span(data));
  if (bitmap.empty()) {
    return std::nullopt;
  }
  return gfx::Image::CreateFrom1xBitmap(bitmap);
}

std::optional<base::FilePath> FindXdgIconFile(const std::string& name) {
  std::vector<base::FilePath> roots;
  const char* xdg_data_dirs = std::getenv("XDG_DATA_DIRS");
  if (xdg_data_dirs && *xdg_data_dirs) {
    for (const auto& dir : base::SplitString(
             xdg_data_dirs, ":", base::TRIM_WHITESPACE,
             base::SPLIT_WANT_NONEMPTY)) {
      roots.emplace_back(dir);
    }
  }
  if (roots.empty()) {
    roots.emplace_back("/usr/share");
    roots.emplace_back("/usr/local/share");
  }
  const char* home = std::getenv("HOME");
  if (home) {
    roots.emplace_back(std::string(home) + "/.local/share");
  }
  for (const base::FilePath& root : roots) {
    for (const char* ext : {".png", ".svg", ".xpm"}) {
      const base::FilePath candidate = root.Append(base::FilePath("icons"))
                                           .Append(base::FilePath(name + ext));
      if (base::PathExists(candidate)) {
        return candidate;
      }
    }
  }
  return std::nullopt;
}

std::optional<gfx::Image> LoadAppIcon(const std::string& app_icon) {
  if (app_icon.empty()) {
    return std::nullopt;
  }
  const base::FilePath path(app_icon);
  if (path.IsAbsolute()) {
    return base::PathExists(path) ? LoadImageFromPath(path) : std::nullopt;
  }
  const auto file = FindXdgIconFile(app_icon);
  return file ? LoadImageFromPath(*file) : std::nullopt;
}

}  // namespace

std::u16string SanitizeNotificationMarkup(std::string_view raw_body) {
  std::string text;
  text.reserve(raw_body.size());
  for (size_t i = 0; i < raw_body.size();) {
    if (raw_body[i] == '<' && i + 1 < raw_body.size() &&
        (raw_body[i + 1] == '/' || base::IsAsciiAlpha(raw_body[i + 1]))) {
      const size_t end = raw_body.find('>', i + 1);
      if (end != std::string_view::npos) {
        i = end + 1;
        continue;
      }
    }
    text.push_back(raw_body[i++]);
  }
  return base::UnescapeForHTML(base::UTF8ToUTF16(text));
}

// ---------------------------------------------------------------------------
// FreedesktopNotificationsHost::FreedesktopNotificationsHostService
// ---------------------------------------------------------------------------

class FreedesktopNotificationsHost::FreedesktopNotificationsHostService
    : public CrosDBusService::ServiceProviderInterface {
 public:
  explicit FreedesktopNotificationsHostService(
      base::WeakPtr<FreedesktopNotificationsHost> host)
      : host_(std::move(host)) {}

  void Start(scoped_refptr<dbus::ExportedObject> exported_object) override {
    auto* host = host_.get();
    if (host) {
      host->exported_object_ = exported_object;
    }
    exported_object->ExportMethod(
        kFdNotificationsInterface, "GetCapabilities",
        base::BindRepeating(&FreedesktopNotificationsHostService::GetCapabilities,
                            host_),
        base::BindOnce(&FreedesktopNotificationsHostService::OnExported));
    exported_object->ExportMethod(
        kFdNotificationsInterface, "Notify",
        base::BindRepeating(&FreedesktopNotificationsHostService::OnNotify,
                            host_),
        base::BindOnce(&FreedesktopNotificationsHostService::OnExported));
    exported_object->ExportMethod(
        kFdNotificationsInterface, "CloseNotification",
        base::BindRepeating(&FreedesktopNotificationsHostService::CloseNotification,
                            host_),
        base::BindOnce(&FreedesktopNotificationsHostService::OnExported));
    exported_object->ExportMethod(
        kFdNotificationsInterface, "GetServerInformation",
        base::BindRepeating(&FreedesktopNotificationsHostService::GetServerInformation,
                            host_),
        base::BindOnce(&FreedesktopNotificationsHostService::OnExported));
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

  static void GetCapabilities(base::WeakPtr<FreedesktopNotificationsHost>,
                              dbus::MethodCall* call,
                              dbus::ExportedObject::ResponseSender sender) {
    auto response = dbus::Response::FromMethodCall(call);
    dbus::MessageWriter writer(response.get());
    writer.AppendArrayOfStrings(
        {"actions", "body", "body-markup", "icon-static", "persistence"});
    std::move(sender).Run(std::move(response));
  }

  static void GetServerInformation(base::WeakPtr<FreedesktopNotificationsHost>,
                                   dbus::MethodCall* call,
                                   dbus::ExportedObject::ResponseSender sender) {
    auto response = dbus::Response::FromMethodCall(call);
    dbus::MessageWriter writer(response.get());
    writer.AppendString("Amelia Shell");
    writer.AppendString("Amelia");
    writer.AppendString("0.1.0");
    writer.AppendString("1.2");
    std::move(sender).Run(std::move(response));
  }

  static void OnNotify(base::WeakPtr<FreedesktopNotificationsHost> host,
                       dbus::MethodCall* call,
                       dbus::ExportedObject::ResponseSender sender) {
    auto* host_ptr = host.get();
    uint32_t id = 0;
    if (host_ptr) {
      id = host_ptr->OnNotify(call);
    }
    auto response = dbus::Response::FromMethodCall(call);
    dbus::MessageWriter writer(response.get());
    writer.AppendUint32(id);
    std::move(sender).Run(std::move(response));
  }

  static void CloseNotification(base::WeakPtr<FreedesktopNotificationsHost> host,
                                dbus::MethodCall* call,
                                dbus::ExportedObject::ResponseSender sender) {
    auto* mc = message_center::MessageCenter::Get();
    uint32_t id = 0;
    dbus::MessageReader reader(call);
    reader.PopUint32(&id);
    const std::string id_str = std::to_string(id);
    if (auto* host_ptr = host.get();
        host_ptr && mc && mc->FindNotificationById(id_str)) {
      host_ptr->close_reasons_[id_str] = 3;
    }
    if (mc) {
      mc->RemoveNotification(id_str, false);
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  base::WeakPtr<FreedesktopNotificationsHost> host_;
};

// ---------------------------------------------------------------------------
// FreedesktopNotificationsHost
// ---------------------------------------------------------------------------

std::unique_ptr<FreedesktopNotificationsHost>
FreedesktopNotificationsHost::Create() {
  dbus::Bus::Options options;
  options.bus_type = dbus::Bus::SESSION;
  options.connection_type = dbus::Bus::PRIVATE;
  options.disconnected_callback = base::DoNothing();
  auto host = std::unique_ptr<FreedesktopNotificationsHost>(
      new FreedesktopNotificationsHost(
          base::MakeRefCounted<dbus::Bus>(std::move(options))));
  if (auto* mc = message_center::MessageCenter::Get()) {
    mc->AddObserver(host.get());
  }
  host->service_ = CrosDBusService::Create(
      host->bus_.get(), kFdNotificationsServiceName,
      dbus::ObjectPath(kFdNotificationsObjectPath),
      CrosDBusService::CreateServiceProviderList(
          std::make_unique<FreedesktopNotificationsHostService>(
              host->GetWeakPtr())));
  return host;
}

FreedesktopNotificationsHost::FreedesktopNotificationsHost(
    scoped_refptr<dbus::Bus> bus)
    : bus_(std::move(bus)) {}

FreedesktopNotificationsHost::~FreedesktopNotificationsHost() {
  service_.reset();
  if (auto* mc = message_center::MessageCenter::Get()) {
    mc->RemoveObserver(this);
  }
}

void FreedesktopNotificationsHost::OnNotificationRemoved(
    const std::string& notification_id,
    bool by_user) {
  actions_by_id_.erase(notification_id);
  uint32_t reason = by_user ? 2 : 1;
  auto close_reason = close_reasons_.find(notification_id);
  if (close_reason != close_reasons_.end()) {
    reason = close_reason->second;
    close_reasons_.erase(close_reason);
  }
  if (auto id = ParseId(notification_id)) {
    EmitNotificationClosed(*id, reason);
  }
}

void FreedesktopNotificationsHost::OnNotificationClicked(
    const std::string& notification_id,
    const std::optional<int>& button_index,
    const std::optional<std::u16string>& reply) {
  if (!button_index.has_value()) {
    return;
  }
  auto it = actions_by_id_.find(notification_id);
  if (it == actions_by_id_.end() ||
      button_index.value() >= static_cast<int>(it->second.size())) {
    return;
  }
  const uint32_t id = ParseId(notification_id).value_or(0);
  EmitActionInvoked(id, it->second[button_index.value()]);
}

void FreedesktopNotificationsHost::EmitActionInvoked(
    uint32_t id,
    const std::string& action_id) {
  if (!exported_object_) {
    return;
  }
  dbus::Signal signal(kFdNotificationsInterface, "ActionInvoked");
  dbus::MessageWriter writer(&signal);
  writer.AppendUint32(id);
  writer.AppendString(action_id);
  exported_object_->SendSignal(&signal);
}

void FreedesktopNotificationsHost::EmitNotificationClosed(uint32_t id,
                                                          uint32_t reason) {
  if (!exported_object_) {
    return;
  }
  dbus::Signal signal(kFdNotificationsInterface, "NotificationClosed");
  dbus::MessageWriter writer(&signal);
  writer.AppendUint32(id);
  writer.AppendUint32(reason);
  exported_object_->SendSignal(&signal);
}

std::optional<uint32_t> FreedesktopNotificationsHost::ParseId(
    const std::string& id) {
  uint64_t value = 0;
  if (!base::StringToUint64(id, &value) ||
      value > std::numeric_limits<uint32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(value);
}

uint32_t FreedesktopNotificationsHost::OnNotify(dbus::MethodCall* call) {
  auto* mc = message_center::MessageCenter::Get();
  dbus::MessageReader reader(call);
  std::string app_name, app_icon, summary, body;
  uint32_t replaces_id = 0;
  int32_t expire_timeout = -1;
  reader.PopString(&app_name);
  reader.PopUint32(&replaces_id);
  reader.PopString(&app_icon);
  reader.PopString(&summary);
  reader.PopString(&body);

  std::vector<message_center::ButtonInfo> buttons;
  std::vector<std::string> action_ids;

  std::vector<std::string> action_entries;
  if (reader.PopArrayOfStrings(&action_entries)) {
    // Freedesktop actions are 'as': pairs of (action_key, localized_label).
    for (size_t i = 0; i + 1 < action_entries.size(); i += 2) {
      action_ids.push_back(action_entries[i]);
      buttons.emplace_back(base::UTF8ToUTF16(action_entries[i + 1]));
    }
  }

  gfx::Image image;
  if (auto app_icon_image = LoadAppIcon(app_icon)) {
    image = std::move(*app_icon_image);
  }
  int urgency = kFdUrgencyNormal;

  dbus::MessageReader hints_reader(nullptr);
  if (reader.PopArray(&hints_reader)) {
    while (hints_reader.HasMoreData()) {
      dbus::MessageReader entry_reader(nullptr);
      if (!hints_reader.PopDictEntry(&entry_reader)) {
        break;
      }
      std::string key;
      if (!entry_reader.PopString(&key)) {
        break;
      }
      dbus::MessageReader value_reader(nullptr);
      if (!entry_reader.PopVariant(&value_reader)) {
        continue;
      }
      if (key == "urgency") {
        uint8_t ub = 0;
        int32_t u = 0;
        if (value_reader.PopByte(&ub)) {
          urgency = ub;
        } else if (value_reader.PopInt32(&u)) {
          urgency = u;
        }
      } else if (key == "image-data") {
        dbus::MessageReader struct_reader(nullptr);
        if (value_reader.PopStruct(&struct_reader)) {
          int32_t width = 0;
          int32_t height = 0;
          int32_t rowstride = 0;
          int32_t bits_per_sample = 0;
          int32_t channels = 0;
          bool has_alpha = false;
          base::span<const uint8_t> pixels;
          if (struct_reader.PopInt32(&width) &&
              struct_reader.PopInt32(&height) &&
              struct_reader.PopInt32(&rowstride) &&
              struct_reader.PopBool(&has_alpha) &&
              struct_reader.PopInt32(&bits_per_sample) &&
              struct_reader.PopInt32(&channels) &&
              struct_reader.PopArrayOfBytes(&pixels) &&
              width > 0 && height > 0 && bits_per_sample == 8 &&
              channels == 4) {
            SkBitmap bitmap;
            bitmap.setInfo(SkImageInfo::Make(
                width, height, kN32_SkColorType, kPremul_SkAlphaType));
            if (bitmap.tryAllocPixels()) {
              const int row_bytes = width * 4;
              auto* dst = static_cast<uint8_t*>(bitmap.getPixels());
              for (int y = 0; y < height; ++y) {
                const int src_offset = y * rowstride;
                if (src_offset + row_bytes >
                    static_cast<int>(pixels.size())) {
                  break;
                }
                for (int x = 0; x < width; ++x) {
                  const uint8_t a = pixels[src_offset + x * 4 + 0];
                  const uint8_t r = pixels[src_offset + x * 4 + 1];
                  const uint8_t g = pixels[src_offset + x * 4 + 2];
                  const uint8_t b = pixels[src_offset + x * 4 + 3];
                  const SkColor color = SkColorSetARGB(a, r, g, b);
                  memcpy(dst + y * bitmap.rowBytes() + x * 4, &color,
                         sizeof(color));
                }
              }
              image = gfx::Image::CreateFrom1xBitmap(bitmap);
            }
          }
        }
      }
    }
  }
  reader.PopInt32(&expire_timeout);

  const bool replace =
      replaces_id != 0 && mc &&
      mc->FindNotificationById(std::to_string(replaces_id));
  const uint32_t id = replace ? replaces_id : next_id_++;
  const std::string id_str = std::to_string(id);
  if (mc) {
    auto notification = std::make_unique<message_center::Notification>(
        message_center::NOTIFICATION_TYPE_SIMPLE, id_str,
        base::UTF8ToUTF16(summary), SanitizeNotificationMarkup(body),
        ui::ImageModel::FromImage(image), base::UTF8ToUTF16(app_name), GURL(),
        message_center::NotifierId(message_center::NotifierType::APPLICATION,
                                   app_name),
        message_center::RichNotificationData(), nullptr);
    if (!buttons.empty()) {
      notification->set_buttons(buttons);
    }
    if (!image.IsEmpty()) {
      notification->SetImage(image);
    }
    if (urgency == 0) {
      notification->set_priority(message_center::MIN_PRIORITY);
    } else if (urgency >= kFdUrgencyHigh) {
      notification->set_priority(message_center::MAX_PRIORITY);
      notification->SetSystemPriority();
    }
    notification->set_never_timeout(expire_timeout == 0);
    actions_by_id_[id_str] = action_ids;
    if (replace) {
      mc->UpdateNotification(id_str, std::move(notification));
    } else {
      mc->AddNotification(std::move(notification));
    }
  }
  return id;
}

}
