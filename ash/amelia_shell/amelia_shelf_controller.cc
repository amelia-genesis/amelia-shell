#include "ash/amelia_shell/amelia_shelf_controller.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_app_list_client.h"
#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/public/cpp/app_menu_constants.h"
#include "ash/public/cpp/shelf_item.h"
#include "ash/public/cpp/shelf_item_delegate.h"
#include "ash/public/cpp/shelf_types.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/shelf/shelf_context_menu_model.h"
#include "ash/shell.h"
#include "ash/wm/desks/desk.h"
#include "ash/wm/desks/desks_controller.h"
#include "ash/wm/desks/desks_histogram_enums.h"
#include "ash/wm/desks/desks_util.h"
#include "ash/wm/window_state.h"
#include "base/auto_reset.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/i18n/case_conversion.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "cc/paint/paint_flags.h"
#include "components/exo/shell_surface_util.h"
#include "components/exo/window_properties.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/aura/client/aura_constants.h"
#include "ui/aura/client/window_types.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/views/widget/widget.h"
#include "ui/wm/core/window_util.h"

namespace ash::amelia {
namespace {

bool IsTrackableAppWindow(aura::Window* window) {
  if (!window || window->GetType() != aura::client::WINDOW_TYPE_NORMAL) {
    return false;
  }
  if (window->GetProperty(ash::kHideInShelfKey)) {
    return false;
  }
  aura::Window* parent = window->parent();
  if (!parent || !ash::desks_util::IsDeskContainer(parent)) {
    return false;
  }
  if (wm::GetTransientParent(window) != nullptr) {
    return false;
  }
  return true;
}

std::string SanitizeWindowFallbackId(std::string_view value) {
  std::string normalized = NormalizeWindowAppId(value);
  std::string sanitized =
      normalized.empty() ? base::ToLowerASCII(value) : std::move(normalized);
  std::replace(sanitized.begin(), sanitized.end(), '|', '-');
  if (sanitized.starts_with("window:")) {
    return sanitized;
  }
  return "window:" + sanitized;
}

gfx::ImageSkia CreateShelfMonogramIcon(const std::string& app_id,
                                       const std::u16string& title) {
  constexpr std::array<SkColor, 6> kColors = {
      SkColorSetARGB(255, 59, 130, 246),  SkColorSetARGB(255, 16, 185, 129),
      SkColorSetARGB(255, 245, 158, 11),  SkColorSetARGB(255, 139, 92, 246),
      SkColorSetARGB(255, 236, 72, 153),  SkColorSetARGB(255, 20, 184, 166),
  };
  uint32_t hash = 2166136261u;
  for (unsigned char c : app_id) {
    hash = (hash ^ c) * 16777619u;
  }
  const SkColor bg = kColors[hash % kColors.size()];
  std::u16string src = title.empty()
                           ? base::UTF8ToUTF16(NormalizeWindowAppId(app_id))
                           : title;
  std::u16string initial = u"A";
  for (char16_t ch : src) {
    if (!base::IsAsciiWhitespace(ch)) {
      initial = base::i18n::ToUpper(std::u16string(1, ch));
      break;
    }
  }
  gfx::Canvas canvas(gfx::Size(36, 36), 1.0f, false);
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setColor(bg);
  canvas.DrawCircle(gfx::PointF(18.0f, 18.0f), 16.0f, flags);
  canvas.DrawStringRectWithFlags(
      initial,
      gfx::FontList({"Roboto"}, gfx::Font::NORMAL, 16,
                    gfx::Font::Weight::MEDIUM),
      SK_ColorWHITE, gfx::Rect(0, 0, 36, 36),
      gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_SUBPIXEL_RENDERING);
  return gfx::ImageSkia::CreateFrom1xBitmap(canvas.GetBitmap());
}

class AmeliaShelfItemDelegate final : public ash::ShelfItemDelegate {
 public:
  AmeliaShelfItemDelegate(const ash::ShelfID& shelf_id,
                          AmeliaAppListClient* app_list_client,
                          AmeliaShelfController* shelf_controller)
      : ash::ShelfItemDelegate(shelf_id),
        app_list_client_(app_list_client),
        shelf_controller_(shelf_controller) {}
  ~AmeliaShelfItemDelegate() override = default;

  void ItemSelected(std::unique_ptr<ui::Event> event,
                    int64_t display_id,
                    ash::ShelfLaunchSource source,
                    ItemSelectedCallback callback,
                    const ItemFilterPredicate& filter_predicate) override {
    if (shelf_controller_ &&
        shelf_controller_->ActivateOrToggleApp(app_id(), false)) {
      std::move(callback).Run(ash::SHELF_ACTION_WINDOW_ACTIVATED, {});
      return;
    }
    const bool known_entry =
        app_list_client_ &&
        app_list_client_->FindEntryById(app_id()) != nullptr;
    if (app_list_client_) {
      app_list_client_->LaunchById(app_id());
    }
    std::move(callback).Run(
        known_entry ? ash::SHELF_ACTION_NEW_WINDOW_CREATED
                    : ash::SHELF_ACTION_NONE,
        {});
  }

  void GetContextMenu(int64_t display_id,
                      GetContextMenuCallback callback) override {
    auto menu = std::make_unique<ash::ShelfContextMenuModel>(this, display_id,
                                                             true);
    const bool running =
        shelf_controller_ && shelf_controller_->HasRunningWindows(app_id());
    if (app_list_client_ && app_list_client_->FindEntryById(app_id())) {
      menu->AddItem(ash::LAUNCH_NEW, running ? u"New window" : u"Open");
      if (auto* model = ash::ShelfModel::Get()) {
        const bool pinned = model->IsAppPinned(app_id());
        menu->AddItem(ash::TOGGLE_PIN, pinned ? u"Unpin" : u"Pin to shelf");
      }
    }
    if (running) {
      menu->AddItem(ash::MENU_CLOSE, u"Close");
    }
    std::move(callback).Run(std::move(menu));
  }

  void ExecuteCommand(bool from_context_menu,
                      int64_t command_id,
                      int32_t event_flags,
                      int64_t display_id) override {
    if (command_id == ash::LAUNCH_NEW) {
      if (app_list_client_) {
        app_list_client_->LaunchById(app_id(), true);
      }
    } else if (command_id == ash::TOGGLE_PIN) {
      if (auto* model = ash::ShelfModel::Get()) {
        if (model->IsAppPinned(app_id())) {
          model->UnpinAppWithID(app_id());
        } else {
          model->PinExistingItemWithID(app_id());
        }
      }
    } else if (command_id == ash::MENU_CLOSE) {
      Close();
    }
  }

  void Close() override {
    if (shelf_controller_) {
      shelf_controller_->CloseAppWindows(app_id());
    }
  }

 private:
  raw_ptr<AmeliaAppListClient> app_list_client_;
  raw_ptr<AmeliaShelfController> shelf_controller_;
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

}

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

  if (aura::Env::HasInstance()) {
    env_observation_.Observe(aura::Env::GetInstance());
  }
  if (ash::Shell::HasInstance()) {
    if (aura::Window* root = ash::Shell::GetPrimaryRootWindow()) {
      activation_client_ = wm::GetActivationClient(root);
      if (activation_client_) {
        activation_client_->AddObserver(this);
      }
    }
  }
  TrackExistingWindows();
}

void AmeliaShelfController::Shutdown() {
  window_observations_.RemoveAllObservations();
  env_observation_.Reset();
  if (activation_client_) {
    activation_client_->RemoveObserver(this);
    activation_client_ = nullptr;
  }
  window_to_app_id_.clear();
  app_id_to_windows_.clear();
  if (shelf_model_) {
    shelf_model_->RemoveObserver(this);
    shelf_model_->SetShelfItemFactory(nullptr);
    shelf_model_->DestroyItemDelegates();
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
      base::AutoReset<bool> updating(&updating_model_, true);
      shelf_model_->Set(i, item);
    }
  }
}

bool AmeliaShelfController::HasRunningWindows(const std::string& app_id) const {
  auto it = app_id_to_windows_.find(app_id);
  return it != app_id_to_windows_.end() && !it->second.empty();
}

bool AmeliaShelfController::ActivateOrToggleApp(const std::string& app_id,
                                                bool restore_only) {
  auto it = app_id_to_windows_.find(app_id);
  if (it == app_id_to_windows_.end() || it->second.empty()) {
    return false;
  }
  std::vector<raw_ptr<aura::Window>>& wins = it->second;

  auto bring_to_front = [](aura::Window* win) {
    if (!win) {
      return;
    }
    if (auto* desks = ash::DesksController::Get()) {
      for (const auto& desk : desks->desks()) {
        if (std::find(desk->windows().begin(), desk->windows().end(), win) !=
            desk->windows().end()) {
          if (desk.get() != desks->active_desk()) {
            desks->ActivateDesk(desk.get(),
                                ash::DesksSwitchSource::kWindowActivated);
          }
          break;
        }
      }
    }
    if (auto* ws = ash::WindowState::Get(win); ws && ws->IsMinimized()) {
      ws->Unminimize();
    }
    win->Show();
    wm::ActivateWindow(win);
  };

  for (aura::Window* w : wins) {
    if (auto* ws = ash::WindowState::Get(w); ws && ws->IsMinimized()) {
      bring_to_front(w);
      return true;
    }
  }

  if (restore_only) {
    return false;
  }

  aura::Window* active =
      activation_client_ ? activation_client_->GetActiveWindow() : nullptr;
  if (wins.size() == 1) {
    aura::Window* w = wins[0];
    if (w == active) {
      if (auto* ws = ash::WindowState::Get(w)) {
        ws->Minimize();
      }
    } else {
      bring_to_front(w);
    }
    return true;
  }

  for (size_t i = 0; i < wins.size(); ++i) {
    if (wins[i] == active) {
      bring_to_front(wins[(i + 1) % wins.size()]);
      return true;
    }
  }
  bring_to_front(wins.front());
  return true;
}

void AmeliaShelfController::CloseAppWindows(const std::string& app_id) {
  auto it = app_id_to_windows_.find(app_id);
  if (it == app_id_to_windows_.end()) {
    return;
  }
  std::vector<aura::Window*> copy;
  copy.reserve(it->second.size());
  for (aura::Window* w : it->second) {
    copy.push_back(w);
  }
  for (aura::Window* w : copy) {
    if (!w || !window_to_app_id_.contains(w)) {
      continue;
    }
    if (views::Widget* widget = views::Widget::GetWidgetForNativeWindow(w)) {
      widget->Close();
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
    if (item->image.isNull()) {
      item->image =
          app_list_client_->LoadFallbackIconForAppId(app_id.app_id);
    }
  }
  if (item->image.isNull()) {
    item->image = CreateShelfMonogramIcon(app_id.app_id, item->title);
  }
  return item;
}

std::unique_ptr<ash::ShelfItemDelegate>
AmeliaShelfController::CreateShelfItemDelegateForAppId(
    const std::string& app_id) {
  return std::make_unique<AmeliaShelfItemDelegate>(ash::ShelfID(app_id),
                                                   app_list_client_, this);
}

void AmeliaShelfController::ShelfItemAdded(int index) {
  if (!loading_pins_ && !updating_model_) {
    SavePins();
  }
}

void AmeliaShelfController::ShelfItemRemoved(int index,
                                             const ash::ShelfItem& old_item) {
  if (!loading_pins_ && !updating_model_) {
    SavePins();
  }
}

void AmeliaShelfController::ShelfItemMoved(int start_index, int target_index) {
  if (!loading_pins_ && !updating_model_) {
    SavePins();
  }
}

void AmeliaShelfController::ShelfItemChanged(int index,
                                             const ash::ShelfItem& old_item) {
  if (loading_pins_ || updating_model_ || !shelf_model_ || index < 0 ||
      index >= shelf_model_->item_count()) {
    return;
  }
  if (old_item.type != shelf_model_->items()[index].type) {
    SavePins();
  }
}

void AmeliaShelfController::OnWindowInitialized(aura::Window* window) {
  if (!window || window->GetType() != aura::client::WINDOW_TYPE_NORMAL) {
    return;
  }
  if (!window_observations_.IsObservingSource(window)) {
    window_observations_.AddObservation(window);
  }
  TrackOrUpdateWindow(window);
}

void AmeliaShelfController::OnWindowParentChanged(aura::Window* window,
                                                  aura::Window* parent) {
  TrackOrUpdateWindow(window);
}

void AmeliaShelfController::OnWindowPropertyChanged(aura::Window* window,
                                                    const void* key,
                                                    intptr_t old) {
  if (syncing_window_property_) {
    return;
  }
  if (key == ash::kAppIDKey || key == ash::kShelfIDKey ||
      key == aura::client::kTitleKey || key == exo::kApplicationIdKey ||
      key == ash::kHideInShelfKey) {
    TrackOrUpdateWindow(window);
  }
}

void AmeliaShelfController::OnWindowTitleChanged(aura::Window* window) {
  TrackOrUpdateWindow(window);
}

void AmeliaShelfController::OnWindowDestroying(aura::Window* window) {
  UntrackWindow(window);
  if (window_observations_.IsObservingSource(window)) {
    window_observations_.RemoveObservation(window);
  }
}

void AmeliaShelfController::OnWindowActivated(
    wm::ActivationChangeObserver::ActivationReason reason,
    aura::Window* gained_active,
    aura::Window* lost_active) {
  if (gained_active) {
    TrackOrUpdateWindow(gained_active);
  }
}

void AmeliaShelfController::TrackExistingWindows() {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  for (aura::Window* root : ash::Shell::GetAllRootWindows()) {
    for (aura::Window* container : ash::desks_util::GetDesksContainers(root)) {
      for (aura::Window* child : container->children()) {
        if (child->GetType() == aura::client::WINDOW_TYPE_NORMAL) {
          if (!window_observations_.IsObservingSource(child)) {
            window_observations_.AddObservation(child);
          }
          TrackOrUpdateWindow(child);
        }
      }
    }
  }
}

std::string AmeliaShelfController::ResolveShelfAppId(
    aura::Window* window) const {
  std::string raw_id;
  if (const std::string* prop_app = window->GetProperty(ash::kAppIDKey);
      prop_app && !prop_app->empty()) {
    raw_id = *prop_app;
  }
  if (raw_id.empty()) {
    if (const std::string* exo_id = exo::GetShellApplicationId(window);
        exo_id && !exo_id->empty()) {
      raw_id = *exo_id;
    }
  }
  if (raw_id.empty()) {
    if (const std::string* prop_shelf = window->GetProperty(ash::kShelfIDKey);
        prop_shelf && !prop_shelf->empty()) {
      ash::ShelfID sid = ash::ShelfID::Deserialize(prop_shelf);
      if (!sid.app_id.empty() && !sid.app_id.starts_with("window:")) {
        raw_id = sid.app_id;
      }
    }
  }
  const std::string title = base::UTF16ToUTF8(window->GetTitle());
  if (app_list_client_) {
    std::string matched =
        app_list_client_->FindDesktopIdForWindow(raw_id, title);
    if (!matched.empty()) {
      return matched;
    }
  }
  if (!raw_id.empty()) {
    return SanitizeWindowFallbackId(raw_id);
  }
  if (!title.empty()) {
    return SanitizeWindowFallbackId(title);
  }
  return "window:app";
}

void AmeliaShelfController::TrackOrUpdateWindow(aura::Window* window) {
  if (!IsTrackableAppWindow(window)) {
    UntrackWindow(window);
    return;
  }
  if (!window_observations_.IsObservingSource(window)) {
    window_observations_.AddObservation(window);
  }
  const std::string new_id = ResolveShelfAppId(window);
  const std::string serialized = ash::ShelfID(new_id).Serialize();
  const std::string* current_prop = window->GetProperty(ash::kShelfIDKey);
  if (!current_prop || *current_prop != serialized) {
    base::AutoReset<bool> prop_guard(&syncing_window_property_, true);
    window->SetProperty(ash::kShelfIDKey, serialized);
  }
  auto it = window_to_app_id_.find(window);
  if (it != window_to_app_id_.end() && it->second == new_id) {
    SyncShelfStatusForApp(new_id, window->GetTitle());
    return;
  }
  if (it != window_to_app_id_.end()) {
    const std::string old_id = it->second;
    auto& old_vec = app_id_to_windows_[old_id];
    std::erase(old_vec, window);
    if (old_vec.empty()) {
      app_id_to_windows_.erase(old_id);
    }
    window_to_app_id_.erase(it);
    SyncShelfStatusForApp(old_id, u"");
  }

  window_to_app_id_[window] = new_id;
  app_id_to_windows_[new_id].push_back(window);
  SyncShelfStatusForApp(new_id, window->GetTitle());
}

void AmeliaShelfController::UntrackWindow(aura::Window* window) {
  auto it = window_to_app_id_.find(window);
  if (it == window_to_app_id_.end()) {
    return;
  }
  const std::string app_id = it->second;
  window_to_app_id_.erase(it);
  auto map_it = app_id_to_windows_.find(app_id);
  if (map_it != app_id_to_windows_.end()) {
    std::erase(map_it->second, window);
    if (map_it->second.empty()) {
      app_id_to_windows_.erase(map_it);
    }
  }
  SyncShelfStatusForApp(app_id, u"");
}

void AmeliaShelfController::SyncShelfStatusForApp(
    const std::string& app_id,
    const std::u16string& fallback_title) {
  if (!shelf_model_ || app_id.empty()) {
    return;
  }
  const bool running = HasRunningWindows(app_id);
  const int idx = shelf_model_->ItemIndexByAppID(app_id);

  base::AutoReset<bool> updating(&updating_model_, true);
  auto resolve_title = [&](const std::string& id,
                           const std::u16string& fallback) -> std::u16string {
    if (app_list_client_) {
      if (const DesktopAppEntry* entry = app_list_client_->FindEntryById(id)) {
        if (!entry->name.empty()) {
          return base::UTF8ToUTF16(entry->name);
        }
      }
    }
    if (!fallback.empty()) {
      return fallback;
    }
    std::string norm = NormalizeWindowAppId(id);
    return base::UTF8ToUTF16(norm.empty() ? id : norm);
  };
  auto resolve_image = [&](const std::string& id,
                           const std::u16string& title) -> gfx::ImageSkia {
    if (app_list_client_) {
      gfx::ImageSkia img = app_list_client_->GetIconById(id);
      if (!img.isNull()) {
        return img;
      }
      img = app_list_client_->LoadFallbackIconForAppId(id);
      if (!img.isNull()) {
        return img;
      }
    }
    return CreateShelfMonogramIcon(id, title);
  };

  if (idx >= 0) {
    ash::ShelfItem item = shelf_model_->items()[idx];
    if (!running && item.type == ash::TYPE_APP) {
      shelf_model_->RemoveItemAt(idx);
    } else {
      item.status = running ? ash::STATUS_RUNNING : ash::STATUS_CLOSED;
      if (running && item.type == ash::TYPE_APP) {
        const std::u16string next_title = resolve_title(app_id, fallback_title);
        if (!next_title.empty()) {
          item.title = next_title;
        }
        gfx::ImageSkia real_icon;
        if (app_list_client_) {
          real_icon = app_list_client_->GetIconById(app_id);
          if (real_icon.isNull()) {
            real_icon = app_list_client_->LoadFallbackIconForAppId(app_id);
          }
        }
        if (!real_icon.isNull()) {
          item.image = real_icon;
        } else if (item.image.isNull()) {
          item.image = CreateShelfMonogramIcon(app_id, item.title);
        }
      }
      shelf_model_->Set(idx, item);
    }
  } else if (running) {
    ash::ShelfItem item;
    item.id = ash::ShelfID(app_id);
    item.type = ash::TYPE_APP;
    item.status = ash::STATUS_RUNNING;
    item.title = resolve_title(app_id, fallback_title);
    item.image = resolve_image(app_id, item.title);
    shelf_model_->Add(item, std::make_unique<AmeliaShelfItemDelegate>(
                                item.id, app_list_client_, this));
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
  item.status =
      HasRunningWindows(desktop_id) ? ash::STATUS_RUNNING : ash::STATUS_CLOSED;
  item.title = base::UTF8ToUTF16(entry->name);
  item.image = app_list_client_->GetIconById(desktop_id);
  shelf_model_->Add(item, std::make_unique<AmeliaShelfItemDelegate>(
                              item.id, app_list_client_, this));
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
  constexpr std::array<std::string_view, 4> kSettingsCandidates = {
      "amelia-settings.desktop", "org.gnome.Settings.desktop",
      "gnome-control-center.desktop", "xfce4-settings-manager.desktop"};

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

}
