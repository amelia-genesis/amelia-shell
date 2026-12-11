// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_STORE_STORE_WINDOW_H_
#define ASH_AMELIA_STORE_STORE_WINDOW_H_

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ash/amelia_store/store_client.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash {
class IconButton;
class SystemTextfield;
class TabSlider;
}  // namespace ash

namespace views {
class BoxLayoutView;
class Label;
class ProgressBar;
class ScrollView;
}  // namespace views

namespace ash::amelia_store {

class AmeliaStoreView : public views::WidgetDelegate,
                        public views::View,
                        public views::TextfieldController {
  METADATA_HEADER(AmeliaStoreView, views::View)

 public:
  explicit AmeliaStoreView(std::string initial_app_id = "");
  AmeliaStoreView(const AmeliaStoreView&) = delete;
  AmeliaStoreView& operator=(const AmeliaStoreView&) = delete;
  ~AmeliaStoreView() override;

  void OpenAppById(const std::string& app_id);

  // views::WidgetDelegate:
  views::Widget* GetWidget() override;
  const views::Widget* GetWidget() const override;
  views::View* GetContentsView() override;
  void WindowClosing() override;

  // views::View:
  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override;

  // views::TextfieldController:
  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override;

 private:
  enum class NavSection { kApps, kGames, kUpdates, kInstalled };

  void BuildLayout();
  void RebuildSourceSlider();
  void ReloadCatalog(bool force_refresh);
  void OnCatalogLoaded(StoreCatalogResult result);

  void SelectNavSection(NavSection section);
  void SelectSubTab(const std::string& sub_tab);
  void SelectSource(const std::string& source_id);

  std::vector<const StoreAppEntry*> FilterApps() const;
  void RenderFeed();
  void ShowDetail(const StoreAppEntry& app);
  void CloseDetail();

  void FetchAndBindImage(const std::string& url,
                         views::View* target,
                         const gfx::Size& size);
  void RunAppOperation(bool is_install,
                       const std::string& app_id,
                       views::View* action_btn,
                       views::ProgressBar* prog,
                       views::Label* status);

  std::unique_ptr<views::View> MakeBannerCard(const StoreAppEntry& app);
  std::unique_ptr<views::View> MakeIconCard(const StoreAppEntry& app);
  std::unique_ptr<views::View> MakeAppIcon(const StoreAppEntry& app, int size);

  std::string initial_app_id_;
  std::unique_ptr<StoreRpcClient> client_;
  std::vector<StoreProviderInfo> providers_;
  std::vector<StoreAppEntry> apps_;

  NavSection nav_section_ = NavSection::kApps;
  std::string sub_tab_ = "For you";
  std::string source_filter_ = "all";
  std::string search_query_;
  std::string active_detail_app_id_;
  std::unordered_map<std::string, gfx::ImageSkia> image_cache_;
  base::OneShotTimer search_debounce_timer_;

  raw_ptr<views::BoxLayoutView> rail_box_ = nullptr;
  std::vector<std::pair<NavSection, raw_ptr<ash::IconButton>>> rail_buttons_;
  raw_ptr<views::BoxLayoutView> header_box_ = nullptr;
  raw_ptr<ash::SystemTextfield> search_field_ = nullptr;
  raw_ptr<views::View> source_slider_host_ = nullptr;
  raw_ptr<ash::TabSlider> subtab_slider_ = nullptr;
  raw_ptr<views::ScrollView> feed_scroll_ = nullptr;
  raw_ptr<views::BoxLayoutView> feed_box_ = nullptr;
  raw_ptr<views::View> main_container_ = nullptr;
  raw_ptr<views::View> detail_container_ = nullptr;
  raw_ptr<views::Label> status_label_ = nullptr;

  base::WeakPtrFactory<AmeliaStoreView> weak_factory_{this};
};

}  // namespace ash::amelia_store

#endif  // ASH_AMELIA_STORE_STORE_WINDOW_H_
