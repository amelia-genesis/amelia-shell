// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_store/store_window.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/style/icon_button.h"
#include "ash/style/pill_button.h"
#include "ash/style/rounded_container.h"
#include "ash/style/system_textfield.h"
#include "ash/style/tab_slider.h"
#include "ash/style/tab_slider_button.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/progress_bar.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view_tracker.h"
#include "ui/views/widget/widget.h"

namespace ash::amelia_store {

namespace {

// Paints an MD3 rounded monogram tile when no remote icon is cached yet.
class MonogramAvatarView : public views::View {
  METADATA_HEADER(MonogramAvatarView, views::View)

 public:
  MonogramAvatarView(const std::u16string& name, int size)
      : initial_(name.empty() ? u"A" : base::ToUpperASCII(name.substr(0, 1))),
        size_(size) {
    SetPreferredSize(gfx::Size(size, size));
  }

  void OnPaint(gfx::Canvas* canvas) override {
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setColor(
        GetColorProvider()->GetColor(cros_tokens::kCrosSysPrimaryContainer));
    const float radius = size_ * 0.24f;
    canvas->DrawRoundRect(gfx::RectF(GetLocalBounds()), radius, flags);

    const gfx::FontList& font =
        ash::TypographyProvider::Get()->ResolveTypographyToken(
            ash::TypographyToken::kCrosTitle1);
    const SkColor fg =
        GetColorProvider()->GetColor(cros_tokens::kCrosSysOnPrimaryContainer);
    canvas->DrawStringRectWithFlags(
        initial_, font, fg, GetLocalBounds(),
        gfx::Canvas::TEXT_ALIGN_CENTER | gfx::Canvas::NO_ELLIPSIS);
  }

 private:
  std::u16string initial_;
  int size_;
};

BEGIN_METADATA(MonogramAvatarView)
END_METADATA

// Clickable MD3 card wrapper that calls a closure on click.
class ClickableCard : public views::Button {
  METADATA_HEADER(ClickableCard, views::Button)

 public:
  explicit ClickableCard(PressedCallback callback)
      : views::Button(std::move(callback)) {
    SetLayoutManager(std::make_unique<views::FillLayout>());
    SetFocusBehavior(FocusBehavior::ACCESSIBLE_ONLY);
  }
};

BEGIN_METADATA(ClickableCard)
END_METADATA

std::unique_ptr<views::View> MakeSectionHeader(const std::u16string& title) {
  auto lbl = std::make_unique<views::Label>(title);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosTitle2, *lbl);
  return lbl;
}

void BindScaledImage(views::View* target,
                     const gfx::Size& sz,
                     const gfx::ImageSkia& img) {
  gfx::ImageSkia scaled = gfx::ImageSkiaOperations::CreateResizedImage(
      img, skia::ImageOperations::RESIZE_GOOD, sz);
  target->RemoveAllChildViews();
  auto iv = std::make_unique<views::ImageView>();
  iv->SetImage(ui::ImageModel::FromImageSkia(scaled));
  iv->SetImageSize(sz);
  target->AddChildView(std::move(iv));
}

}  // namespace

AmeliaStoreView::AmeliaStoreView(std::string initial_app_id)
    : initial_app_id_(std::move(initial_app_id)),
      client_(std::make_unique<StoreRpcClient>()) {
  SetTitle(u"Amelia Store");
  SetCanResize(true);
  SetCanMaximize(true);
  SetCanMinimize(true);
  SetHasWindowSizeControls(true);
  SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));
  BuildLayout();
  ReloadCatalog(/*force_refresh=*/false);
}

AmeliaStoreView::~AmeliaStoreView() = default;

void AmeliaStoreView::OpenAppById(const std::string& app_id) {
  if (app_id.empty()) {
    return;
  }
  if (app_id == "updates") {
    SelectNavSection(NavSection::kUpdates);
    return;
  }
  initial_app_id_ = app_id;
  for (const StoreAppEntry& app : apps_) {
    if (app.app_id == app_id) {
      ShowDetail(app);
      return;
    }
  }
  ReloadCatalog(false);
}

views::Widget* AmeliaStoreView::GetWidget() {
  return views::View::GetWidget();
}

const views::Widget* AmeliaStoreView::GetWidget() const {
  return views::View::GetWidget();
}

views::View* AmeliaStoreView::GetContentsView() {
  return this;
}

gfx::Size AmeliaStoreView::CalculatePreferredSize(
    const views::SizeBounds& available_size) const {
  return gfx::Size(1160, 740);
}

void AmeliaStoreView::WindowClosing() {
  if (GetWidget() && GetWidget()->GetNativeWindow()) {
    // Let RunLoop quit when the standalone window closes.
  }
}

void AmeliaStoreView::ContentsChanged(views::Textfield* sender,
                                      const std::u16string& new_contents) {
  if (sender == search_field_) {
    search_query_ = base::ToLowerASCII(base::UTF16ToUTF8(new_contents));
    search_debounce_timer_.Start(
        FROM_HERE, base::Milliseconds(150),
        base::BindOnce(&AmeliaStoreView::RenderFeed,
                       weak_factory_.GetWeakPtr()));
  }
}

void AmeliaStoreView::BuildLayout() {
  SetLayoutManager(std::make_unique<views::FillLayout>());

  auto* root_stack = AddChildView(std::make_unique<views::View>());
  root_stack->SetLayoutManager(std::make_unique<views::FillLayout>());

  // Main Play Store Tablet view
  auto* main_row =
      root_stack->AddChildView(std::make_unique<views::BoxLayoutView>());
  main_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  main_container_ = main_row;

  // 1. Left ChromeOS MD3 Navigation Rail (84dp)
  rail_box_ = main_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  rail_box_->SetOrientation(views::BoxLayout::Orientation::kVertical);
  rail_box_->SetBetweenChildSpacing(8);
  rail_box_->SetInsideBorderInsets(gfx::Insets::VH(16, 10));
  rail_box_->SetPreferredSize(gfx::Size(88, 0));
  rail_box_->SetBackground(
      views::CreateSolidBackground(cros_tokens::kCrosSysAppBaseShaded));

  auto add_rail_btn = [&](NavSection sec, const gfx::VectorIcon& icon,
                          const std::u16string& label) {
    auto* btn = rail_box_->AddChildView(std::make_unique<ash::IconButton>(
        base::BindRepeating(&AmeliaStoreView::SelectNavSection,
                            base::Unretained(this), sec),
        ash::IconButton::Type::kLarge, &icon, label, /*is_togglable=*/true,
        /*has_border=*/false));
    btn->SetTooltipText(label);
    btn->SetToggled(sec == nav_section_);
    rail_buttons_.emplace_back(sec, btn);
    auto* cap = rail_box_->AddChildView(std::make_unique<views::Label>(label));
    cap->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *cap);
  };

  add_rail_btn(NavSection::kApps, ash::kKsAllAppsIcon, u"Apps");
  add_rail_btn(NavSection::kGames, ash::kGdGameControlsIcon, u"Games");
  add_rail_btn(NavSection::kUpdates, ash::kBrightnessUpRefreshIcon, u"Updates");
  add_rail_btn(NavSection::kInstalled, ash::kHoldingSpaceDownloadIcon,
               u"Installed");

  // 2. Right Content Column
  auto* right =
      main_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  right->SetOrientation(views::BoxLayout::Orientation::kVertical);
  main_row->SetFlexForView(right, 1);

  // Top Bar: Search Pill + Dynamic Source TabSlider + Refresh
  header_box_ = right->AddChildView(std::make_unique<views::BoxLayoutView>());
  header_box_->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  header_box_->SetBetweenChildSpacing(12);
  header_box_->SetInsideBorderInsets(gfx::Insets::TLBR(14, 20, 8, 20));
  header_box_->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);

  search_field_ = header_box_->AddChildView(
      std::make_unique<ash::SystemTextfield>(ash::SystemTextfield::Type::kMedium));
  search_field_->SetPlaceholderText(u"Search apps & games");
  search_field_->SetBackgroundMode(
      ash::SystemTextfield::BackgroundMode::kAlways);
  search_field_->SetPreferredSize(gfx::Size(340, 40));
  search_field_->set_controller(this);

  auto* spacer = header_box_->AddChildView(std::make_unique<views::View>());
  header_box_->SetFlexForView(spacer, 1);

  source_slider_host_ =
      header_box_->AddChildView(std::make_unique<views::View>());
  source_slider_host_->SetLayoutManager(std::make_unique<views::FillLayout>());

  auto* refresh_btn = header_box_->AddChildView(
      std::make_unique<ash::IconButton>(
          base::BindRepeating(&AmeliaStoreView::ReloadCatalog,
                              base::Unretained(this), true),
          ash::IconButton::Type::kMedium, &ash::kBrightnessUpRefreshIcon,
          u"Refresh catalog", /*is_togglable=*/false, /*has_border=*/false));
  refresh_btn->SetTooltipText(u"Refresh catalog");

  // Sub-tabs (For you / Popular / Productivity / Media / Developer)
  auto* sub_wrap =
      right->AddChildView(std::make_unique<views::BoxLayoutView>());
  sub_wrap->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  sub_wrap->SetInsideBorderInsets(gfx::Insets::TLBR(2, 20, 10, 20));

  constexpr const char* kTabs[] = {"For you", "Popular", "Productivity",
                                   "Media", "Developer"};
  subtab_slider_ = sub_wrap->AddChildView(
      std::make_unique<ash::TabSlider>(std::size(kTabs)));
  for (size_t i = 0; i < std::size(kTabs); ++i) {
    std::string tab_name = kTabs[i];
    auto* b = subtab_slider_->AddButton(
        std::make_unique<ash::LabelSliderButton>(
            base::BindRepeating(&AmeliaStoreView::SelectSubTab,
                                base::Unretained(this), tab_name),
            base::UTF8ToUTF16(tab_name)));
    if (i == 0) {
      b->SetSelected(true);
    }
  }

  status_label_ = right->AddChildView(
      std::make_unique<views::Label>(u"Loading multi-distro catalog…"));
  status_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  status_label_->SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(4, 20)));
  status_label_->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosBody2, *status_label_);

  feed_scroll_ = right->AddChildView(std::make_unique<views::ScrollView>(
      views::ScrollView::ScrollWithLayers::kEnabled));
  feed_scroll_->SetHorizontalScrollBarMode(
      views::ScrollView::ScrollBarMode::kDisabled);
  right->SetFlexForView(feed_scroll_, 1);

  auto feed_contents = std::make_unique<views::BoxLayoutView>();
  feed_contents->SetOrientation(views::BoxLayout::Orientation::kVertical);
  feed_contents->SetBetweenChildSpacing(20);
  feed_contents->SetInsideBorderInsets(gfx::Insets::TLBR(8, 20, 28, 20));
  feed_box_ = feed_scroll_->SetContents(std::move(feed_contents));

  // Detail overlay container (hidden until an app card is clicked)
  detail_container_ = root_stack->AddChildView(std::make_unique<views::View>());
  detail_container_->SetLayoutManager(std::make_unique<views::FillLayout>());
  detail_container_->SetVisible(false);
}

void AmeliaStoreView::RebuildSourceSlider() {
  source_slider_host_->RemoveAllChildViews();
  size_t count = 1 + providers_.size();
  auto* slider = source_slider_host_->AddChildView(
      std::make_unique<ash::TabSlider>(count));

  auto* all_btn = slider->AddButton(std::make_unique<ash::LabelSliderButton>(
      base::BindRepeating(&AmeliaStoreView::SelectSource,
                          base::Unretained(this), std::string("all")),
      u"All"));
  if (source_filter_ == "all") {
    all_btn->SetSelected(true);
  }
  for (const auto& p : providers_) {
    auto* btn = slider->AddButton(std::make_unique<ash::LabelSliderButton>(
        base::BindRepeating(&AmeliaStoreView::SelectSource,
                            base::Unretained(this), p.id),
        base::UTF8ToUTF16(p.display_name)));
    if (source_filter_ == p.id) {
      btn->SetSelected(true);
    }
  }
}

void AmeliaStoreView::ReloadCatalog(bool force_refresh) {
  status_label_->SetText(u"Syncing active package providers…");
  status_label_->SetVisible(true);
  client_->LoadCatalog(
      force_refresh,
      base::BindOnce(&AmeliaStoreView::OnCatalogLoaded,
                     weak_factory_.GetWeakPtr()));
}

void AmeliaStoreView::OnCatalogLoaded(StoreCatalogResult result) {
  if (!result.ok) {
    status_label_->SetText(base::UTF8ToUTF16(
        result.error.empty() ? "Failed to load catalog." : result.error));
    status_label_->SetVisible(true);
    return;
  }
  providers_ = std::move(result.providers);
  apps_ = std::move(result.apps);
  RebuildSourceSlider();
  status_label_->SetVisible(false);

  if (!initial_app_id_.empty()) {
    std::string target = std::move(initial_app_id_);
    initial_app_id_.clear();
    if (target == "updates") {
      SelectNavSection(NavSection::kUpdates);
      return;
    }
    RenderFeed();
    for (const auto& a : apps_) {
      if (a.app_id == target) {
        ShowDetail(a);
        break;
      }
    }
  } else {
    RenderFeed();
    if (detail_container_->GetVisible() && !active_detail_app_id_.empty()) {
      bool found = false;
      for (const auto& a : apps_) {
        if (a.app_id == active_detail_app_id_) {
          ShowDetail(a);
          found = true;
          break;
        }
      }
      if (!found) {
        CloseDetail();
      }
    }
  }
}

void AmeliaStoreView::SelectNavSection(NavSection section) {
  nav_section_ = section;
  for (const auto& [sec, btn] : rail_buttons_) {
    btn->SetToggled(sec == section);
  }
  CloseDetail();
  RenderFeed();
}

void AmeliaStoreView::SelectSubTab(const std::string& sub_tab) {
  sub_tab_ = sub_tab;
  RenderFeed();
}

void AmeliaStoreView::SelectSource(const std::string& source_id) {
  source_filter_ = source_id;
  RenderFeed();
}

std::vector<const StoreAppEntry*> AmeliaStoreView::FilterApps() const {
  std::vector<const StoreAppEntry*> out;
  for (const auto& a : apps_) {
    if (source_filter_ != "all" && a.source != source_filter_) {
      continue;
    }
    if (nav_section_ == NavSection::kGames && !a.IsGame()) {
      continue;
    }
    if (nav_section_ == NavSection::kInstalled && !a.installed) {
      continue;
    }
    if (nav_section_ == NavSection::kUpdates && !a.update_available) {
      continue;
    }
    if (!search_query_.empty()) {
      std::string name_l = base::ToLowerASCII(a.name);
      std::string sum_l = base::ToLowerASCII(a.summary);
      std::string id_l = base::ToLowerASCII(a.app_id);
      if (name_l.find(search_query_) == std::string::npos &&
          sum_l.find(search_query_) == std::string::npos &&
          id_l.find(search_query_) == std::string::npos) {
        continue;
      }
    } else if ((nav_section_ == NavSection::kApps ||
                nav_section_ == NavSection::kGames) &&
               sub_tab_ != "For you" && sub_tab_ != "Popular") {
      auto has_cat = [&](std::initializer_list<const char*> wanted) {
        for (const auto& c : a.categories) {
          for (const char* w : wanted) {
            if (c == w) {
              return true;
            }
          }
        }
        return false;
      };
      if (sub_tab_ == "Productivity" &&
          !has_cat({"Office", "Utility", "TextEditor"})) {
        continue;
      }
      if (sub_tab_ == "Media" &&
          !has_cat({"AudioVideo", "Graphics", "Player", "Recorder"})) {
        continue;
      }
      if (sub_tab_ == "Developer" && !has_cat({"Development", "IDE"})) {
        continue;
      }
    }
    out.push_back(&a);
  }
  return out;
}

void AmeliaStoreView::RenderFeed() {
  feed_box_->RemoveAllChildViews();
  auto filtered = FilterApps();
  if (filtered.empty()) {
    auto* empty = feed_box_->AddChildView(std::make_unique<views::Label>(
        u"No matching apps in the selected source or category."));
    empty->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody1, *empty);
    return;
  }

  auto add_carousel = [&](const std::u16string& title,
                          const std::vector<const StoreAppEntry*>& items,
                          bool banner_mode) {
    if (items.empty()) {
      return;
    }
    feed_box_->AddChildView(MakeSectionHeader(title));
    auto* hscroll = feed_box_->AddChildView(std::make_unique<views::ScrollView>(
        views::ScrollView::ScrollWithLayers::kEnabled));
    hscroll->SetVerticalScrollBarMode(
        views::ScrollView::ScrollBarMode::kDisabled);
    auto row = std::make_unique<views::BoxLayoutView>();
    row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    row->SetBetweenChildSpacing(14);
    size_t cap = std::min<size_t>(items.size(), banner_mode ? 8 : 16);
    for (size_t i = 0; i < cap; ++i) {
      row->AddChildView(banner_mode ? MakeBannerCard(*items[i])
                                    : MakeIconCard(*items[i]));
    }
    hscroll->SetContents(std::move(row));
  };

  if (search_query_.empty() && nav_section_ == NavSection::kApps) {
    std::vector<const StoreAppEntry*> featured;
    for (const auto* a : filtered) {
      if (!a->screenshots.empty()) {
        featured.push_back(a);
        if (featured.size() >= 8) {
          break;
        }
      }
    }
    if (featured.empty()) {
      featured.assign(filtered.begin(),
                      filtered.begin() + std::min<size_t>(filtered.size(), 8));
    }
    add_carousel(u"Suggested for you", featured, /*banner_mode=*/true);
  }

  // Responsive grid of apps (capped at 72 cards per render for 60fps).
  feed_box_->AddChildView(MakeSectionHeader(
      search_query_.empty()
          ? u"Catalog (" + base::UTF8ToUTF16(std::to_string(filtered.size())) +
                u")"
          : u"Search results (" +
                base::UTF8ToUTF16(std::to_string(filtered.size())) + u")"));

  auto* grid =
      feed_box_->AddChildView(std::make_unique<views::BoxLayoutView>());
  grid->SetOrientation(views::BoxLayout::Orientation::kVertical);
  grid->SetBetweenChildSpacing(16);

  constexpr size_t kColumns = 6;
  size_t limit = std::min<size_t>(filtered.size(), 72);
  views::BoxLayoutView* current_row = nullptr;
  for (size_t i = 0; i < limit; ++i) {
    if (i % kColumns == 0) {
      current_row =
          grid->AddChildView(std::make_unique<views::BoxLayoutView>());
      current_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      current_row->SetBetweenChildSpacing(16);
    }
    current_row->AddChildView(MakeIconCard(*filtered[i]));
  }
}

void AmeliaStoreView::FetchAndBindImage(const std::string& url,
                                        views::View* target,
                                        const gfx::Size& size) {
  if (auto it = image_cache_.find(url); it != image_cache_.end()) {
    BindScaledImage(target, size, it->second);
    return;
  }
  auto tracker = std::make_unique<views::ViewTracker>(target);
  client_->FetchImage(
      url,
      base::BindOnce(
          [](base::WeakPtr<AmeliaStoreView> self, std::string cache_url,
             std::unique_ptr<views::ViewTracker> view_tracker, gfx::Size sz,
             gfx::ImageSkia img) {
            if (!self || img.isNull()) {
              return;
            }
            if (self->image_cache_.size() >= 512) {
              self->image_cache_.clear();
            }
            self->image_cache_[cache_url] = img;
            if (views::View* v = view_tracker->view()) {
              BindScaledImage(v, sz, img);
            }
          },
          weak_factory_.GetWeakPtr(), url, std::move(tracker), size));
}

void AmeliaStoreView::RunAppOperation(bool is_install,
                                      const std::string& app_id,
                                      views::View* action_btn,
                                      views::ProgressBar* prog,
                                      views::Label* status) {
  action_btn->SetEnabled(false);
  prog->SetVisible(true);
  prog->SetValue(-1);
  status->SetVisible(false);

  auto btn_tracker = std::make_unique<views::ViewTracker>(action_btn);
  auto prog_tracker = std::make_unique<views::ViewTracker>(prog);
  auto status_tracker = std::make_unique<views::ViewTracker>(status);

  auto cb = base::BindOnce(
      [](base::WeakPtr<AmeliaStoreView> w,
         std::unique_ptr<views::ViewTracker> bt,
         std::unique_ptr<views::ViewTracker> pt,
         std::unique_ptr<views::ViewTracker> st, bool ok, std::string msg) {
        if (!w) {
          return;
        }
        if (views::View* b = bt->view()) {
          b->SetEnabled(true);
        }
        if (views::View* p = pt->view()) {
          p->SetVisible(false);
        }
        if (views::View* l = st->view()) {
          static_cast<views::Label*>(l)->SetText(base::UTF8ToUTF16(msg));
          l->SetVisible(true);
        }
        if (ok) {
          w->ReloadCatalog(false);
        }
      },
      weak_factory_.GetWeakPtr(), std::move(btn_tracker),
      std::move(prog_tracker), std::move(status_tracker));

  if (is_install) {
    client_->InstallApp(app_id, std::move(cb));
  } else {
    client_->UninstallApp(app_id, std::move(cb));
  }
}

std::unique_ptr<views::View> AmeliaStoreView::MakeAppIcon(
    const StoreAppEntry& app,
    int size) {
  auto holder = std::make_unique<views::View>();
  holder->SetLayoutManager(std::make_unique<views::FillLayout>());
  holder->SetPreferredSize(gfx::Size(size, size));

  holder->AddChildView(
      std::make_unique<MonogramAvatarView>(base::UTF8ToUTF16(app.name), size));

  if (!app.icon_url.empty()) {
    FetchAndBindImage(app.icon_url, holder.get(), gfx::Size(size, size));
  }
  return holder;
}

std::unique_ptr<views::View> AmeliaStoreView::MakeBannerCard(
    const StoreAppEntry& app) {
  auto card = std::make_unique<ClickableCard>(base::BindRepeating(
      &AmeliaStoreView::ShowDetail, base::Unretained(this), app));
  auto* container = card->AddChildView(std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded, 4, 20));
  container->SetPreferredSize(gfx::Size(310, 224));
  container->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets(0), 8));

  auto* art = container->AddChildView(std::make_unique<views::View>());
  art->SetLayoutManager(std::make_unique<views::FillLayout>());
  art->SetPreferredSize(gfx::Size(310, 158));
  art->SetBackground(views::CreateRoundedRectBackground(
      cros_tokens::kCrosSysSecondaryContainer, 16));

  if (!app.screenshots.empty()) {
    FetchAndBindImage(app.screenshots[0], art, gfx::Size(310, 158));
  } else {
    art->AddChildView(MakeAppIcon(app, 64));
  }

  auto* footer =
      container->AddChildView(std::make_unique<views::BoxLayoutView>());
  footer->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  footer->SetBetweenChildSpacing(10);
  footer->SetInsideBorderInsets(gfx::Insets::TLBR(0, 12, 10, 12));
  footer->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  footer->AddChildView(MakeAppIcon(app, 40));

  auto* txt = footer->AddChildView(std::make_unique<views::BoxLayoutView>());
  txt->SetOrientation(views::BoxLayout::Orientation::kVertical);
  footer->SetFlexForView(txt, 1);

  auto* title =
      txt->AddChildView(std::make_unique<views::Label>(base::UTF8ToUTF16(app.name)));
  title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosButton2, *title);

  auto* sub = txt->AddChildView(
      std::make_unique<views::Label>(base::UTF8ToUTF16(app.summary)));
  sub->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  sub->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosAnnotation1, *sub);

  return card;
}

std::unique_ptr<views::View> AmeliaStoreView::MakeIconCard(
    const StoreAppEntry& app) {
  auto card = std::make_unique<ClickableCard>(base::BindRepeating(
      &AmeliaStoreView::ShowDetail, base::Unretained(this), app));
  auto* box = card->AddChildView(std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded, 4, 18));
  box->SetPreferredSize(gfx::Size(134, 168));
  box->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(10, 10), 6));

  box->AddChildView(MakeAppIcon(app, 84));

  auto* title =
      box->AddChildView(std::make_unique<views::Label>(base::UTF8ToUTF16(app.name)));
  title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosButton2, *title);

  std::string badge =
      app.installed ? "Installed" : base::ToUpperASCII(app.source);
  auto* meta =
      box->AddChildView(std::make_unique<views::Label>(base::UTF8ToUTF16(badge)));
  meta->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  meta->SetEnabledColor(cros_tokens::kCrosSysPrimary);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosAnnotation1, *meta);

  return card;
}

void AmeliaStoreView::ShowDetail(const StoreAppEntry& app) {
  active_detail_app_id_ = app.app_id;
  detail_container_->RemoveAllChildViews();
  auto* scroll =
      detail_container_->AddChildView(std::make_unique<views::ScrollView>(
          views::ScrollView::ScrollWithLayers::kEnabled));
  scroll->SetHorizontalScrollBarMode(
      views::ScrollView::ScrollBarMode::kDisabled);
  scroll->SetBackground(
      views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));

  auto page_owner = std::make_unique<views::BoxLayoutView>();
  page_owner->SetOrientation(views::BoxLayout::Orientation::kVertical);
  page_owner->SetInsideBorderInsets(gfx::Insets::VH(20, 28));
  page_owner->SetBetweenChildSpacing(18);
  auto* page = scroll->SetContents(std::move(page_owner));

  auto* nav = page->AddChildView(std::make_unique<views::BoxLayoutView>());
  nav->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  nav->SetBetweenChildSpacing(12);
  nav->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  nav->AddChildView(std::make_unique<ash::IconButton>(
      base::BindRepeating(&AmeliaStoreView::CloseDetail,
                          base::Unretained(this)),
      ash::IconButton::Type::kMedium, &ash::kEcheArrowBackIcon, u"Back",
      /*is_togglable=*/false, /*has_border=*/false));
  nav->AddChildView(MakeSectionHeader(base::UTF8ToUTF16(app.name)));

  auto* hdr = page->AddChildView(std::make_unique<views::BoxLayoutView>());
  hdr->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  hdr->SetBetweenChildSpacing(18);
  hdr->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  hdr->AddChildView(MakeAppIcon(app, 88));

  auto* meta = hdr->AddChildView(std::make_unique<views::BoxLayoutView>());
  meta->SetOrientation(views::BoxLayout::Orientation::kVertical);
  meta->SetBetweenChildSpacing(4);
  hdr->SetFlexForView(meta, 1);

  auto* dev = meta->AddChildView(std::make_unique<views::Label>(
      base::UTF8ToUTF16((app.developer.empty() ? "Linux App" : app.developer) +
                        " • " + base::ToUpperASCII(app.source))));
  dev->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  dev->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosBody2, *dev);

  auto* sum = meta->AddChildView(
      std::make_unique<views::Label>(base::UTF8ToUTF16(app.summary)));
  sum->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  sum->SetMultiLine(true);
  sum->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosBody1, *sum);

  auto* prog = page->AddChildView(std::make_unique<views::ProgressBar>());
  prog->SetVisible(false);

  auto* status = page->AddChildView(std::make_unique<views::Label>());
  status->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  status->SetVisible(false);

  auto* actions = page->AddChildView(std::make_unique<views::BoxLayoutView>());
  actions->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  actions->SetBetweenChildSpacing(12);

  if (app.installed) {
    actions->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&StoreRpcClient::LaunchApp,
                            base::Unretained(client_.get()), app.app_id),
        u"Open", ash::PillButton::Type::kPrimaryLargeWithoutIcon));
    auto* uninstall_btn = actions->AddChildView(std::make_unique<ash::PillButton>(
        views::Button::PressedCallback(), u"Uninstall",
        ash::PillButton::Type::kAlertLargeWithoutIcon));
    uninstall_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        /*is_install=*/false, app.app_id, uninstall_btn, prog, status));
  } else {
    auto* install_btn = actions->AddChildView(std::make_unique<ash::PillButton>(
        views::Button::PressedCallback(),
        base::UTF8ToUTF16("Install (" + base::ToUpperASCII(app.source) + ")"),
        ash::PillButton::Type::kPrimaryLargeWithoutIcon));
    install_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        /*is_install=*/true, app.app_id, install_btn, prog, status));
  }

  auto* desc = page->AddChildView(std::make_unique<views::Label>(
      base::UTF8ToUTF16(app.description.empty() ? app.summary : app.description)));
  desc->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  desc->SetMultiLine(true);
  desc->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosBody1, *desc);

  main_container_->SetVisible(false);
  detail_container_->SetVisible(true);
}

void AmeliaStoreView::CloseDetail() {
  active_detail_app_id_.clear();
  detail_container_->SetVisible(false);
  main_container_->SetVisible(true);
}

BEGIN_METADATA(AmeliaStoreView)
END_METADATA

}  // namespace ash::amelia_store
