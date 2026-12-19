// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_app_list_client.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/app_list/app_list_controller_impl.h"
#include "ash/app_list/app_list_model_provider.h"
#include "ash/app_list/model/app_list_item.h"
#include "ash/app_list/model/app_list_item_list.h"
#include "ash/app_list/model/search/search_result.h"
#include "ash/public/cpp/app_menu_constants.h"
#include "ash/public/cpp/notification_utils.h"
#include "ash/public/cpp/shelf_model.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/i18n/case_conversion.h"
#include "base/json/json_reader.h"
#include "base/path_service.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "base/values.h"
#include "cc/paint/paint_flags.h"
#include "components/sync/model/string_ordinal.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/models/image_model.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/icon_standardizer.h"
#include "ui/gfx/image/image.h"
#include "ui/menus/simple_menu_model.h"
#include "ui/message_center/message_center.h"

namespace ash::amelia {
namespace {

constexpr int kAppIconDimension = 48;
constexpr size_t kMaxSearchResults = 25;

constexpr std::array<SkColor, 6> kBadgeColors = {
    SkColorSetARGB(255, 59, 130, 246),  SkColorSetARGB(255, 16, 185, 129),
    SkColorSetARGB(255, 245, 158, 11),  SkColorSetARGB(255, 139, 92, 246),
    SkColorSetARGB(255, 236, 72, 153),  SkColorSetARGB(255, 20, 184, 166),
};

gfx::ImageSkia CreateFallbackAppIcon(const DesktopAppEntry& entry) {
  uint32_t hash = 2166136261u;
  for (unsigned char c : entry.desktop_id) {
    hash = (hash ^ c) * 16777619u;
  }
  SkColor bg = kBadgeColors[hash % kBadgeColors.size()];

  std::u16string title = base::UTF8ToUTF16(entry.name);
  std::u16string initial = u"A";
  for (char16_t ch : title) {
    if (!base::IsAsciiWhitespace(ch)) {
      initial = base::i18n::ToUpper(std::u16string(1, ch));
      break;
    }
  }

  gfx::Canvas canvas(gfx::Size(kAppIconDimension, kAppIconDimension), 1.0f,
                     false);
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setColor(bg);
  canvas.DrawCircle(gfx::PointF(24.0f, 24.0f), 22.0f, flags);
  canvas.DrawStringRectWithFlags(
      initial,
      gfx::FontList({"Roboto"}, gfx::Font::NORMAL, 20,
                    gfx::Font::Weight::MEDIUM),
      SK_ColorWHITE, gfx::Rect(0, 0, kAppIconDimension, kAppIconDimension),
      gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_SUBPIXEL_RENDERING);
  return gfx::ImageSkia::CreateFrom1xBitmap(canvas.GetBitmap());
}

gfx::ImageSkia LoadOrCreateAppIcon(
    const DesktopAppEntry& entry,
    const std::vector<base::FilePath>& search_dirs) {
  base::FilePath icon_path = ResolveDesktopIconPath(entry.icon, search_dirs);
  if (!icon_path.empty()) {
    SkBitmap gdk_bmp = DecodeImageViaGdkPixbuf(icon_path, 96, 0);
    if (!gdk_bmp.drawsNothing()) {
      return gfx::CreateStandardAppIconImage(
          gfx::ImageSkia::CreateFrom1xBitmap(gdk_bmp));
    }
    if (base::EndsWith(icon_path.value(), ".png",
                       base::CompareCase::INSENSITIVE_ASCII)) {
      if (std::optional<std::vector<uint8_t>> bytes =
              base::ReadFileToBytes(icon_path)) {
        SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
        if (!bmp.drawsNothing()) {
          return gfx::CreateStandardAppIconImage(
              gfx::ImageSkia::CreateFrom1xBitmap(bmp));
        }
      }
    }
  }
  return CreateFallbackAppIcon(entry);
}

class AmeliaAppContextMenuModel final : public ui::SimpleMenuModel,
                                        public ui::SimpleMenuModel::Delegate {
 public:
  AmeliaAppContextMenuModel(AmeliaAppListClient* client, std::string app_id)
      : ui::SimpleMenuModel(this),
        client_(client),
        app_id_(std::move(app_id)) {
    AddItem(ash::LAUNCH_NEW, u"Open");
    if (auto* shelf_model = ash::ShelfModel::Get()) {
      const bool pinned = shelf_model->IsAppPinned(app_id_);
      AddItem(ash::TOGGLE_PIN, pinned ? u"Unpin from shelf" : u"Pin to shelf");
    }
  }
  ~AmeliaAppContextMenuModel() override = default;

  void ExecuteCommand(int command_id, int event_flags) override {
    if (command_id == ash::LAUNCH_NEW) {
      if (client_) {
        client_->LaunchById(app_id_);
      }
    } else if (command_id == ash::TOGGLE_PIN) {
      if (auto* shelf_model = ash::ShelfModel::Get()) {
        if (shelf_model->IsAppPinned(app_id_)) {
          shelf_model->UnpinAppWithID(app_id_);
        } else if (shelf_model->ItemIndexByAppID(app_id_) >= 0) {
          shelf_model->PinExistingItemWithID(app_id_);
        } else {
          shelf_model->AddAndPinAppWithFactoryConstructedDelegate(app_id_);
        }
      }
    }
  }

 private:
  raw_ptr<AmeliaAppListClient> client_;
  std::string app_id_;
};

class AmeliaSearchResult final : public ash::SearchResult {
 public:
  AmeliaSearchResult(const DesktopAppEntry& entry,
                     const gfx::ImageSkia& icon,
                     double score) {
    set_id(entry.desktop_id);
    SetTitle(base::UTF8ToUTF16(entry.name));
    if (!entry.generic_name.empty()) {
      SetDetails(base::UTF8ToUTF16(entry.generic_name));
    } else if (!entry.comment.empty()) {
      SetDetails(base::UTF8ToUTF16(entry.comment));
    }
    set_display_type(ash::SearchResultDisplayType::kList);
    set_result_type(ash::AppListSearchResultType::kInstalledApp);
    set_category(ash::AppListSearchResultCategory::kApps);
    set_display_score(score);
    SetIcon(ash::SearchResultIconInfo(ui::ImageModel::FromImageSkia(icon),
                                      kAppIconDimension,
                                      ash::SearchResultIconShape::kDefault,
                                      /*is_placeholder=*/false));
  }

  ~AmeliaSearchResult() override = default;
};

class AmeliaStoreSearchResult final : public ash::SearchResult {
 public:
  AmeliaStoreSearchResult(const std::string& app_id,
                          const std::string& name,
                          const std::string& summary,
                          double score) {
    set_id("store:" + app_id);
    SetTitle(base::UTF8ToUTF16(name));
    SetDetails(summary.empty()
                   ? u"Install from Amelia Store"
                   : base::UTF8ToUTF16(summary + " • Amelia Store"));
    set_display_type(ash::SearchResultDisplayType::kList);
    set_result_type(ash::AppListSearchResultType::kPlayStoreApp);
    set_category(ash::AppListSearchResultCategory::kApps);
    set_display_score(score);
    SetIcon(ash::SearchResultIconInfo(
        ui::ImageModel::FromVectorIcon(ash::kHoldingSpaceDownloadIcon,
                                       SK_ColorWHITE, 32),
        kAppIconDimension, ash::SearchResultIconShape::kCircle,
        /*is_placeholder=*/false));
  }

  ~AmeliaStoreSearchResult() override = default;
};

gfx::ImageSkia CreatePromiseFallbackIcon(const std::string& app_id,
                                         const std::string& name,
                                         const std::string& icon_path_str) {
  if (!icon_path_str.empty()) {
    base::FilePath icon_path(icon_path_str);
    if (base::PathExists(icon_path)) {
      SkBitmap bmp = DecodeImageViaGdkPixbuf(icon_path, /*exact_size=*/64,
                                             /*max_dimension=*/0);
      if (!bmp.drawsNothing()) {
        return gfx::ImageSkia::CreateFrom1xBitmap(bmp);
      }
    }
  }
  DesktopAppEntry tmp;
  tmp.desktop_id = app_id;
  tmp.name = name.empty() ? "App" : name;
  return CreateFallbackAppIcon(tmp);
}

void PostStoreNotification(const std::string& id,
                           const std::u16string& title,
                           const std::u16string& message) {
  auto* mc = message_center::MessageCenter::Get();
  if (!mc) {
    return;
  }
  auto notification = ash::CreateSystemNotificationPtr(
      message_center::NOTIFICATION_TYPE_SIMPLE, "amelia-store:" + id, title,
      message, u"Amelia Store",
      message_center::NotifierId(message_center::NotifierType::SYSTEM_COMPONENT,
                                 "amelia-store",
                                 ash::NotificationCatalogName::kNone),
      message_center::RichNotificationData(),
      base::MakeRefCounted<message_center::NotificationDelegate>(),
      ash::kDefaultAppIcon,
      message_center::SystemNotificationWarningLevel::NORMAL);
  mc->AddNotification(std::move(notification));
}

bool HasOwningSessionDisplay() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  constexpr std::array<base::cstring_view, 2> kDisplayVars = {
      "AMELIA_CHILD_WAYLAND_DISPLAY", "AMELIA_CHILD_DISPLAY"};
  for (base::cstring_view name : kDisplayVars) {
    if (std::optional<std::string> value = env->GetVar(name);
        value && !value->empty()) {
      return true;
    }
  }
  return false;
}

}  // namespace

AmeliaAppListClient::AmeliaAppListClient() = default;
AmeliaAppListClient::~AmeliaAppListClient() = default;

void AmeliaAppListClient::Initialize(ash::AppListControllerImpl* controller,
                                     const base::FilePath& config_dir) {
  controller_ = controller;
  config_dir_ = config_dir;
  next_ordinal_ = syncer::StringOrdinal::CreateInitialOrdinal();
  if (!config_dir_.empty()) {
    installs_file_ = config_dir_.Append("installs.json");
  }
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto cache_home = env->GetVar("XDG_CACHE_HOME");
      cache_home && !cache_home->empty()) {
    store_index_file_ =
        base::FilePath(*cache_home).Append("amelia-shell/store-index.json");
  } else {
    base::FilePath home;
    if (base::PathService::Get(base::DIR_HOME, &home)) {
      store_index_file_ =
          home.Append(".cache/amelia-shell/store-index.json");
    }
  }

  SyncDesktopEntries();

  if (controller_) {
    controller_->SetActiveModel(
        /*profile_id=*/0, &model_, &search_model_,
        ash::AppListModelProvider::Get()->quick_app_access_model());
  }

  for (const base::FilePath& app_dir : GetXdgApplicationDirs()) {
    if (!base::DirectoryExists(app_dir)) {
      continue;
    }
    auto watcher = std::make_unique<base::FilePathWatcher>();
    if (watcher->Watch(
            app_dir, base::FilePathWatcher::Type::kNonRecursive,
            base::BindRepeating(&AmeliaAppListClient::OnWatchedDirChanged,
                                weak_factory_.GetWeakPtr()))) {
      app_dir_watchers_.push_back(std::move(watcher));
    }
  }

  if (!config_dir_.empty() && base::DirectoryExists(config_dir_)) {
    config_watcher_ = std::make_unique<base::FilePathWatcher>();
    if (!config_watcher_->Watch(
            config_dir_, base::FilePathWatcher::Type::kNonRecursive,
            base::BindRepeating(&AmeliaAppListClient::OnConfigDirChanged,
                                weak_factory_.GetWeakPtr()))) {
      config_watcher_.reset();
    } else {
      SyncInstallsFromConfig();
    }
  }
}

void AmeliaAppListClient::SyncDesktopEntries() {
  ordered_entries_ = LoadDesktopAppEntries();
  icon_search_dirs_ = GetXdgIconSearchDirs();
  const std::vector<base::FilePath>& icon_dirs = icon_search_dirs_;

  std::unordered_set<std::string> new_ids;
  new_ids.reserve(ordered_entries_.size());
  for (const DesktopAppEntry& entry : ordered_entries_) {
    new_ids.insert(entry.desktop_id);
  }

  // Remove uninstalled entries (keep active promise items).
  std::vector<std::string> to_remove;
  for (const auto& [id, _] : entries_by_id_) {
    if (!new_ids.contains(id) && !promise_item_ids_.contains(id)) {
      to_remove.push_back(id);
    }
  }
  for (const std::string& id : to_remove) {
    entries_by_id_.erase(id);
    icons_by_id_.erase(id);
    model_.DeleteItem(id);
  }

  for (const DesktopAppEntry& entry : ordered_entries_) {
    const bool exists = entries_by_id_.contains(entry.desktop_id);
    entries_by_id_[entry.desktop_id] = entry;
    if (!exists) {
      gfx::ImageSkia icon = LoadOrCreateAppIcon(entry, icon_dirs);
      icons_by_id_[entry.desktop_id] = icon;

      auto item = std::make_unique<ash::AppListItem>(entry.desktop_id);
      item->SetDefaultIconAndColor(icon, ash::IconColor(),
                                   /*is_placeholder_icon=*/false);
      ash::AppListItem* added = model_.AddItem(std::move(item));
      model_.SetItemPosition(added, next_ordinal_);
      model_.SetItemName(added, entry.name);
      next_ordinal_ = next_ordinal_.CreateAfter();
    }
  }
}

void AmeliaAppListClient::ScheduleDesktopReload() {
  reload_timer_.Start(
      FROM_HERE, base::Milliseconds(400),
      base::BindOnce(&AmeliaAppListClient::SyncDesktopEntries,
                     weak_factory_.GetWeakPtr()));
}

void AmeliaAppListClient::OnWatchedDirChanged(const base::FilePath& path,
                                              bool error) {
  if (!error) {
    ScheduleDesktopReload();
  }
}

void AmeliaAppListClient::OnConfigDirChanged(const base::FilePath& path,
                                             bool error) {
  if (!error) {
    SyncInstallsFromConfig();
  }
}

void AmeliaAppListClient::SyncInstallsFromConfig() {
  if (installs_file_.empty() || !base::PathExists(installs_file_)) {
    return;
  }
  std::string content;
  if (!base::ReadFileToString(installs_file_, &content)) {
    return;
  }
  std::optional<base::DictValue> root =
      base::JSONReader::ReadDict(content, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!root) {
    return;
  }
  const base::ListValue* items = root->FindList("items");
  if (!items) {
    return;
  }

  std::unordered_set<std::string> active_promise_ids;
  bool any_finished = false;

  for (const base::Value& entry_val : *items) {
    const base::DictValue* dict = entry_val.GetIfDict();
    if (!dict) {
      continue;
    }
    const std::string* app_id = dict->FindString("id");
    const std::string* status = dict->FindString("status");
    if (!app_id || app_id->empty() || !status) {
      continue;
    }
    const std::string* name_ptr = dict->FindString("name");
    const std::string app_name = name_ptr && !name_ptr->empty() ? *name_ptr : *app_id;
    const std::string* icon_ptr = dict->FindString("icon_path");
    const double progress = dict->FindDouble("progress").value_or(0.0);
    const std::string promise_id = "promise:" + *app_id;

    if (*status == "pending" || *status == "installing") {
      active_promise_ids.insert(promise_id);
      promise_item_ids_.insert(promise_id);
      ash::AppListItem* existing = model_.FindItem(promise_id);
      if (!existing) {
        auto item = std::make_unique<ash::AppListItem>(promise_id);
        gfx::ImageSkia icon = CreatePromiseFallbackIcon(
            *app_id, app_name, icon_ptr ? *icon_ptr : std::string());
        item->SetDefaultIconAndColor(icon, ash::IconColor(),
                                     /*is_placeholder_icon=*/false);
        item->SetAppStatus(*status == "pending" ? ash::AppStatus::kPending
                                                : ash::AppStatus::kInstalling);
        item->SetProgress(static_cast<float>(std::clamp(progress, 0.0, 1.0)));
        existing = model_.AddItem(std::move(item));
        model_.SetItemPosition(existing, next_ordinal_);
        model_.SetItemName(existing, app_name);
        next_ordinal_ = next_ordinal_.CreateAfter();
      } else {
        existing->SetAppStatus(*status == "pending"
                                   ? ash::AppStatus::kPending
                                   : ash::AppStatus::kInstalling);
        existing->SetProgress(
            static_cast<float>(std::clamp(progress, 0.0, 1.0)));
      }
    } else if (*status == "ready") {
      any_finished = true;
      if (notified_installs_.insert(*app_id).second) {
        PostStoreNotification(
            *app_id, u"Installed " + base::UTF8ToUTF16(app_name),
            u"Ready to launch from the App Drawer.");
      }
    } else if (*status == "error") {
      if (notified_installs_.insert(*app_id + ":err").second) {
        PostStoreNotification(
            *app_id + ":err",
            u"Failed to install " + base::UTF8ToUTF16(app_name),
            u"Check Amelia Store for details.");
      }
    }
  }

  std::vector<std::string> stale;
  for (const std::string& pid : promise_item_ids_) {
    if (!active_promise_ids.contains(pid)) {
      stale.push_back(pid);
    }
  }
  for (const std::string& pid : stale) {
    promise_item_ids_.erase(pid);
    model_.DeleteItem(pid);
  }

  if (any_finished) {
    ScheduleDesktopReload();
  }
}

void AmeliaAppListClient::LoadStoreIndexIfNeeded() {
  if (store_index_file_.empty() || !base::PathExists(store_index_file_)) {
    return;
  }
  base::File::Info info;
  if (!base::GetFileInfo(store_index_file_, &info) ||
      info.last_modified == store_index_mtime_) {
    return;
  }
  std::string content;
  if (!base::ReadFileToString(store_index_file_, &content)) {
    return;
  }
  std::optional<base::DictValue> root =
      base::JSONReader::ReadDict(content, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!root) {
    return;
  }
  const base::ListValue* apps = root->FindList("apps");
  if (!apps) {
    return;
  }
  store_index_.clear();
  for (const base::Value& v : *apps) {
    const base::DictValue* d = v.GetIfDict();
    if (!d) {
      continue;
    }
    const std::string* id = d->FindString("id");
    const std::string* name = d->FindString("name");
    if (!id || !name || id->empty() || name->empty()) {
      continue;
    }
    const std::string* summary = d->FindString("summary");
    store_index_.push_back(
        {*id, *name, summary ? *summary : std::string()});
  }
  store_index_mtime_ = info.last_modified;
}

void AmeliaAppListClient::SetNativeAppLauncher(NativeAppLauncher launcher) {
  native_app_launcher_ = std::move(launcher);
}

void AmeliaAppListClient::SetWindowActivator(WindowActivator activator) {
  window_activator_ = std::move(activator);
}

void AmeliaAppListClient::ReloadAppsAndIcons() {
  SyncDesktopEntries();
  const std::vector<base::FilePath> icon_dirs = GetXdgIconSearchDirs();
  for (const DesktopAppEntry& entry : ordered_entries_) {
    gfx::ImageSkia icon = LoadOrCreateAppIcon(entry, icon_dirs);
    icons_by_id_[entry.desktop_id] = icon;
    if (ash::AppListItem* existing = model_.FindItem(entry.desktop_id)) {
      existing->SetDefaultIconAndColor(icon, ash::IconColor(), false);
    }
  }
}

void AmeliaAppListClient::OpenInStore(const std::string& store_app_id) {
  if (native_app_launcher_ && HasOwningSessionDisplay() &&
      native_app_launcher_.Run("amelia-store.desktop", store_app_id)) {
    if (controller_) {
      controller_->DismissAppList();
    }
    return;
  }
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::string path_env =
      env->GetVar("PATH").value_or("/usr/local/bin:/usr/bin:/bin");
  if (IsExecutableAvailable("amelia-store-ui", path_env)) {
    base::LaunchOptions opts;
    opts.new_process_group = true;
    ApplySessionDisplayEnv(&opts);
    base::Process p = base::LaunchProcess(
        std::vector<std::string>{"amelia-store-ui", "--app=" + store_app_id},
        opts);
    if (p.IsValid()) {
      base::EnsureProcessGetsReaped(std::move(p));
    }
  }
  if (controller_) {
    controller_->DismissAppList();
  }
}

void AmeliaAppListClient::LaunchById(const std::string& id, bool force_new) {
  if (native_app_launcher_ && HasOwningSessionDisplay() &&
      native_app_launcher_.Run(id, std::string())) {
    if (controller_) {
      controller_->DismissAppList();
    }
    return;
  }
  if (!force_new && window_activator_ && window_activator_.Run(id)) {
    if (controller_) {
      controller_->DismissAppList();
    }
    return;
  }
  auto it = entries_by_id_.find(id);
  if (it != entries_by_id_.end()) {
    LaunchDesktopApp(it->second);
  }
  if (controller_) {
    controller_->DismissAppList();
  }
}

std::string NormalizeWindowAppId(std::string_view raw_app_id) {
  std::string lower = base::ToLowerASCII(
      base::TrimWhitespaceASCII(raw_app_id, base::TRIM_ALL));
  if (lower.starts_with("window:")) {
    lower.erase(0, 7);
  }
  constexpr std::string_view kGuestOsPrefix = "org.chromium.guest_os.";
  constexpr std::string_view kTerminaPrefix = "org.chromium.termina.";
  if (lower.starts_with(kGuestOsPrefix)) {
    lower.erase(0, kGuestOsPrefix.size());
    size_t vm_dot = lower.find('.');
    if (vm_dot != std::string::npos) {
      lower.erase(0, vm_dot + 1);
    }
  } else if (lower.starts_with(kTerminaPrefix)) {
    lower.erase(0, kTerminaPrefix.size());
  }
  constexpr std::array<std::string_view, 6> kKindPrefixes = {
      "wayland.", "wmclass.", "xprop.", "desktop_id.", "xid.", "cros.",
  };
  for (std::string_view kind : kKindPrefixes) {
    if (lower.starts_with(kind)) {
      lower.erase(0, kind.size());
      break;
    }
  }
  if (lower.ends_with(".desktop") && lower.size() > 8) {
    lower.resize(lower.size() - 8);
  }
  return lower;
}

std::string AmeliaAppListClient::FindDesktopIdForWindow(
    const std::string& app_id,
    const std::string& title) const {
  if (!app_id.empty()) {
    if (entries_by_id_.count(app_id)) {
      return app_id;
    }
    if (entries_by_id_.count(app_id + ".desktop")) {
      return app_id + ".desktop";
    }
    const std::string lower_app = base::ToLowerASCII(app_id);
    const std::string normalized = NormalizeWindowAppId(app_id);
    std::string tail_stem = normalized;
    if (size_t last_dot = normalized.rfind('.');
        last_dot != std::string::npos && last_dot + 1 < normalized.size()) {
      tail_stem = normalized.substr(last_dot + 1);
    }

    auto matches_id_token = [&](const std::string& candidate) -> bool {
      if (candidate.empty()) {
        return false;
      }
      return candidate == lower_app || candidate == normalized ||
             candidate == tail_stem;
    };

    for (const DesktopAppEntry& e : ordered_entries_) {
      std::string lower_id = base::ToLowerASCII(e.desktop_id);
      std::string id_stem = base::EndsWith(lower_id, ".desktop")
                                ? lower_id.substr(0, lower_id.size() - 8)
                                : lower_id;
      if (lower_id == lower_app || matches_id_token(id_stem)) {
        return e.desktop_id;
      }
      if (!e.startup_wm_class.empty() &&
          matches_id_token(base::ToLowerASCII(e.startup_wm_class))) {
        return e.desktop_id;
      }
    }
    for (const DesktopAppEntry& e : ordered_entries_) {
      std::vector<std::string> argv = ParseExecCommand(e.exec, e.desktop_id);
      if (!argv.empty()) {
        std::string bin =
            base::ToLowerASCII(base::FilePath(argv[0]).BaseName().value());
        if (matches_id_token(bin)) {
          return e.desktop_id;
        }
      }
      if (matches_id_token(base::ToLowerASCII(e.name))) {
        return e.desktop_id;
      }
    }
    const std::string sub_needle =
        tail_stem.size() >= 4 ? tail_stem : normalized;
    if (sub_needle.size() >= 4 && !sub_needle.starts_with("0x")) {
      for (const DesktopAppEntry& e : ordered_entries_) {
        std::vector<std::string> argv = ParseExecCommand(e.exec, e.desktop_id);
        if (!argv.empty()) {
          std::string bin =
              base::ToLowerASCII(base::FilePath(argv[0]).BaseName().value());
          if (bin.find(sub_needle) != std::string::npos) {
            return e.desktop_id;
          }
        }
        std::string lower_id = base::ToLowerASCII(e.desktop_id);
        if (lower_id.find(sub_needle) != std::string::npos) {
          return e.desktop_id;
        }
      }
    }
  }
  if (!title.empty()) {
    const std::string lower_title = base::ToLowerASCII(title);
    for (const DesktopAppEntry& e : ordered_entries_) {
      if (!e.name.empty() && base::ToLowerASCII(e.name) == lower_title) {
        return e.desktop_id;
      }
    }
    std::string best_id;
    size_t best_len = 0;
    for (const DesktopAppEntry& e : ordered_entries_) {
      const std::string name_lower = base::ToLowerASCII(e.name);
      if (name_lower.size() < 3 || name_lower.size() <= best_len) {
        continue;
      }
      const bool prefix_match =
          lower_title.starts_with(name_lower + " ") ||
          lower_title.starts_with(name_lower + "-") ||
          lower_title.starts_with(name_lower + ":");
      const bool suffix_match =
          lower_title.ends_with(" - " + name_lower) ||
          lower_title.ends_with(" \xe2\x80\x94 " + name_lower);
      if (prefix_match || suffix_match) {
        best_id = e.desktop_id;
        best_len = name_lower.size();
      }
    }
    if (!best_id.empty()) {
      return best_id;
    }
  }
  return {};
}

gfx::ImageSkia AmeliaAppListClient::LoadFallbackIconForAppId(
    const std::string& raw_app_id) const {
  if (raw_app_id.empty()) {
    return gfx::ImageSkia();
  }
  const std::vector<base::FilePath> dirs =
      icon_search_dirs_.empty() ? GetXdgIconSearchDirs() : icon_search_dirs_;
  const std::string normalized = NormalizeWindowAppId(raw_app_id);
  std::vector<std::string> candidates;
  if (!normalized.empty()) {
    candidates.push_back(normalized);
    if (size_t dot = normalized.rfind('.');
        dot != std::string::npos && dot + 1 < normalized.size()) {
      candidates.push_back(normalized.substr(dot + 1));
    }
  }
  for (const std::string& name : candidates) {
    base::FilePath path = ResolveDesktopIconPath(name, dirs);
    if (path.empty()) {
      continue;
    }
    SkBitmap gdk_bmp = DecodeImageViaGdkPixbuf(path, 96, 0);
    if (!gdk_bmp.drawsNothing()) {
      return gfx::CreateStandardAppIconImage(
          gfx::ImageSkia::CreateFrom1xBitmap(gdk_bmp));
    }
    if (base::EndsWith(path.value(), ".png",
                       base::CompareCase::INSENSITIVE_ASCII)) {
      if (std::optional<std::vector<uint8_t>> bytes =
              base::ReadFileToBytes(path)) {
        SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
        if (!bmp.drawsNothing()) {
          return gfx::CreateStandardAppIconImage(
              gfx::ImageSkia::CreateFrom1xBitmap(bmp));
        }
      }
    }
  }
  return gfx::ImageSkia();
}

const DesktopAppEntry* AmeliaAppListClient::FindEntryById(
    const std::string& id) const {
  auto it = entries_by_id_.find(id);
  return it != entries_by_id_.end() ? &it->second : nullptr;
}

gfx::ImageSkia AmeliaAppListClient::GetIconById(const std::string& id) const {
  auto it = icons_by_id_.find(id);
  return it != icons_by_id_.end() ? it->second : gfx::ImageSkia();
}

void AmeliaAppListClient::OnAppListControllerDestroyed() {
  controller_ = nullptr;
}

std::vector<ash::AppListSearchControlCategory>
AmeliaAppListClient::GetToggleableCategories() const {
  return {};
}

void AmeliaAppListClient::StartZeroStateSearch(base::OnceClosure on_done,
                                               base::TimeDelta timeout) {
  if (on_done) {
    std::move(on_done).Run();
  }
}

void AmeliaAppListClient::StartSearch(const std::u16string& trimmed_query) {
  if (trimmed_query.empty()) {
    search_model_.DeleteAllResults();
    return;
  }

  const std::u16string query_lower = base::i18n::ToLower(trimmed_query);
  struct Match {
    raw_ptr<const DesktopAppEntry> entry;
    double score;
  };
  std::vector<Match> matches;

  for (const DesktopAppEntry& entry : ordered_entries_) {
    const std::u16string name_lower =
        base::i18n::ToLower(base::UTF8ToUTF16(entry.name));
    double score = 0.0;
    if (name_lower == query_lower) {
      score = 1.0;
    } else if (base::StartsWith(name_lower, query_lower,
                                base::CompareCase::SENSITIVE)) {
      score = 0.85;
    } else if (name_lower.find(query_lower) != std::u16string::npos) {
      score = 0.65;
    } else {
      const std::u16string meta_lower = base::i18n::ToLower(base::UTF8ToUTF16(
          entry.generic_name + " " + entry.comment + " " + entry.desktop_id));
      if (meta_lower.find(query_lower) != std::u16string::npos) {
        score = 0.45;
      }
    }
    if (score > 0.0) {
      matches.push_back({&entry, score});
    }
  }

  std::stable_sort(matches.begin(), matches.end(),
                   [](const Match& a, const Match& b) {
                     if (a.score != b.score) {
                       return a.score > b.score;
                     }
                     return base::ToLowerASCII(a.entry->name) <
                            base::ToLowerASCII(b.entry->name);
                   });
  if (matches.size() > kMaxSearchResults) {
    matches.resize(kMaxSearchResults);
  }

  std::vector<std::unique_ptr<ash::SearchResult>> results;
  results.reserve(matches.size());
  for (const Match& match : matches) {
    auto icon_it = icons_by_id_.find(match.entry->desktop_id);
    gfx::ImageSkia icon =
        icon_it != icons_by_id_.end() ? icon_it->second : gfx::ImageSkia();
    results.push_back(
        std::make_unique<AmeliaSearchResult>(*match.entry, icon, match.score));
  }

  LoadStoreIndexIfNeeded();
  size_t store_matches = 0;
  for (const StoreIndexEntry& app : store_index_) {
    if (store_matches >= 5 || results.size() >= kMaxSearchResults) {
      break;
    }
    if (entries_by_id_.contains(app.id + ".desktop")) {
      continue;
    }
    const std::u16string name_lower =
        base::i18n::ToLower(base::UTF8ToUTF16(app.name));
    if (name_lower.find(query_lower) != std::u16string::npos) {
      results.push_back(std::make_unique<AmeliaStoreSearchResult>(
          app.id, app.name, app.summary, 0.35));
      ++store_matches;
    }
  }

  search_model_.PublishResults(std::move(results),
                               {ash::AppListSearchResultCategory::kApps});
}

void AmeliaAppListClient::OpenSearchResult(
    int profile_id,
    const std::string& result_id,
    int event_flags,
    ash::AppListLaunchedFrom launched_from,
    ash::AppListLaunchType launch_type,
    int suggestion_index,
    bool launch_as_default) {
  constexpr std::string_view kStorePrefix = "store:";
  if (base::StartsWith(result_id, kStorePrefix, base::CompareCase::SENSITIVE)) {
    OpenInStore(result_id.substr(kStorePrefix.size()));
    return;
  }
  LaunchById(result_id);
}

void AmeliaAppListClient::InvokeSearchResultAction(
    const std::string& result_id,
    ash::SearchResultActionType action) {}

void AmeliaAppListClient::OnAppListVisibilityWillChange(bool visible) {}

void AmeliaAppListClient::OnAppListVisibilityChanged(bool visible) {}

void AmeliaAppListClient::ActivateItem(int profile_id,
                                       const std::string& id,
                                       int event_flags,
                                       ash::AppListLaunchedFrom launched_from,
                                       bool is_above_the_fold) {
  LaunchById(id);
}

void AmeliaAppListClient::GetContextMenuModel(
    int profile_id,
    const std::string& id,
    ash::AppListItemContext item_context,
    GetContextMenuModelCallback callback) {
  if (!entries_by_id_.contains(id)) {
    std::move(callback).Run(nullptr);
    return;
  }
  std::move(callback).Run(
      std::make_unique<AmeliaAppContextMenuModel>(this, id));
}

void AmeliaAppListClient::OnQuickSettingsChanged(
    const std::string& setting_name,
    const std::map<std::string, int>& values) {}

void AmeliaAppListClient::OnSearchResultVisibilityChanged(
    const std::string& id,
    bool visibility) {}

ash::AppListNotifier* AmeliaAppListClient::GetNotifier() {
  return nullptr;
}

void AmeliaAppListClient::LoadIcon(int profile_id, const std::string& app_id) {
  ash::AppListItem* item = model_.FindItem(app_id);
  auto it = icons_by_id_.find(app_id);
  if (item && it != icons_by_id_.end()) {
    item->SetDefaultIconAndColor(it->second, ash::IconColor(),
                                 /*is_placeholder_icon=*/false);
  }
}

ash::AppListSortOrder AmeliaAppListClient::GetPermanentSortingOrder() const {
  return ash::AppListSortOrder::kNameAlphabetical;
}

void AmeliaAppListClient::RecordAppsDefaultVisibility(
    const std::vector<std::string>& apps_above_the_fold,
    const std::vector<std::string>& apps_below_the_fold) {}

bool AmeliaAppListClient::HasReordered() {
  return false;
}

gfx::Image AmeliaAppListClient::GetGeminiIcon() {
  return gfx::Image();
}

void AmeliaAppListClient::RequestPositionUpdate(
    std::string id,
    const syncer::StringOrdinal& new_position,
    ash::RequestPositionUpdateReason reason) {
  if (ash::AppListItem* item = model_.FindItem(id)) {
    model_.SetItemPosition(item, new_position);
  }
}

void AmeliaAppListClient::RequestMoveItemToFolder(
    std::string id,
    const std::string& folder_id) {
  if (ash::AppListItem* item = model_.FindItem(id)) {
    model_.MoveItemToFolder(item, folder_id);
  }
}

void AmeliaAppListClient::RequestMoveItemToRoot(
    std::string id,
    syncer::StringOrdinal target_position) {
  if (ash::AppListItem* item = model_.FindItem(id)) {
    model_.MoveItemToFolder(item, std::string());
    if (target_position.IsValid()) {
      model_.SetItemPosition(item, target_position);
    }
  }
}

std::string AmeliaAppListClient::RequestFolderCreation(
    std::string merge_target_id,
    std::string item_to_merge_id) {
  std::string folder_id =
      "amelia-folder-" + base::NumberToString(next_folder_id_++);
  if (ash::AppListItem* target = model_.FindItem(merge_target_id)) {
    model_.MoveItemToFolder(target, folder_id);
  }
  if (ash::AppListItem* source = model_.FindItem(item_to_merge_id)) {
    model_.MoveItemToFolder(source, folder_id);
  }
  return folder_id;
}

void AmeliaAppListClient::RequestFolderRename(std::string folder_id,
                                              const std::string& new_name) {
  if (ash::AppListItem* folder = model_.FindItem(folder_id)) {
    model_.SetItemName(folder, new_name);
  }
}

void AmeliaAppListClient::RequestAppListSort(ash::AppListSortOrder order) {
  ash::AppListItemList* list = model_.top_level_item_list();
  std::vector<ash::AppListItem*> items;
  items.reserve(list->item_count());
  for (size_t i = 0; i < list->item_count(); ++i) {
    items.push_back(list->item_at(i));
  }
  const bool reverse = (order == ash::AppListSortOrder::kNameReverseAlphabetical);
  std::sort(items.begin(), items.end(),
            [reverse](const ash::AppListItem* a, const ash::AppListItem* b) {
              const std::string al = base::ToLowerASCII(a->name());
              const std::string bl = base::ToLowerASCII(b->name());
              return reverse ? (al > bl) : (al < bl);
            });
  syncer::StringOrdinal pos = syncer::StringOrdinal::CreateInitialOrdinal();
  for (ash::AppListItem* item : items) {
    model_.SetItemPosition(item, pos);
    pos = pos.CreateAfter();
  }
}

void AmeliaAppListClient::RequestAppListSortRevert() {}
void AmeliaAppListClient::RequestCommitTemporarySortOrder() {}

}  // namespace ash::amelia
