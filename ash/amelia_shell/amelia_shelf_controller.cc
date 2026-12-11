// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_shelf_controller.h"

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_app_list_client.h"
#include "ash/public/cpp/app_menu_constants.h"
#include "ash/public/cpp/shelf_item.h"
#include "ash/public/cpp/shelf_item_delegate.h"
#include "ash/public/cpp/shelf_types.h"
#include "ash/shelf/shelf_context_menu_model.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "ui/menus/simple_menu_model.h"

namespace ash::amelia {
namespace {

class AmeliaShelfItemDelegate final : public ash::ShelfItemDelegate {
 public:
  AmeliaShelfItemDelegate(const ash::ShelfID& shelf_id,
                          AmeliaAppListClient* app_list_client)
      : ash::ShelfItemDelegate(shelf_id), app_list_client_(app_list_client) {}
  ~AmeliaShelfItemDelegate() override = default;

  void ItemSelected(std::unique_ptr<ui::Event> event,
                    int64_t display_id,
                    ash::ShelfLaunchSource source,
                    ItemSelectedCallback callback,
                    const ItemFilterPredicate& filter_predicate) override {
    if (app_list_client_) {
      app_list_client_->LaunchById(app_id());
    }
    std::move(callback).Run(ash::SHELF_ACTION_NEW_WINDOW_CREATED, {});
  }

  void GetContextMenu(int64_t display_id,
                      GetContextMenuCallback callback) override {
    auto menu = std::make_unique<ash::ShelfContextMenuModel>(
        this, display_id, /*menu_in_shelf=*/true);
    menu->AddItem(ash::LAUNCH_NEW, u"Open");
    if (auto* model = ash::ShelfModel::Get()) {
      const bool pinned = model->IsAppPinned(app_id());
      menu->AddItem(ash::TOGGLE_PIN, pinned ? u"Unpin" : u"Pin to shelf");
    }
    std::move(callback).Run(std::move(menu));
  }

  void ExecuteCommand(bool from_context_menu,
                      int64_t command_id,
                      int32_t event_flags,
                      int64_t display_id) override {
    if (command_id == ash::LAUNCH_NEW) {
      if (app_list_client_) {
        app_list_client_->LaunchById(app_id());
      }
    } else if (command_id == ash::TOGGLE_PIN) {
      if (auto* model = ash::ShelfModel::Get()) {
        if (model->IsAppPinned(app_id())) {
          model->UnpinAppWithID(app_id());
        } else {
          model->PinExistingItemWithID(app_id());
        }
      }
    }
  }

  void Close() override {}

 private:
  raw_ptr<AmeliaAppListClient> app_list_client_;
};

std::string FindFirstInstalledDesktopId(
    const AmeliaAppListClient* client,
    base::span<const std::string_view> candidates) {
  if (!client) {
    return {};
  }
  for (std::string_view candidate : candidates) {
    std::string id(candidate);
    if (client->FindEntryById(id)) {
      return id;
    }
  }
  return {};
}

}  // namespace

AmeliaShelfController::AmeliaShelfController() = default;

AmeliaShelfController::~AmeliaShelfController() {
  Shutdown();
}

void AmeliaShelfController::Initialize(AmeliaAppListClient* app_list_client,
                                       const base::FilePath& config_dir) {
  app_list_client_ = app_list_client;
  pins_file_ = config_dir.Append("shelf_pins.conf");
  shelf_model_ = ash::ShelfModel::Get();
  if (!shelf_model_) {
    return;
  }
  shelf_model_->SetShelfItemFactory(this);
  shelf_model_->AddObserver(this);
  LoadOrPopulateDefaultPins();
}

void AmeliaShelfController::Shutdown() {
  if (shelf_model_) {
    shelf_model_->RemoveObserver(this);
    shelf_model_->SetShelfItemFactory(nullptr);
    shelf_model_ = nullptr;
  }
  app_list_client_ = nullptr;
}

void AmeliaShelfController::RefreshIcons() {
  if (!shelf_model_ || !app_list_client_) {
    return;
  }
  const int count = shelf_model_->item_count();
  for (int i = 0; i < count; ++i) {
    ash::ShelfItem item = shelf_model_->items()[i];
    if (item.id.app_id.empty()) {
      continue;
    }
    gfx::ImageSkia updated_icon = app_list_client_->GetIconById(item.id.app_id);
    if (!updated_icon.isNull()) {
      item.image = updated_icon;
      shelf_model_->Set(i, item);
    }
  }
}

std::unique_ptr<ash::ShelfItem> AmeliaShelfController::CreateShelfItemForApp(
    const ash::ShelfID& app_id,
    ash::ShelfItemStatus status,
    ash::ShelfItemType shelf_item_type,
    const std::u16string& title) {
  auto item = std::make_unique<ash::ShelfItem>();
  item->id = app_id;
  item->status = status;
  item->type = shelf_item_type;
  item->title = title;
  if (app_list_client_) {
    if (const DesktopAppEntry* entry =
            app_list_client_->FindEntryById(app_id.app_id)) {
      if (item->title.empty()) {
        item->title = base::UTF8ToUTF16(entry->name);
      }
    }
    item->image = app_list_client_->GetIconById(app_id.app_id);
  }
  return item;
}

std::unique_ptr<ash::ShelfItemDelegate>
AmeliaShelfController::CreateShelfItemDelegateForAppId(
    const std::string& app_id) {
  if (!app_list_client_ || !app_list_client_->FindEntryById(app_id)) {
    return nullptr;
  }
  return std::make_unique<AmeliaShelfItemDelegate>(ash::ShelfID(app_id),
                                                   app_list_client_);
}

void AmeliaShelfController::ShelfItemAdded(int index) {
  if (!loading_pins_) {
    SavePins();
  }
}

void AmeliaShelfController::ShelfItemRemoved(int index,
                                             const ash::ShelfItem& old_item) {
  if (!loading_pins_) {
    SavePins();
  }
}

void AmeliaShelfController::ShelfItemMoved(int start_index, int target_index) {
  if (!loading_pins_) {
    SavePins();
  }
}

bool AmeliaShelfController::PinDesktopApp(const std::string& desktop_id) {
  if (!shelf_model_ || !app_list_client_ || desktop_id.empty()) {
    return false;
  }
  if (shelf_model_->IsAppPinned(desktop_id)) {
    return true;
  }
  const DesktopAppEntry* entry = app_list_client_->FindEntryById(desktop_id);
  if (!entry) {
    return false;
  }
  ash::ShelfItem item;
  item.id = ash::ShelfID(desktop_id);
  item.type = ash::TYPE_PINNED_APP;
  item.status = ash::STATUS_CLOSED;
  item.title = base::UTF8ToUTF16(entry->name);
  item.image = app_list_client_->GetIconById(desktop_id);
  shelf_model_->Add(item, std::make_unique<AmeliaShelfItemDelegate>(
                              item.id, app_list_client_));
  return true;
}

void AmeliaShelfController::LoadOrPopulateDefaultPins() {
  loading_pins_ = true;
  std::string content;
  if (!pins_file_.empty() && base::PathExists(pins_file_) &&
      base::ReadFileToString(pins_file_, &content)) {
    for (std::string_view line :
         base::SplitStringPiece(content, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (line.empty() || line.front() == '#') {
        continue;
      }
      PinDesktopApp(std::string(line));
    }
    loading_pins_ = false;
    return;
  }

  constexpr std::array<std::string_view, 5> kBrowserCandidates = {
      "chromium.desktop", "firefox-esr.desktop", "firefox.desktop",
      "google-chrome.desktop", "brave-browser.desktop"};
  constexpr std::array<std::string_view, 4> kFilesCandidates = {
      "org.gnome.Nautilus.desktop", "thunar.desktop", "pcmanfm.desktop",
      "nemo.desktop"};
  constexpr std::array<std::string_view, 6> kTerminalCandidates = {
      "org.gnome.Ptyxis.desktop", "foot.desktop",
      "org.gnome.Console.desktop", "xfce4-terminal.desktop",
      "Alacritty.desktop", "alacritty.desktop"};
  constexpr std::array<std::string_view, 1> kWallpaperCandidates = {
      "amelia-wallpaper.desktop"};
  constexpr std::array<std::string_view, 1> kStoreCandidates = {
      "amelia-store.desktop"};
  constexpr std::array<std::string_view, 3> kMonitorCandidates = {
      "org.gnome.SystemMonitor.desktop", "gnome-system-monitor.desktop",
      "xfce4-taskmanager.desktop"};
  constexpr std::array<std::string_view, 3> kSettingsCandidates = {
      "org.gnome.Settings.desktop", "gnome-control-center.desktop",
      "xfce4-settings-manager.desktop"};

  for (const auto& id : {
           FindFirstInstalledDesktopId(app_list_client_, kBrowserCandidates),
           FindFirstInstalledDesktopId(app_list_client_, kFilesCandidates),
           FindFirstInstalledDesktopId(app_list_client_, kTerminalCandidates),
           FindFirstInstalledDesktopId(app_list_client_, kStoreCandidates),
           FindFirstInstalledDesktopId(app_list_client_, kWallpaperCandidates),
           FindFirstInstalledDesktopId(app_list_client_, kMonitorCandidates),
           FindFirstInstalledDesktopId(app_list_client_, kSettingsCandidates),
       }) {
    if (!id.empty()) {
      PinDesktopApp(id);
    }
  }
  loading_pins_ = false;
}

void AmeliaShelfController::SavePins() const {
  if (!shelf_model_ || pins_file_.empty()) {
    return;
  }
  std::string out;
  for (const ash::ShelfItem& item : shelf_model_->items()) {
    if (item.type == ash::TYPE_PINNED_APP && !item.id.app_id.empty()) {
      out += item.id.app_id;
      out.push_back('\n');
    }
  }
  base::WriteFile(pins_file_, out);
}

}  // namespace ash::amelia
