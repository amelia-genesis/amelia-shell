// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_app_list_client.h"

#if defined(AMELIA_USE_GDK_PIXBUF)
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ash/app_list/app_list_controller_impl.h"
#include "ash/app_list/app_list_model_provider.h"
#include "ash/app_list/model/app_list_item.h"
#include "ash/app_list/model/app_list_item_list.h"
#include "ash/app_list/model/search/search_result.h"
#include "ash/public/cpp/app_menu_constants.h"
#include "ash/public/cpp/shelf_model.h"
#include "base/files/file_util.h"
#include "base/i18n/case_conversion.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "cc/paint/paint_flags.h"
#include "components/sync/model/string_ordinal.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "ui/base/models/image_model.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/font.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image.h"
#include "ui/menus/simple_menu_model.h"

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
                     /*is_opaque=*/false);
  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setColor(bg);
  canvas.DrawRoundRect(gfx::Rect(2, 2, 44, 44), 12, flags);
  canvas.DrawStringRectWithFlags(
      initial,
      gfx::FontList({"Roboto"}, gfx::Font::NORMAL, 20,
                    gfx::Font::Weight::MEDIUM),
      SK_ColorWHITE, gfx::Rect(0, 0, kAppIconDimension, kAppIconDimension),
      gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_SUBPIXEL_RENDERING);
  return gfx::ImageSkia::CreateFrom1xBitmap(canvas.GetBitmap());
}

#if defined(AMELIA_USE_GDK_PIXBUF)
SkBitmap DecodeIconViaGdkPixbuf(const base::FilePath& icon_path,
                                int target_size) {
  GError* error = nullptr;
  GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file_at_scale(
      icon_path.value().c_str(), target_size, target_size, TRUE, &error);
  if (error) {
    g_error_free(error);
  }
  if (!pixbuf) {
    return SkBitmap();
  }
  if (!gdk_pixbuf_get_has_alpha(pixbuf)) {
    GdkPixbuf* with_alpha = gdk_pixbuf_add_alpha(pixbuf, FALSE, 0, 0, 0);
    g_object_unref(pixbuf);
    pixbuf = with_alpha;
  }
  SkBitmap bmp;
  if (pixbuf) {
    const int w = gdk_pixbuf_get_width(pixbuf);
    const int h = gdk_pixbuf_get_height(pixbuf);
    const int rowstride = gdk_pixbuf_get_rowstride(pixbuf);
    const guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);
    if (w > 0 && h > 0 && pixels) {
      SkImageInfo src_info =
          SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
      SkPixmap src_pixmap(src_info, pixels, rowstride);
      bmp.allocN32Pixels(w, h);
      if (src_pixmap.readPixels(bmp.pixmap())) {
        bmp.setImmutable();
      } else {
        bmp.reset();
      }
    }
    g_object_unref(pixbuf);
  }
  return bmp;
}
#endif

gfx::ImageSkia LoadOrCreateAppIcon(
    const DesktopAppEntry& entry,
    const std::vector<base::FilePath>& search_dirs) {
  base::FilePath icon_path = ResolveDesktopIconPath(entry.icon, search_dirs);
  if (!icon_path.empty()) {
#if defined(AMELIA_USE_GDK_PIXBUF)
    SkBitmap gdk_bmp = DecodeIconViaGdkPixbuf(icon_path, 64);
    if (!gdk_bmp.drawsNothing()) {
      return gfx::ImageSkia::CreateFrom1xBitmap(gdk_bmp);
    }
#endif
    if (base::EndsWith(icon_path.value(), ".png",
                       base::CompareCase::INSENSITIVE_ASCII)) {
      if (std::optional<std::vector<uint8_t>> bytes =
              base::ReadFileToBytes(icon_path)) {
        SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
        if (!bmp.drawsNothing()) {
          return gfx::ImageSkia::CreateFrom1xBitmap(bmp);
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
  AmeliaSearchResult(AmeliaAppListClient* client,
                     const DesktopAppEntry& entry,
                     const gfx::ImageSkia& icon,
                     double score)
      : client_(client) {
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

  void Open(int event_flags) override {
    if (client_) {
      client_->LaunchById(id());
    }
  }

 private:
  raw_ptr<AmeliaAppListClient> client_;
};

}  // namespace

AmeliaAppListClient::AmeliaAppListClient() = default;
AmeliaAppListClient::~AmeliaAppListClient() = default;

void AmeliaAppListClient::Initialize(ash::AppListControllerImpl* controller) {
  controller_ = controller;
  ordered_entries_ = LoadDesktopAppEntries();
  const std::vector<base::FilePath> icon_dirs = GetXdgIconSearchDirs();

  syncer::StringOrdinal pos = syncer::StringOrdinal::CreateInitialOrdinal();
  for (const DesktopAppEntry& entry : ordered_entries_) {
    entries_by_id_.emplace(entry.desktop_id, entry);
    gfx::ImageSkia icon = LoadOrCreateAppIcon(entry, icon_dirs);
    icons_by_id_.emplace(entry.desktop_id, icon);

    auto item = std::make_unique<ash::AppListItem>(entry.desktop_id);
    item->SetDefaultIconAndColor(icon, ash::IconColor(),
                                 /*is_placeholder_icon=*/false);
    ash::AppListItem* added = model_.AddItem(std::move(item));
    model_.SetItemPosition(added, pos);
    model_.SetItemName(added, entry.name);
    pos = pos.CreateAfter();
  }

  if (controller_) {
    controller_->SetActiveModel(
        /*profile_id=*/0, &model_, &search_model_,
        ash::AppListModelProvider::Get()->quick_app_access_model());
  }
}

void AmeliaAppListClient::LaunchById(const std::string& id) {
  auto it = entries_by_id_.find(id);
  if (it != entries_by_id_.end()) {
    LaunchDesktopApp(it->second);
  }
  if (controller_) {
    controller_->DismissAppList();
  }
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
    results.push_back(std::make_unique<AmeliaSearchResult>(
        this, *match.entry, icon, match.score));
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
