// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_APP_LIST_CLIENT_H_
#define ASH_AMELIA_SHELL_AMELIA_APP_LIST_CLIENT_H_

#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/app_list/model/app_list_model.h"
#include "ash/app_list/model/search/search_model.h"
#include "ash/public/cpp/app_list/app_list_client.h"
#include "ash/public/cpp/app_list/app_list_model_delegate.h"
#include "ash/public/cpp/app_list/app_list_types.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "ui/gfx/image/image_skia.h"

namespace ash {
class AppListControllerImpl;
}

namespace ash::amelia {

class AmeliaAppListClient final : public ash::AppListClient,
                                  public ash::AppListModelDelegate {
 public:
  AmeliaAppListClient();
  AmeliaAppListClient(const AmeliaAppListClient&) = delete;
  AmeliaAppListClient& operator=(const AmeliaAppListClient&) = delete;
  ~AmeliaAppListClient() override;

  // Scans desktop applications and binds active models to |controller|.
  void Initialize(ash::AppListControllerImpl* controller);
  void LaunchById(const std::string& id);

  const DesktopAppEntry* FindEntryById(const std::string& id) const;
  const std::vector<DesktopAppEntry>& entries() const {
    return ordered_entries_;
  }
  gfx::ImageSkia GetIconById(const std::string& id) const;

  // ash::AppListClient:
  void OnAppListControllerDestroyed() override;
  std::vector<ash::AppListSearchControlCategory> GetToggleableCategories()
      const override;
  void StartZeroStateSearch(base::OnceClosure on_done,
                            base::TimeDelta timeout) override;
  void StartSearch(const std::u16string& trimmed_query) override;
  void OpenSearchResult(int profile_id,
                        const std::string& result_id,
                        int event_flags,
                        ash::AppListLaunchedFrom launched_from,
                        ash::AppListLaunchType launch_type,
                        int suggestion_index,
                        bool launch_as_default) override;
  void InvokeSearchResultAction(const std::string& result_id,
                                ash::SearchResultActionType action) override;
  void OnAppListVisibilityWillChange(bool visible) override;
  void OnAppListVisibilityChanged(bool visible) override;
  void ActivateItem(int profile_id,
                    const std::string& id,
                    int event_flags,
                    ash::AppListLaunchedFrom launched_from,
                    bool is_above_the_fold) override;
  void GetContextMenuModel(int profile_id,
                           const std::string& id,
                           ash::AppListItemContext item_context,
                           GetContextMenuModelCallback callback) override;
  void OnQuickSettingsChanged(
      const std::string& setting_name,
      const std::map<std::string, int>& values) override;
  void OnSearchResultVisibilityChanged(const std::string& id,
                                       bool visibility) override;
  ash::AppListNotifier* GetNotifier() override;
  void LoadIcon(int profile_id, const std::string& app_id) override;
  ash::AppListSortOrder GetPermanentSortingOrder() const override;
  void RecordAppsDefaultVisibility(
      const std::vector<std::string>& apps_above_the_fold,
      const std::vector<std::string>& apps_below_the_fold) override;
  bool HasReordered() override;
  gfx::Image GetGeminiIcon() override;

  // ash::AppListModelDelegate:
  void RequestPositionUpdate(std::string id,
                             const syncer::StringOrdinal& new_position,
                             ash::RequestPositionUpdateReason reason) override;
  void RequestMoveItemToFolder(std::string id,
                               const std::string& folder_id) override;
  void RequestMoveItemToRoot(std::string id,
                             syncer::StringOrdinal target_position) override;
  std::string RequestFolderCreation(std::string merge_target_id,
                                    std::string item_to_merge_id) override;
  void RequestFolderRename(std::string folder_id,
                           const std::string& new_name) override;
  void RequestAppListSort(ash::AppListSortOrder order) override;
  void RequestAppListSortRevert() override;
  void RequestCommitTemporarySortOrder() override;

 private:
  raw_ptr<ash::AppListControllerImpl> controller_ = nullptr;
  ash::AppListModel model_{this};
  ash::SearchModel search_model_;
  std::vector<DesktopAppEntry> ordered_entries_;
  std::unordered_map<std::string, DesktopAppEntry> entries_by_id_;
  std::unordered_map<std::string, gfx::ImageSkia> icons_by_id_;
  int next_folder_id_ = 1;
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_APP_LIST_CLIENT_H_
