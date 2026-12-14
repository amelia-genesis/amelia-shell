// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/system/ime/kimpanel_host.h"

#include <dbus/dbus.h>

#include <cctype>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <utility>

#include "ash/shell.h"
#include "ash/system/status_area_widget.h"
#include "ash/system/tray/imaged_tray_icon.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "cc/paint/paint_flags.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/bus.h"
#include "dbus/exported_object.h"
#include "dbus/message.h"
#include "dbus/object_path.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/ime/ash/ime_bridge.h"
#include "ui/base/ime/ash/ime_candidate_window_handler_interface.h"
#include "ui/base/ime/candidate_window.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/view.h"

namespace ash {
namespace {

constexpr char kKimpanelServiceName[] = "org.kde.impanel";
constexpr char kKimpanelServiceName2[] = "org.kde.impanel2";
constexpr char kKimpanelObjectPath[] = "/org/freedesktop/impanel";
constexpr char kKimpanelInterface[] = "org.kde.impanel";
constexpr char kKimpanel2Interface[] = "org.kde.impanel2";
constexpr char kKimpanelInputMethodInterface[] = "org.kde.kimpanel.inputmethod";

constexpr int64_t kKimpanelTrayIconId = 20000;
constexpr int64_t kCustomTrayIconViewIdOffset = 10000;
constexpr int kKimpanelIconSizePx = 20;
constexpr int kConfigureCommandId = 9000;

std::string DeriveImeBadgeCode(const std::string& label,
                               const std::string& icon,
                               const std::string& tip) {
  std::string trimmed = base::TrimWhitespaceASCII(label, base::TRIM_ALL);
  if (!trimmed.empty() && trimmed.size() <= 3) {
    bool all_ascii_alnum = true;
    for (unsigned char c : trimmed) {
      if (!std::isalnum(c)) {
        all_ascii_alnum = false;
        break;
      }
    }
    if (all_ascii_alnum) {
      std::string upper = base::ToUpperASCII(trimmed);
      if (upper.size() > 2) {
        upper.resize(2);
      }
      return upper;
    }
  }
  const std::string combined =
      base::ToLowerASCII(label + " " + icon + " " + tip);
  if (combined.find("lotus") != std::string::npos ||
      combined.find("unikey") != std::string::npos ||
      combined.find("bamboo") != std::string::npos ||
      combined.find("telex") != std::string::npos ||
      combined.find("viet") != std::string::npos ||
      combined.find("xkb:vn") != std::string::npos) {
    return "VI";
  }
  if (combined.find("keyboard-us") != std::string::npos ||
      combined.find("english") != std::string::npos ||
      combined.find("en_us") != std::string::npos ||
      combined.find("en-us") != std::string::npos ||
      combined.find("xkb:us") != std::string::npos) {
    return "EN";
  }
  if (combined.find("mozc") != std::string::npos ||
      combined.find("anthy") != std::string::npos ||
      combined.find("kkc") != std::string::npos ||
      combined.find("japanese") != std::string::npos) {
    return "JP";
  }
  if (combined.find("hangul") != std::string::npos ||
      combined.find("korean") != std::string::npos) {
    return "KR";
  }
  if (combined.find("pinyin") != std::string::npos ||
      combined.find("rime") != std::string::npos ||
      combined.find("chinese") != std::string::npos) {
    return "ZH";
  }
  std::string letters;
  const std::string& src = !trimmed.empty() ? trimmed : tip;
  for (unsigned char c : src) {
    if (std::isalnum(c)) {
      letters.push_back(static_cast<char>(std::toupper(c)));
      if (letters.size() == 2) {
        break;
      }
    }
  }
  return letters.empty() ? "IM" : letters;
}

gfx::ImageSkia LoadKimpanelIconPng(const std::string& icon_name) {
  if (icon_name.empty() || icon_name == "input-keyboard" ||
      base::StartsWith(icon_name, "keyboard",
                       base::CompareCase::INSENSITIVE_ASCII)) {
    return gfx::ImageSkia();
  }
  auto try_load = [](const base::FilePath& path) -> gfx::ImageSkia {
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
    return gfx::ImageSkiaOperations::CreateResizedImage(
        gfx::ImageSkia::CreateFrom1xBitmap(bmp),
        skia::ImageOperations::RESIZE_GOOD,
        gfx::Size(kKimpanelIconSizePx, kKimpanelIconSizePx));
  };
  if (icon_name.find('/') != std::string::npos) {
    gfx::ImageSkia direct = try_load(base::FilePath(icon_name));
    if (!direct.isNull()) {
      return direct;
    }
  }
  std::vector<base::FilePath> roots;
  if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
    base::FilePath h(home);
    roots.push_back(h.Append(".local/share/icons"));
    roots.push_back(h.Append(".icons"));
  }
  roots.emplace_back("/usr/share/icons/Papirus");
  roots.emplace_back("/usr/share/icons/hicolor");
  roots.emplace_back("/usr/share/icons/Adwaita");
  constexpr const char* kSizes[] = {"24x24", "32x32", "48x48", "22x22",
                                    "16x16", "64x64"};
  constexpr const char* kCats[] = {"apps", "status", "panel"};
  for (const base::FilePath& root : roots) {
    if (!base::DirectoryExists(root)) {
      continue;
    }
    for (const char* sz : kSizes) {
      for (const char* cat : kCats) {
        gfx::ImageSkia img = try_load(
            root.Append(sz).Append(cat).Append(icon_name + ".png"));
        if (!img.isNull()) {
          return img;
        }
      }
    }
  }
  return try_load(
      base::FilePath("/usr/share/pixmaps").Append(icon_name + ".png"));
}

gfx::ImageSkia CreateKimpanelTrayImage(const std::string& label,
                                       const std::string& icon_name,
                                       const std::string& tip) {
  if (gfx::ImageSkia png = LoadKimpanelIconPng(icon_name); !png.isNull()) {
    return png;
  }
  const std::string badge = DeriveImeBadgeCode(label, icon_name, tip);
  gfx::Canvas canvas(gfx::Size(kKimpanelIconSizePx, kKimpanelIconSizePx), 2.0f,
                     false);
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setColor(badge == "VI" ? SkColorSetARGB(255, 63, 81, 181)
                               : SkColorSetARGB(255, 58, 66, 82));
  canvas.DrawRoundRect(gfx::Rect(1, 1, 18, 18), 5, flags);
  canvas.DrawStringRectWithFlags(
      base::UTF8ToUTF16(badge),
      gfx::FontList({"Roboto"}, gfx::Font::NORMAL, 9,
                    gfx::Font::Weight::BOLD),
      SK_ColorWHITE, gfx::Rect(0, 0, kKimpanelIconSizePx, kKimpanelIconSizePx),
      gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_SUBPIXEL_RENDERING);
  return gfx::ImageSkia::CreateFromBitmap(canvas.GetBitmap(), 2.0f);
}

ImagedTrayIcon* FindKimpanelTrayIcon(int64_t display_id) {
  if (!Shell::HasInstance()) {
    return nullptr;
  }
  aura::Window* root = Shell::Get()->GetRootWindowForDisplayId(display_id);
  if (!root) {
    return nullptr;
  }
  StatusAreaWidget* status_area = StatusAreaWidget::ForWindow(root);
  if (!status_area || !status_area->GetContentsView()) {
    return nullptr;
  }
  const int view_id =
      static_cast<int>(kKimpanelTrayIconId + kCustomTrayIconViewIdOffset);
  views::View* view = status_area->GetContentsView()->GetViewByID(view_id);
  return view ? static_cast<ImagedTrayIcon*>(view) : nullptr;
}

void OnExported(const std::string& interface_name,
                const std::string& method_name,
                bool success) {
  if (!success) {
    LOG(ERROR) << "KimpanelHost: Failed to export " << interface_name << "."
               << method_name;
  }
}

}  // namespace

class KimpanelHost::KimpanelMenuDelegate : public ui::SimpleMenuModel::Delegate {
 public:
  KimpanelMenuDelegate(base::WeakPtr<KimpanelHost> host,
                       std::vector<std::string> property_keys)
      : host_(std::move(host)), property_keys_(std::move(property_keys)) {}

  void ExecuteCommand(int command_id, int event_flags) override {
    if (!host_) {
      return;
    }
    if (command_id == kConfigureCommandId) {
      host_->EmitConfigure();
      return;
    }
    if (command_id >= 0 &&
        static_cast<size_t>(command_id) < property_keys_.size()) {
      host_->EmitTriggerProperty(property_keys_[command_id]);
    }
  }

 private:
  base::WeakPtr<KimpanelHost> host_;
  std::vector<std::string> property_keys_;
};

// ---------------------------------------------------------------------------
// KimpanelHost::KimpanelServiceProvider
// ---------------------------------------------------------------------------

class KimpanelHost::KimpanelServiceProvider
    : public CrosDBusService::ServiceProviderInterface {
 public:
  explicit KimpanelServiceProvider(base::WeakPtr<KimpanelHost> host)
      : host_(std::move(host)) {}

  void Start(scoped_refptr<dbus::ExportedObject> exported_object) override {
    auto* host = host_.get();
    if (host) {
      host->exported_object_ = exported_object;
    }

    // Export org.kde.impanel2 methods
    exported_object->ExportMethod(
        kKimpanel2Interface, "SetSpotRect",
        base::BindRepeating(&KimpanelServiceProvider::SetSpotRect, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanel2Interface, "SetSpotRect2",
        base::BindRepeating(&KimpanelServiceProvider::SetSpotRect2, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanel2Interface, "SetLookupTable",
        base::BindRepeating(&KimpanelServiceProvider::SetLookupTable, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanel2Interface, "SetLookupTableEnabled",
        base::BindRepeating(&KimpanelServiceProvider::SetLookupTableEnabled, host_),
        base::BindOnce(&OnExported));

    // Also export SetSpotRect / SetSpotRect2 / SetLookupTable on org.kde.impanel
    exported_object->ExportMethod(
        kKimpanelInterface, "SetSpotRect",
        base::BindRepeating(&KimpanelServiceProvider::SetSpotRect, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "SetSpotRect2",
        base::BindRepeating(&KimpanelServiceProvider::SetSpotRect2, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "SetLookupTable",
        base::BindRepeating(&KimpanelServiceProvider::SetLookupTable, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "SetLookupTableEnabled",
        base::BindRepeating(&KimpanelServiceProvider::SetLookupTableEnabled, host_),
        base::BindOnce(&OnExported));

    // Export org.kde.impanel signal triggers / callers
    exported_object->ExportMethod(
        kKimpanelInterface, "PanelCreated",
        base::BindRepeating(&KimpanelServiceProvider::PanelCreated, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "PanelCreated2",
        base::BindRepeating(&KimpanelServiceProvider::PanelCreated2, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "SelectCandidate",
        base::BindRepeating(&KimpanelServiceProvider::SelectCandidate, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "LookupTablePageUp",
        base::BindRepeating(&KimpanelServiceProvider::LookupTablePageUp, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "LookupTablePageDown",
        base::BindRepeating(&KimpanelServiceProvider::LookupTablePageDown, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "TriggerProperty",
        base::BindRepeating(&KimpanelServiceProvider::TriggerProperty, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "MovePreeditCaret",
        base::BindRepeating(&KimpanelServiceProvider::MovePreeditCaret, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "Configure",
        base::BindRepeating(&KimpanelServiceProvider::Configure, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "ReloadConfig",
        base::BindRepeating(&KimpanelServiceProvider::ReloadConfig, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInterface, "Exit",
        base::BindRepeating(&KimpanelServiceProvider::Exit, host_),
        base::BindOnce(&OnExported));

    // Export org.kde.kimpanel.inputmethod methods (so clients can call via method call)
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "UpdatePreeditText",
        base::BindRepeating(&KimpanelServiceProvider::UpdatePreeditText, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "UpdateAux",
        base::BindRepeating(&KimpanelServiceProvider::UpdateAux, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "ShowPreedit",
        base::BindRepeating(&KimpanelServiceProvider::ShowPreedit, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "ShowAux",
        base::BindRepeating(&KimpanelServiceProvider::ShowAux, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "ShowLookupTable",
        base::BindRepeating(&KimpanelServiceProvider::ShowLookupTable, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "UpdateLookupTable",
        base::BindRepeating(&KimpanelServiceProvider::UpdateLookupTableMethod, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "UpdateSpotLocation",
        base::BindRepeating(&KimpanelServiceProvider::UpdateSpotLocation, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "UpdateSpotLocation2",
        base::BindRepeating(&KimpanelServiceProvider::UpdateSpotLocation2, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "RegisterProperties",
        base::BindRepeating(&KimpanelServiceProvider::RegisterProperties, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "UpdateProperty",
        base::BindRepeating(&KimpanelServiceProvider::UpdateProperty, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "ExecDialog",
        base::BindRepeating(&KimpanelServiceProvider::ExecDialog, host_),
        base::BindOnce(&OnExported));
    exported_object->ExportMethod(
        kKimpanelInputMethodInterface, "ExecMenu",
        base::BindRepeating(&KimpanelServiceProvider::ExecMenu, host_),
        base::BindOnce(&OnExported));

    // PanelCreated/PanelCreated2 are emitted from OnOwnership once connected.
  }

 private:
  static void SetSpotRect(base::WeakPtr<KimpanelHost> host,
                          dbus::MethodCall* call,
                          dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    int32_t x = 0, y = 0, w = 0, h = 0;
    if (reader.PopInt32(&x) && reader.PopInt32(&y) &&
        reader.PopInt32(&w) && reader.PopInt32(&h)) {
      if (auto* hptr = host.get()) {
        hptr->SetSpotRect(x, y, w, h);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void SetSpotRect2(base::WeakPtr<KimpanelHost> host,
                           dbus::MethodCall* call,
                           dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    int32_t x = 0, y = 0, w = 0, h = 0;
    double scale = 1.0;
    if (reader.PopInt32(&x) && reader.PopInt32(&y) &&
        reader.PopInt32(&w) && reader.PopInt32(&h)) {
      reader.PopDouble(&scale);
      if (auto* hptr = host.get()) {
        hptr->SetSpotRect2(x, y, w, h, scale);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void SetLookupTable(base::WeakPtr<KimpanelHost> host,
                             dbus::MethodCall* call,
                             dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::vector<std::string> labels;
    std::vector<std::string> texts;
    std::vector<std::string> attrs;
    bool has_prev = false;
    bool has_next = false;
    int32_t cursor = 0;
    int32_t layout = 0;
    if (reader.PopArrayOfStrings(&labels) &&
        reader.PopArrayOfStrings(&texts) &&
        reader.PopArrayOfStrings(&attrs) &&
        reader.PopBool(&has_prev) &&
        reader.PopBool(&has_next) &&
        reader.PopInt32(&cursor) &&
        reader.PopInt32(&layout)) {
      if (auto* hptr = host.get()) {
        hptr->SetLookupTable(labels, texts, attrs, has_prev, has_next, cursor, layout);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void SetLookupTableEnabled(base::WeakPtr<KimpanelHost> host,
                                    dbus::MethodCall* call,
                                    dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    bool enabled = false;
    if (reader.PopBool(&enabled)) {
      if (auto* hptr = host.get()) {
        hptr->SetLookupTableEnabled(enabled);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void PanelCreated(base::WeakPtr<KimpanelHost> host,
                           dbus::MethodCall* call,
                           dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitPanelCreated();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void PanelCreated2(base::WeakPtr<KimpanelHost> host,
                            dbus::MethodCall* call,
                            dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitPanelCreated2();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void SelectCandidate(base::WeakPtr<KimpanelHost> host,
                              dbus::MethodCall* call,
                              dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    int32_t index = 0;
    if (reader.PopInt32(&index)) {
      if (auto* hptr = host.get()) {
        hptr->EmitSelectCandidate(index);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void LookupTablePageUp(base::WeakPtr<KimpanelHost> host,
                                dbus::MethodCall* call,
                                dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitLookupTablePageUp();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void LookupTablePageDown(base::WeakPtr<KimpanelHost> host,
                                  dbus::MethodCall* call,
                                  dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitLookupTablePageDown();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void TriggerProperty(base::WeakPtr<KimpanelHost> host,
                              dbus::MethodCall* call,
                              dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::string key;
    if (reader.PopString(&key)) {
      if (auto* hptr = host.get()) {
        hptr->EmitTriggerProperty(key);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void MovePreeditCaret(base::WeakPtr<KimpanelHost> host,
                               dbus::MethodCall* call,
                               dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    int32_t pos = 0;
    if (reader.PopInt32(&pos)) {
      if (auto* hptr = host.get()) {
        hptr->EmitMovePreeditCaret(pos);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void Configure(base::WeakPtr<KimpanelHost> host,
                        dbus::MethodCall* call,
                        dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitConfigure();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void ReloadConfig(base::WeakPtr<KimpanelHost> host,
                           dbus::MethodCall* call,
                           dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitReloadConfig();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void Exit(base::WeakPtr<KimpanelHost> host,
                   dbus::MethodCall* call,
                   dbus::ExportedObject::ResponseSender sender) {
    if (auto* hptr = host.get()) {
      hptr->EmitExit();
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void UpdatePreeditText(base::WeakPtr<KimpanelHost> host,
                                dbus::MethodCall* call,
                                dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::string text, attr;
    if (reader.PopString(&text)) {
      reader.PopString(&attr);
      if (auto* hptr = host.get()) {
        hptr->OnUpdatePreeditText(text, attr);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void UpdateAux(base::WeakPtr<KimpanelHost> host,
                        dbus::MethodCall* call,
                        dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::string text, attr;
    if (reader.PopString(&text)) {
      reader.PopString(&attr);
      if (auto* hptr = host.get()) {
        hptr->OnUpdateAux(text, attr);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void ShowPreedit(base::WeakPtr<KimpanelHost> host,
                          dbus::MethodCall* call,
                          dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    bool visible = false;
    if (reader.PopBool(&visible)) {
      if (auto* hptr = host.get()) {
        hptr->OnShowPreedit(visible);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void ShowAux(base::WeakPtr<KimpanelHost> host,
                      dbus::MethodCall* call,
                      dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    bool visible = false;
    if (reader.PopBool(&visible)) {
      if (auto* hptr = host.get()) {
        hptr->OnShowAux(visible);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void ShowLookupTable(base::WeakPtr<KimpanelHost> host,
                              dbus::MethodCall* call,
                              dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    bool visible = false;
    if (reader.PopBool(&visible)) {
      if (auto* hptr = host.get()) {
        hptr->OnShowLookupTable(visible);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void UpdateLookupTableMethod(base::WeakPtr<KimpanelHost> host,
                                      dbus::MethodCall* call,
                                      dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::vector<std::string> labels, texts, attrs;
    bool has_prev = false, has_next = false;
    if (reader.PopArrayOfStrings(&labels) &&
        reader.PopArrayOfStrings(&texts) &&
        reader.PopArrayOfStrings(&attrs)) {
      reader.PopBool(&has_prev);
      reader.PopBool(&has_next);
      if (auto* hptr = host.get()) {
        hptr->OnUpdateLookupTable(labels, texts, attrs, has_prev, has_next);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void UpdateSpotLocation(base::WeakPtr<KimpanelHost> host,
                                 dbus::MethodCall* call,
                                 dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    int32_t x = 0, y = 0;
    if (reader.PopInt32(&x) && reader.PopInt32(&y)) {
      if (auto* hptr = host.get()) {
        hptr->OnUpdateSpotLocation(x, y);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void UpdateSpotLocation2(base::WeakPtr<KimpanelHost> host,
                                  dbus::MethodCall* call,
                                  dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    int32_t x = 0, y = 0, w = 0, h = 0;
    if (reader.PopInt32(&x) && reader.PopInt32(&y) &&
        reader.PopInt32(&w) && reader.PopInt32(&h)) {
      if (auto* hptr = host.get()) {
        hptr->OnUpdateSpotLocation2(x, y, w, h);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void RegisterProperties(base::WeakPtr<KimpanelHost> host,
                                 dbus::MethodCall* call,
                                 dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::vector<std::string> props;
    if (reader.PopArrayOfStrings(&props)) {
      if (auto* hptr = host.get()) {
        hptr->OnRegisterProperties(props);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void UpdateProperty(base::WeakPtr<KimpanelHost> host,
                             dbus::MethodCall* call,
                             dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::string prop;
    if (reader.PopString(&prop)) {
      if (auto* hptr = host.get()) {
        hptr->OnUpdateProperty(prop);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void ExecDialog(base::WeakPtr<KimpanelHost> host,
                         dbus::MethodCall* call,
                         dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::string prop;
    if (reader.PopString(&prop)) {
      if (auto* hptr = host.get()) {
        hptr->OnExecDialog(prop);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  static void ExecMenu(base::WeakPtr<KimpanelHost> host,
                       dbus::MethodCall* call,
                       dbus::ExportedObject::ResponseSender sender) {
    dbus::MessageReader reader(call);
    std::vector<std::string> props;
    if (reader.PopArrayOfStrings(&props)) {
      if (auto* hptr = host.get()) {
        hptr->OnExecMenu(props);
      }
    }
    std::move(sender).Run(dbus::Response::FromMethodCall(call));
  }

  base::WeakPtr<KimpanelHost> host_;
};

// ---------------------------------------------------------------------------
// KimpanelHost::DBusFilterHelper: intercepts org.kde.kimpanel.inputmethod signals
// ---------------------------------------------------------------------------

class KimpanelHost::DBusFilterHelper
    : public base::RefCountedThreadSafe<KimpanelHost::DBusFilterHelper> {
 public:
  DBusFilterHelper(base::WeakPtr<KimpanelHost> host,
                   scoped_refptr<base::SequencedTaskRunner> origin_task_runner)
      : host_(std::move(host)), origin_task_runner_(std::move(origin_task_runner)) {}

  void SetUp(scoped_refptr<dbus::Bus> bus) {
    bus_ = std::move(bus);
    if (!bus_->Connect()) {
      return;
    }
    dbus::Error error;
    bus_->AddMatch("type='signal',interface='org.kde.kimpanel.inputmethod'",
                   &error);
    if (error.IsValid()) {
      LOG(WARNING) << "KimpanelHost: Failed to add match rule: " << error.message();
    }
    bus_->AddFilterFunction(&DBusFilterHelper::FilterCallback, this);
    registered_ = true;
  }

  void TearDown() {
    if (registered_ && bus_) {
      dbus::Error error;
      bus_->RemoveMatch("type='signal',interface='org.kde.kimpanel.inputmethod'",
                        &error);
      bus_->RemoveFilterFunction(&DBusFilterHelper::FilterCallback, this);
      registered_ = false;
    }
  }

 private:
  friend class base::RefCountedThreadSafe<DBusFilterHelper>;
  ~DBusFilterHelper() = default;

  static DBusHandlerResult FilterCallback(DBusConnection* conn,
                                          DBusMessage* raw_message,
                                          void* user_data) {
    auto* helper = static_cast<DBusFilterHelper*>(user_data);
    if (dbus_message_get_type(raw_message) == DBUS_MESSAGE_TYPE_SIGNAL) {
      const char* iface = dbus_message_get_interface(raw_message);
      if (iface && std::string_view(iface) == kKimpanelInputMethodInterface) {
        // Signal::FromRawMessage takes ownership of a ref that libdbus still
        // holds for the caller after FilterCallback returns.
        dbus_message_ref(raw_message);
        std::unique_ptr<dbus::Signal> signal =
            dbus::Signal::FromRawMessage(raw_message);
        if (signal) {
          helper->origin_task_runner_->PostTask(
              FROM_HERE,
              base::BindOnce(&KimpanelHost::OnSignalReceived,
                             helper->host_, std::move(signal)));
        }
      }
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
  }

  base::WeakPtr<KimpanelHost> host_;
  scoped_refptr<base::SequencedTaskRunner> origin_task_runner_;
  scoped_refptr<dbus::Bus> bus_;
  bool registered_ = false;
};

// ---------------------------------------------------------------------------
// KimpanelHost
// ---------------------------------------------------------------------------

std::unique_ptr<KimpanelHost> KimpanelHost::Create() {
  dbus::Bus::Options options;
  options.bus_type = dbus::Bus::SESSION;
  options.connection_type = dbus::Bus::PRIVATE;
  options.disconnected_callback = base::DoNothing();
  auto host = std::unique_ptr<KimpanelHost>(
      new KimpanelHost(base::MakeRefCounted<dbus::Bus>(std::move(options))));
  host->Init();
  return host;
}

KimpanelHost::KimpanelHost(scoped_refptr<dbus::Bus> bus)
    : bus_(std::move(bus)) {}

KimpanelHost::~KimpanelHost() {
  if (filter_helper_ && bus_) {
    bus_->GetDBusTaskRunner()->PostTask(
        FROM_HERE,
        base::BindOnce(&DBusFilterHelper::TearDown, filter_helper_));
  }
  service_.reset();
  if (tray_icon_registered_ && Shell::HasInstance()) {
    TrayIconConfiguration config;
    config.id = kKimpanelTrayIconId;
    int64_t display_id = display::Screen::Get()
                             ? display::Screen::Get()->GetPrimaryDisplay().id()
                             : 0;
    Shell::Get()->RemoveStatusTrayIcon(config, display_id);
    tray_icon_registered_ = false;
  }
}

void KimpanelHost::Init() {
  origin_task_runner_ = base::SingleThreadTaskRunner::GetCurrentDefault();
  service_ = CrosDBusService::Create(
      bus_.get(), kKimpanelServiceName,
      dbus::ObjectPath(kKimpanelObjectPath),
      CrosDBusService::CreateServiceProviderList(
          std::make_unique<KimpanelServiceProvider>(weak_ptr_factory_.GetWeakPtr())));

  bus_->RequestOwnership(
      kKimpanelServiceName2,
      dbus::Bus::REQUIRE_PRIMARY_ALLOW_REPLACEMENT,
      base::BindOnce(&KimpanelHost::OnOwnership,
                     weak_ptr_factory_.GetWeakPtr()));

  filter_helper_ = base::MakeRefCounted<DBusFilterHelper>(
      weak_ptr_factory_.GetWeakPtr(), origin_task_runner_);
  bus_->GetDBusTaskRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(&DBusFilterHelper::SetUp, filter_helper_, bus_));
}

void KimpanelHost::OnOwnership(const std::string& service_name, bool success) {
  if (!success) {
    LOG(WARNING) << "KimpanelHost: Failed to acquire secondary ownership of "
                 << service_name;
    return;
  }
  EmitPanelCreated();
  EmitPanelCreated2();
}

void KimpanelHost::SetSpotRect(int32_t x, int32_t y, int32_t w, int32_t h) {
  cursor_bounds_ = gfx::Rect(x, y, w, h);
  if (auto* bridge = IMEBridge::Get()) {
    if (auto* handler = bridge->GetCandidateWindowHandler()) {
      handler->SetCursorAndCompositionBounds(cursor_bounds_, cursor_bounds_);
    }
  }
}

void KimpanelHost::SetSpotRect2(int32_t x, int32_t y, int32_t w, int32_t h, double scale) {
  if (scale <= 0.0) {
    scale = 1.0;
  }
  cursor_bounds_ = gfx::Rect(x, y, w, h);
  if (auto* bridge = IMEBridge::Get()) {
    if (auto* handler = bridge->GetCandidateWindowHandler()) {
      handler->SetCursorAndCompositionBounds(cursor_bounds_, cursor_bounds_);
    }
  }
}

void KimpanelHost::SetLookupTable(const std::vector<std::string>& labels,
                                 const std::vector<std::string>& texts,
                                 const std::vector<std::string>& attrs,
                                 bool has_prev,
                                 bool has_next,
                                 int32_t cursor,
                                 int32_t layout) {
  cached_candidate_window_.mutable_candidates()->clear();
  if (texts.empty()) {
    // CandidateWindow::GetInfolistEntries divides by page_size(); never set 0.
    cached_candidate_window_.set_page_size(1);
    cached_candidate_window_.set_cursor_position(0);
    cached_candidate_window_.set_is_cursor_visible(false);
    lookup_table_enabled_ = false;
    if (auto* bridge = IMEBridge::Get()) {
      if (auto* handler = bridge->GetCandidateWindowHandler()) {
        handler->HideLookupTable();
      }
    }
    return;
  }
  cached_candidate_window_.set_page_size(static_cast<uint32_t>(texts.size()));
  cached_candidate_window_.set_cursor_position(cursor >= 0 ? static_cast<uint32_t>(cursor) : 0);
  cached_candidate_window_.set_is_cursor_visible(true);
  cached_candidate_window_.set_orientation(
      layout == 0 ? ui::CandidateWindow::HORIZONTAL : ui::CandidateWindow::VERTICAL);
  cached_candidate_window_.set_is_user_selecting(true);

  for (size_t i = 0; i < texts.size(); ++i) {
    ui::CandidateWindow::Entry entry;
    if (i < labels.size()) {
      entry.label = base::UTF8ToUTF16(labels[i]);
    }
    entry.value = base::UTF8ToUTF16(texts[i]);
    if (i < attrs.size()) {
      entry.annotation = base::UTF8ToUTF16(attrs[i]);
    }
    cached_candidate_window_.mutable_candidates()->push_back(std::move(entry));
  }

  lookup_table_enabled_ = true;
  if (auto* bridge = IMEBridge::Get()) {
    if (auto* handler = bridge->GetCandidateWindowHandler()) {
      handler->UpdateLookupTable(cached_candidate_window_);
    }
  }
}

void KimpanelHost::SetLookupTableEnabled(bool enabled) {
  lookup_table_enabled_ = enabled;
  if (auto* bridge = IMEBridge::Get()) {
    if (auto* handler = bridge->GetCandidateWindowHandler()) {
      if (enabled) {
        handler->UpdateLookupTable(cached_candidate_window_);
      } else {
        handler->HideLookupTable();
      }
    }
  }
}

void KimpanelHost::OnUpdatePreeditText(const std::string& text, const std::string& attr) {
  preedit_text_ = text;
  if (auto* bridge = IMEBridge::Get()) {
    if (auto* handler = bridge->GetCandidateWindowHandler()) {
      handler->UpdatePreeditText(base::UTF8ToUTF16(text),
                                 static_cast<uint32_t>(preedit_caret_pos_ >= 0 ? preedit_caret_pos_ : 0),
                                 /*visible=*/!text.empty());
    }
  }
}

void KimpanelHost::OnUpdateAux(const std::string& text, const std::string& attr) {
  aux_text_ = text;
  cached_candidate_window_.set_auxiliary_text(text);
  cached_candidate_window_.set_is_auxiliary_text_visible(!text.empty());
  if (lookup_table_enabled_) {
    if (auto* bridge = IMEBridge::Get()) {
      if (auto* handler = bridge->GetCandidateWindowHandler()) {
        handler->UpdateLookupTable(cached_candidate_window_);
      }
    }
  }
}

void KimpanelHost::OnShowPreedit(bool visible) {
  if (auto* bridge = IMEBridge::Get()) {
    if (auto* handler = bridge->GetCandidateWindowHandler()) {
      handler->UpdatePreeditText(base::UTF8ToUTF16(preedit_text_),
                                 static_cast<uint32_t>(preedit_caret_pos_ >= 0 ? preedit_caret_pos_ : 0),
                                 visible);
    }
  }
}

void KimpanelHost::OnShowAux(bool visible) {
  cached_candidate_window_.set_is_auxiliary_text_visible(visible);
  if (lookup_table_enabled_) {
    if (auto* bridge = IMEBridge::Get()) {
      if (auto* handler = bridge->GetCandidateWindowHandler()) {
        handler->UpdateLookupTable(cached_candidate_window_);
      }
    }
  }
}

void KimpanelHost::OnShowLookupTable(bool visible) {
  SetLookupTableEnabled(visible);
}

void KimpanelHost::OnUpdateLookupTable(const std::vector<std::string>& labels,
                                      const std::vector<std::string>& texts,
                                      const std::vector<std::string>& attrs,
                                      bool has_prev,
                                      bool has_next) {
  SetLookupTable(labels, texts, attrs, has_prev, has_next, /*cursor=*/0, /*layout=*/1);
}

void KimpanelHost::OnUpdateSpotLocation(int32_t x, int32_t y) {
  SetSpotRect(x, y, 0, 0);
}

void KimpanelHost::OnUpdateSpotLocation2(int32_t x, int32_t y, int32_t w, int32_t h) {
  SetSpotRect(x, y, w, h);
}

void KimpanelHost::OnRegisterProperties(const std::vector<std::string>& props) {
  properties_.clear();
  for (const auto& p : props) {
    ParseAndAddProperty(p);
  }
  UpdateStatusIndicator();
}

void KimpanelHost::OnUpdateProperty(const std::string& prop) {
  ParseAndAddProperty(prop);
  UpdateStatusIndicator();
}

void KimpanelHost::OnExecDialog(const std::string& prop) {
  VLOG(1) << "KimpanelHost: ExecDialog " << prop;
}

void KimpanelHost::OnExecMenu(const std::vector<std::string>& props) {
  VLOG(1) << "KimpanelHost: ExecMenu with " << props.size() << " items";
}

void KimpanelHost::EmitPanelCreated() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "PanelCreated");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitPanelCreated2() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "PanelCreated2");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitSelectCandidate(int32_t index) {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "SelectCandidate");
  dbus::MessageWriter writer(&signal);
  writer.AppendInt32(index);
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitLookupTablePageUp() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "LookupTablePageUp");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitLookupTablePageDown() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "LookupTablePageDown");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitTriggerProperty(const std::string& key) {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "TriggerProperty");
  dbus::MessageWriter writer(&signal);
  writer.AppendString(key);
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitMovePreeditCaret(int32_t pos) {
  preedit_caret_pos_ = pos;
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "MovePreeditCaret");
  dbus::MessageWriter writer(&signal);
  writer.AppendInt32(pos);
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitConfigure() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "Configure");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitReloadConfig() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "ReloadConfig");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::EmitExit() {
  if (!exported_object_ || !bus_ || bus_->GetConnectionName().empty()) return;
  dbus::Signal signal(kKimpanelInterface, "Exit");
  exported_object_->SendSignal(&signal);
}

void KimpanelHost::OnSignalReceived(std::unique_ptr<dbus::Signal> signal) {
  if (!signal) {
    return;
  }
  const std::string member = signal->GetMember();
  dbus::MessageReader reader(signal.get());

  if (member == "UpdatePreeditText") {
    std::string text, attr;
    if (reader.PopString(&text)) {
      reader.PopString(&attr);
      OnUpdatePreeditText(text, attr);
    }
  } else if (member == "UpdateAux") {
    std::string text, attr;
    if (reader.PopString(&text)) {
      reader.PopString(&attr);
      OnUpdateAux(text, attr);
    }
  } else if (member == "ShowPreedit") {
    bool visible = false;
    if (reader.PopBool(&visible)) {
      OnShowPreedit(visible);
    }
  } else if (member == "ShowAux") {
    bool visible = false;
    if (reader.PopBool(&visible)) {
      OnShowAux(visible);
    }
  } else if (member == "ShowLookupTable") {
    bool visible = false;
    if (reader.PopBool(&visible)) {
      OnShowLookupTable(visible);
    }
  } else if (member == "UpdateLookupTable") {
    std::vector<std::string> labels, texts, attrs;
    bool has_prev = false, has_next = false;
    if (reader.PopArrayOfStrings(&labels) &&
        reader.PopArrayOfStrings(&texts) &&
        reader.PopArrayOfStrings(&attrs)) {
      reader.PopBool(&has_prev);
      reader.PopBool(&has_next);
      OnUpdateLookupTable(labels, texts, attrs, has_prev, has_next);
    }
  } else if (member == "UpdateSpotLocation") {
    int32_t x = 0, y = 0;
    if (reader.PopInt32(&x) && reader.PopInt32(&y)) {
      OnUpdateSpotLocation(x, y);
    }
  } else if (member == "UpdateSpotLocation2") {
    int32_t x = 0, y = 0, w = 0, h = 0;
    if (reader.PopInt32(&x) && reader.PopInt32(&y) &&
        reader.PopInt32(&w) && reader.PopInt32(&h)) {
      OnUpdateSpotLocation2(x, y, w, h);
    }
  } else if (member == "RegisterProperties") {
    std::vector<std::string> props;
    if (reader.PopArrayOfStrings(&props)) {
      OnRegisterProperties(props);
    }
  } else if (member == "UpdateProperty") {
    std::string prop;
    if (reader.PopString(&prop)) {
      OnUpdateProperty(prop);
    }
  } else if (member == "ExecDialog") {
    std::string prop;
    if (reader.PopString(&prop)) {
      OnExecDialog(prop);
    }
  } else if (member == "ExecMenu") {
    std::vector<std::string> props;
    if (reader.PopArrayOfStrings(&props)) {
      OnExecMenu(props);
    }
  }
}

void KimpanelHost::ParseAndAddProperty(const std::string& prop_str) {
  std::vector<std::string> parts =
      base::SplitString(prop_str, ":", base::KEEP_WHITESPACE,
                        base::SPLIT_WANT_ALL);
  if (parts.empty() || parts[0].empty()) {
    return;
  }
  KimpanelProperty prop;
  prop.key = parts[0];
  if (parts.size() > 1) prop.label = parts[1];
  if (parts.size() > 2) prop.icon = parts[2];
  if (parts.size() > 3) prop.tip = parts[3];
  if (parts.size() > 4) prop.hint = parts[4];

  bool updated = false;
  for (auto& existing : properties_) {
    if (existing.key == prop.key) {
      existing = prop;
      updated = true;
      break;
    }
  }
  if (!updated) {
    properties_.push_back(std::move(prop));
  }
}

void KimpanelHost::UpdateStatusIndicator() {
  if (!Shell::HasInstance()) {
    return;
  }
  if (properties_.empty()) {
    if (tray_icon_registered_) {
      TrayIconConfiguration config;
      config.id = kKimpanelTrayIconId;
      int64_t display_id = display::Screen::Get()
                               ? display::Screen::Get()->GetPrimaryDisplay().id()
                               : 0;
      Shell::Get()->RemoveStatusTrayIcon(config, display_id);
      tray_icon_registered_ = false;
    }
    return;
  }

  const auto& prop = properties_.front();
  TrayIconConfiguration config;
  config.id = kKimpanelTrayIconId;
  config.image = CreateKimpanelTrayImage(prop.label, prop.icon, prop.tip);
  const std::string tip = !prop.tip.empty() ? prop.tip : prop.label;
  if (!tip.empty()) {
    config.tool_tip = base::UTF8ToUTF16(tip);
  }

  int64_t display_id = display::Screen::Get()
                           ? display::Screen::Get()->GetPrimaryDisplay().id()
                           : 0;
  if (!tray_icon_registered_) {
    tray_icon_registered_ = Shell::Get()->AddStatusTrayIcon(
        config, display_id,
        base::BindRepeating(&KimpanelHost::OnTrayIconClicked,
                            weak_ptr_factory_.GetWeakPtr()));
  } else {
    Shell::Get()->UpdateStatusTrayIcon(config, display_id);
  }

  if (ImagedTrayIcon* icon = FindKimpanelTrayIcon(display_id)) {
    std::vector<std::string> keys;
    keys.reserve(properties_.size());
    for (const auto& item : properties_) {
      keys.push_back(item.key);
    }
    menu_delegate_ = std::make_unique<KimpanelMenuDelegate>(
        weak_ptr_factory_.GetWeakPtr(), std::move(keys));
    auto model = std::make_unique<ui::SimpleMenuModel>(menu_delegate_.get());
    for (size_t i = 0; i < properties_.size(); ++i) {
      const std::string& text = !properties_[i].tip.empty()
                                    ? properties_[i].tip
                                    : properties_[i].label;
      if (!text.empty()) {
        model->AddItem(static_cast<int>(i), base::UTF8ToUTF16(text));
      }
    }
    if (model->GetItemCount() > 0) {
      model->AddSeparator(ui::NORMAL_SEPARATOR);
    }
    model->AddItem(kConfigureCommandId, u"Configure Input Method");
    icon->SetContextMenuModel(std::move(model), menu_delegate_.get());
  }
}

void KimpanelHost::OnTrayIconClicked() {
  if (!properties_.empty()) {
    EmitTriggerProperty(properties_.front().key);
  }
}

}  // namespace ash
