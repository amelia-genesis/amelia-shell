#include "ash/amelia_store/store_window.h"

#include <algorithm>
#include <array>
#include <initializer_list>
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
  lbl->SetElideBehavior(gfx::ELIDE_TAIL);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosTitle2, *lbl);
  return lbl;
}

std::unique_ptr<views::View> MakeMetaRow(const std::u16string& label,
                                         const std::u16string& value,
                                         bool divider) {
  auto col = std::make_unique<views::BoxLayoutView>();
  col->SetOrientation(views::BoxLayout::Orientation::kVertical);
  col->SetBetweenChildSpacing(8);
  if (divider) {
    auto* div = col->AddChildView(std::make_unique<views::View>());
    div->SetPreferredSize(gfx::Size(1, 1));
    div->SetBackground(
        views::CreateSolidBackground(cros_tokens::kCrosSysSeparator));
  }
  auto* row = col->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetBetweenChildSpacing(12);
  auto* k = row->AddChildView(std::make_unique<views::Label>(label));
  k->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  k->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody1,
                                             *k);
  auto* v = row->AddChildView(std::make_unique<views::Label>(value));
  v->SetHorizontalAlignment(gfx::ALIGN_RIGHT);
  v->SetElideBehavior(gfx::ELIDE_TAIL);
  v->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody2,
                                             *v);
  row->SetFlexForView(v, 1);
  return col;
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

bool MatchesExploreCategory(const StoreAppEntry& a, const std::string& tab) {
  auto has_cat = [&](std::initializer_list<const char*> wanted) {
    for (const auto& c : a.categories) {
      for (const char* w : wanted) {
        if (base::EqualsCaseInsensitiveASCII(c, w)) {
          return true;
        }
      }
    }
    return false;
  };
  if (tab == "Featured") {
    return true;
  }
  if (tab == "Create") {
    return has_cat({"Graphics", "AudioVideo", "AudioVideoEditing", "2DGraphics",
                    "3DGraphics", "Photography", "VectorGraphics",
                    "RasterGraphics", "Video", "Audio"});
  }
  if (tab == "Work") {
    return has_cat({"Office", "WordProcessor", "Spreadsheet", "Presentation",
                    "Finance", "ProjectManagement", "Calendar"});
  }
  if (tab == "Play") {
    return a.IsGame();
  }
  if (tab == "Socialize") {
    return has_cat({"Network", "InstantMessaging", "Chat", "Email",
                    "VideoConference", "WebBrowser"});
  }
  if (tab == "Learn") {
    return has_cat({"Education", "Science", "Languages", "Math", "Astronomy",
                    "Literature"});
  }
  if (tab == "Develop") {
    return has_cat({"Development", "IDE", "Debugger", "RevisionControl",
                    "Building", "TerminalEmulator"});
  }
  if (tab == "Utilities") {
    return has_cat({"Utility", "System", "Settings", "FileManager",
                    "Archiving", "Monitor", "TextEditor"});
  }
  return true;
}

int ScoreSearchMatch(const StoreAppEntry& a, const std::string& query) {
  std::string name_l = base::ToLowerASCII(a.name);
  if (name_l == query) {
    return 100;
  }
  if (name_l.starts_with(query)) {
    return 80;
  }
  if (name_l.find(query) != std::string::npos) {
    return 60;
  }
  for (const std::string& kw : a.keywords) {
    if (base::ToLowerASCII(kw).find(query) != std::string::npos) {
      return 45;
    }
  }
  if (base::ToLowerASCII(a.summary).find(query) != std::string::npos) {
    return 30;
  }
  if (base::ToLowerASCII(a.package_name).find(query) != std::string::npos ||
      base::ToLowerASCII(a.app_id).find(query) != std::string::npos) {
    return 20;
  }
  return 0;
}

}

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
  ReloadCatalog(false);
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
    if (app.app_id == app_id || app.package_name == app_id) {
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
  return gfx::Size(1120, 720);
}

gfx::Size AmeliaStoreView::GetMinimumSize() const {
  return gfx::Size(760, 520);
}

void AmeliaStoreView::OnBoundsChanged(const gfx::Rect& previous_bounds) {
  views::View::OnBoundsChanged(previous_bounds);
  size_t next_cols = ComputeGridColumns();
  if (next_cols != grid_columns_) {
    grid_columns_ = next_cols;
    if (!apps_.empty() && detail_container_ && !detail_container_->GetVisible()) {
      RenderFeed();
    }
  }
}

void AmeliaStoreView::WindowClosing() {}

void AmeliaStoreView::ContentsChanged(views::Textfield* sender,
                                      const std::u16string& new_contents) {
  if (sender == search_field_) {
    search_query_ = base::ToLowerASCII(base::UTF16ToUTF8(new_contents));
    visible_catalog_limit_ = 48;
    search_debounce_timer_.Start(
        FROM_HERE, base::Milliseconds(150),
        base::BindOnce(&AmeliaStoreView::RenderFeed,
                       weak_factory_.GetWeakPtr()));
  }
}

size_t AmeliaStoreView::ComputeGridColumns() const {
  int w = width() > 0 ? width() - 88 - 40 : 960;
  return std::max<size_t>(2, static_cast<size_t>((w + 16) / (134 + 16)));
}

void AmeliaStoreView::BuildLayout() {
  SetLayoutManager(std::make_unique<views::FillLayout>());

  auto* root_stack = AddChildView(std::make_unique<views::View>());
  root_stack->SetLayoutManager(std::make_unique<views::FillLayout>());

  auto* main_row =
      root_stack->AddChildView(std::make_unique<views::BoxLayoutView>());
  main_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  main_container_ = main_row;

  rail_box_ = main_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  rail_box_->SetOrientation(views::BoxLayout::Orientation::kVertical);
  rail_box_->SetBetweenChildSpacing(8);
  rail_box_->SetInsideBorderInsets(gfx::Insets::VH(16, 10));
  rail_box_->SetPreferredSize(gfx::Size(88, 0));
  rail_box_->SetBackground(
      views::CreateSolidBackground(cros_tokens::kCrosSysAppBaseShaded));

  auto add_rail_btn = [&](NavSection sec, const gfx::VectorIcon& icon,
                          const std::u16string& label) -> views::Label* {
    auto* btn = rail_box_->AddChildView(std::make_unique<ash::IconButton>(
        base::BindRepeating(&AmeliaStoreView::SelectNavSection,
                            base::Unretained(this), sec),
        ash::IconButton::Type::kLarge, &icon, label, true, false));
    btn->SetTooltipText(label);
    btn->SetToggled(sec == nav_section_);
    rail_buttons_.emplace_back(sec, btn);
    auto* cap = rail_box_->AddChildView(std::make_unique<views::Label>(label));
    cap->SetHorizontalAlignment(gfx::ALIGN_CENTER);
    cap->SetElideBehavior(gfx::ELIDE_TAIL);
    cap->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *cap);
    return cap;
  };

  add_rail_btn(NavSection::kExplore, ash::kKsAllAppsIcon, u"Explore");
  add_rail_btn(NavSection::kInstalled, ash::kHoldingSpaceDownloadIcon,
               u"Installed");
  updates_rail_label_ = add_rail_btn(
      NavSection::kUpdates, ash::kSystemMenuUpdateIcon, u"Updates");

  auto* right =
      main_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  right->SetOrientation(views::BoxLayout::Orientation::kVertical);
  main_row->SetFlexForView(right, 1);

  header_box_ = right->AddChildView(std::make_unique<views::BoxLayoutView>());
  header_box_->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  header_box_->SetBetweenChildSpacing(10);
  header_box_->SetInsideBorderInsets(gfx::Insets::TLBR(14, 20, 8, 20));
  header_box_->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);

  search_field_ = header_box_->AddChildView(
      std::make_unique<ash::SystemTextfield>(
          ash::SystemTextfield::Type::kMedium));
  search_field_->SetPlaceholderText(u"Search apps & games");
  search_field_->SetBackgroundMode(
      ash::SystemTextfield::BackgroundMode::kAlways);
  search_field_->SetPreferredSize(gfx::Size(240, 40));
  search_field_->set_controller(this);
  header_box_->SetFlexForView(search_field_, 1);

  source_slider_host_ =
      header_box_->AddChildView(std::make_unique<views::View>());
  source_slider_host_->SetLayoutManager(std::make_unique<views::FillLayout>());

  auto* refresh_btn = header_box_->AddChildView(
      std::make_unique<ash::IconButton>(
          base::BindRepeating(&AmeliaStoreView::ReloadCatalog,
                              base::Unretained(this), true),
          ash::IconButton::Type::kMedium, &ash::kBrightnessUpRefreshIcon,
          u"Refresh catalog", false, false));
  refresh_btn->SetTooltipText(u"Refresh catalog");

  auto* sub_scroll = right->AddChildView(std::make_unique<views::ScrollView>(
      views::ScrollView::ScrollWithLayers::kEnabled));
  sub_scroll->SetVerticalScrollBarMode(
      views::ScrollView::ScrollBarMode::kDisabled);
  sub_scroll->SetHorizontalScrollBarMode(
      views::ScrollView::ScrollBarMode::kHiddenButEnabled);
  sub_scroll->SetPreferredSize(gfx::Size(100, 48));
  subtab_row_ = sub_scroll;

  auto sub_wrap = std::make_unique<views::BoxLayoutView>();
  sub_wrap->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  sub_wrap->SetInsideBorderInsets(gfx::Insets::TLBR(2, 20, 10, 20));

  constexpr std::array<const char*, 8> kTabs = {
      "Featured", "Create", "Work", "Play",
      "Socialize", "Learn", "Develop", "Utilities"};
  subtab_slider_ =
      sub_wrap->AddChildView(std::make_unique<ash::TabSlider>(kTabs.size()));
  for (size_t i = 0; i < kTabs.size(); ++i) {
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
  sub_scroll->SetContents(std::move(sub_wrap));

  status_label_ = right->AddChildView(
      std::make_unique<views::Label>(u"Loading AppStream software catalog…"));
  status_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  status_label_->SetElideBehavior(gfx::ELIDE_TAIL);
  status_label_->SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(4, 20)));
  status_label_->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosBody2, *status_label_);

  feed_scroll_ = right->AddChildView(std::make_unique<views::ScrollView>(
      views::ScrollView::ScrollWithLayers::kEnabled));
  feed_scroll_->SetHorizontalScrollBarMode(
      views::ScrollView::ScrollBarMode::kDisabled);
  feed_scroll_->ClipHeightTo(0, 10000);
  right->SetFlexForView(feed_scroll_, 1);

  auto feed_contents = std::make_unique<views::BoxLayoutView>();
  feed_contents->SetOrientation(views::BoxLayout::Orientation::kVertical);
  feed_contents->SetBetweenChildSpacing(20);
  feed_contents->SetInsideBorderInsets(gfx::Insets::TLBR(8, 20, 28, 20));
  feed_box_ = feed_scroll_->SetContents(std::move(feed_contents));

  detail_container_ = root_stack->AddChildView(std::make_unique<views::View>());
  detail_container_->SetLayoutManager(std::make_unique<views::FillLayout>());
  detail_container_->SetVisible(false);
}

void AmeliaStoreView::RebuildRailLabels() {
  if (!updates_rail_label_) {
    return;
  }
  size_t updates_count = 0;
  for (const auto& a : apps_) {
    if (a.update_available) {
      ++updates_count;
    }
  }
  updates_rail_label_->SetText(
      updates_count > 0
          ? u"Updates (" + base::UTF8ToUTF16(std::to_string(updates_count)) +
                u")"
          : u"Updates");
}

void AmeliaStoreView::RebuildSourceSlider() {
  source_slider_host_->RemoveAllChildViews();
  size_t count = 1 + providers_.size();
  auto* slider =
      source_slider_host_->AddChildView(std::make_unique<ash::TabSlider>(count));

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
  status_label_->SetText(u"Loading system & Flatpak AppStream catalog…");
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
  RebuildRailLabels();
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
      if (a.app_id == target || a.package_name == target) {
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
  visible_catalog_limit_ = 48;
  for (const auto& [sec, btn] : rail_buttons_) {
    btn->SetToggled(sec == section);
  }
  if (subtab_row_) {
    subtab_row_->SetVisible(nav_section_ == NavSection::kExplore);
  }
  CloseDetail();
  RenderFeed();
}

void AmeliaStoreView::SelectSubTab(const std::string& sub_tab) {
  sub_tab_ = sub_tab;
  visible_catalog_limit_ = 48;
  RenderFeed();
}

void AmeliaStoreView::SelectSource(const std::string& source_id) {
  source_filter_ = source_id;
  visible_catalog_limit_ = 48;
  RenderFeed();
}

std::vector<const StoreAppEntry*> AmeliaStoreView::FilterApps() const {
  std::vector<std::pair<int, const StoreAppEntry*>> scored;
  for (const auto& a : apps_) {
    if (source_filter_ != "all") {
      bool has_source = (a.source == source_filter_);
      if (!has_source) {
        for (const auto& s : a.sources) {
          if (s.source == source_filter_) {
            has_source = true;
            break;
          }
        }
      }
      if (!has_source) {
        continue;
      }
    }
    if (nav_section_ == NavSection::kInstalled && !a.installed) {
      continue;
    }
    if (nav_section_ == NavSection::kUpdates && !a.update_available) {
      continue;
    }
    int score = 1;
    if (!search_query_.empty()) {
      score = ScoreSearchMatch(a, search_query_);
      if (score <= 0) {
        continue;
      }
    } else if (nav_section_ == NavSection::kExplore) {
      if (!MatchesExploreCategory(a, sub_tab_)) {
        continue;
      }
    }
    scored.emplace_back(score, &a);
  }
  if (!search_query_.empty()) {
    std::stable_sort(scored.begin(), scored.end(),
                     [](const auto& lhs, const auto& rhs) {
                       return lhs.first > rhs.first;
                     });
  }
  std::vector<const StoreAppEntry*> out;
  out.reserve(scored.size());
  for (const auto& item : scored) {
    out.push_back(item.second);
  }
  return out;
}

void AmeliaStoreView::RenderFeed() {
  feed_box_->RemoveAllChildViews();
  auto filtered = FilterApps();
  grid_columns_ = ComputeGridColumns();

  if (nav_section_ == NavSection::kUpdates) {
    auto* top_actions =
        feed_box_->AddChildView(std::make_unique<views::BoxLayoutView>());
    top_actions->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    top_actions->SetBetweenChildSpacing(10);
    top_actions->SetMainAxisAlignment(
        views::BoxLayout::MainAxisAlignment::kStart);

    auto* prog =
        feed_box_->AddChildView(std::make_unique<views::ProgressBar>());
    prog->SetVisible(false);
    auto* msg_lbl = feed_box_->AddChildView(std::make_unique<views::Label>());
    msg_lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    msg_lbl->SetVisible(false);

    if (!filtered.empty()) {
      auto* update_all_btn =
          top_actions->AddChildView(std::make_unique<ash::PillButton>(
              views::Button::PressedCallback(), u"Update All",
              ash::PillButton::Type::kPrimaryWithoutIcon));
      update_all_btn->SetCallback(base::BindRepeating(
          &AmeliaStoreView::RunAppOperation, base::Unretained(this),
          std::string("update_all"), std::string(""), update_all_btn, prog,
          msg_lbl));
    }
    auto* refresh_meta_btn =
        top_actions->AddChildView(std::make_unique<ash::PillButton>(
            views::Button::PressedCallback(), u"Check for Updates",
            ash::PillButton::Type::kSecondaryWithoutIcon));
    refresh_meta_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        std::string("refresh"), std::string(""), refresh_meta_btn, prog,
        msg_lbl));

    if (filtered.empty()) {
      auto* clean_lbl = feed_box_->AddChildView(std::make_unique<views::Label>(
          u"All system and Flatpak software is up to date."));
      clean_lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
      ash::TypographyProvider::Get()->StyleLabel(
          ash::TypographyToken::kCrosBody1, *clean_lbl);
      return;
    }

    feed_box_->AddChildView(MakeSectionHeader(
        u"Available Updates (" +
        base::UTF8ToUTF16(std::to_string(filtered.size())) + u")"));
    for (const auto* app : filtered) {
      feed_box_->AddChildView(MakeListAppRow(*app, true));
    }
    return;
  }

  if (filtered.empty()) {
    auto* empty = feed_box_->AddChildView(std::make_unique<views::Label>(
        u"No matching apps in the selected source or category."));
    empty->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody1, *empty);
    return;
  }

  if (nav_section_ == NavSection::kInstalled) {
    feed_box_->AddChildView(MakeSectionHeader(
        u"Installed Applications (" +
        base::UTF8ToUTF16(std::to_string(filtered.size())) + u")"));
    size_t limit = std::min(filtered.size(), visible_catalog_limit_);
    for (size_t i = 0; i < limit; ++i) {
      feed_box_->AddChildView(MakeListAppRow(*filtered[i], false));
    }
    if (limit < filtered.size()) {
      auto* more_row =
          feed_box_->AddChildView(std::make_unique<views::BoxLayoutView>());
      more_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      more_row->SetMainAxisAlignment(
          views::BoxLayout::MainAxisAlignment::kStart);
      more_row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(
              [](AmeliaStoreView* self) {
                self->visible_catalog_limit_ += 48;
                self->RenderFeed();
              },
              base::Unretained(this)),
          u"Show more (" +
              base::UTF8ToUTF16(std::to_string(filtered.size() - limit)) +
              u" remaining)",
          ash::PillButton::Type::kSecondaryWithoutIcon));
    }
    return;
  }

  if (search_query_.empty() && sub_tab_ == "Featured") {
    std::vector<const StoreAppEntry*> featured;
    for (const auto* a : filtered) {
      if ((a->featured || !a->screenshots.empty()) &&
          !a->screenshots.empty()) {
        featured.push_back(a);
        if (featured.size() >= 10) {
          break;
        }
      }
    }
    if (featured.empty()) {
      featured.assign(filtered.begin(),
                      filtered.begin() + std::min<size_t>(filtered.size(), 8));
    }
    if (!featured.empty()) {
      feed_box_->AddChildView(MakeSectionHeader(u"Featured Applications"));
      auto* hscroll = feed_box_->AddChildView(std::make_unique<views::ScrollView>(
          views::ScrollView::ScrollWithLayers::kEnabled));
      hscroll->SetVerticalScrollBarMode(
          views::ScrollView::ScrollBarMode::kDisabled);
      auto row = std::make_unique<views::BoxLayoutView>();
      row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      row->SetBetweenChildSpacing(14);
      for (const auto* item : featured) {
        row->AddChildView(MakeBannerCard(*item));
      }
      hscroll->SetContents(std::move(row));
    }
  }

  feed_box_->AddChildView(MakeSectionHeader(
      search_query_.empty()
          ? base::UTF8ToUTF16(sub_tab_) + u" (" +
                base::UTF8ToUTF16(std::to_string(filtered.size())) + u")"
          : u"Search results (" +
                base::UTF8ToUTF16(std::to_string(filtered.size())) + u")"));

  auto* grid =
      feed_box_->AddChildView(std::make_unique<views::BoxLayoutView>());
  grid->SetOrientation(views::BoxLayout::Orientation::kVertical);
  grid->SetBetweenChildSpacing(16);

  const size_t cols = std::max<size_t>(2, grid_columns_);
  const size_t limit = std::min(filtered.size(), visible_catalog_limit_);
  views::BoxLayoutView* current_row = nullptr;
  for (size_t i = 0; i < limit; ++i) {
    if (i % cols == 0) {
      current_row =
          grid->AddChildView(std::make_unique<views::BoxLayoutView>());
      current_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      current_row->SetBetweenChildSpacing(16);
    }
    current_row->AddChildView(MakeIconCard(*filtered[i]));
  }

  if (limit < filtered.size()) {
    auto* more_row =
        feed_box_->AddChildView(std::make_unique<views::BoxLayoutView>());
    more_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    more_row->SetMainAxisAlignment(views::BoxLayout::MainAxisAlignment::kStart);
    more_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(
            [](AmeliaStoreView* self) {
              self->visible_catalog_limit_ += 48;
              self->RenderFeed();
            },
            base::Unretained(this)),
        u"Show more (" +
            base::UTF8ToUTF16(std::to_string(filtered.size() - limit)) +
            u" remaining)",
        ash::PillButton::Type::kSecondaryWithoutIcon));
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

void AmeliaStoreView::RunAppOperation(const std::string& op,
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
          w->ReloadCatalog(true);
        }
      },
      weak_factory_.GetWeakPtr(), std::move(btn_tracker),
      std::move(prog_tracker), std::move(status_tracker));

  if (op == "install") {
    client_->InstallApp(app_id, std::move(cb));
  } else if (op == "uninstall") {
    client_->UninstallApp(app_id, std::move(cb));
  } else if (op == "update") {
    client_->UpdateApp(app_id, std::move(cb));
  } else if (op == "update_all") {
    client_->UpdateAll(std::move(cb));
  } else if (op == "refresh") {
    client_->RefreshMetadata(std::move(cb));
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
  title->SetElideBehavior(gfx::ELIDE_TAIL);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosButton2, *title);

  auto* sub = txt->AddChildView(
      std::make_unique<views::Label>(base::UTF8ToUTF16(app.summary)));
  sub->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  sub->SetElideBehavior(gfx::ELIDE_TAIL);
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
  title->SetElideBehavior(gfx::ELIDE_TAIL);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosButton2, *title);

  std::string badge =
      app.update_available
          ? "Update"
          : (app.installed ? "Installed" : base::ToUpperASCII(app.source));
  auto* meta =
      box->AddChildView(std::make_unique<views::Label>(base::UTF8ToUTF16(badge)));
  meta->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  meta->SetElideBehavior(gfx::ELIDE_TAIL);
  meta->SetEnabledColor(cros_tokens::kCrosSysPrimary);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosAnnotation1, *meta);

  return card;
}

std::unique_ptr<views::View> AmeliaStoreView::MakeListAppRow(
    const StoreAppEntry& app,
    bool updates_mode) {
  auto container = std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded, 4, 16);
  auto* col = container->AddChildView(std::make_unique<views::BoxLayoutView>());
  col->SetOrientation(views::BoxLayout::Orientation::kVertical);
  col->SetInsideBorderInsets(gfx::Insets::VH(12, 16));
  col->SetBetweenChildSpacing(8);

  auto* row = col->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetBetweenChildSpacing(14);
  row->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);

  row->AddChildView(MakeAppIcon(app, 48));

  auto* txt = row->AddChildView(std::make_unique<views::BoxLayoutView>());
  txt->SetOrientation(views::BoxLayout::Orientation::kVertical);
  txt->SetBetweenChildSpacing(2);
  row->SetFlexForView(txt, 1);

  auto* name_btn = txt->AddChildView(std::make_unique<ClickableCard>(
      base::BindRepeating(&AmeliaStoreView::ShowDetail,
                          base::Unretained(this), app)));
  auto* title = name_btn->AddChildView(
      std::make_unique<views::Label>(base::UTF8ToUTF16(app.name)));
  title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  title->SetElideBehavior(gfx::ELIDE_TAIL);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosButton1, *title);

  std::string sub_str = app.summary;
  if (!app.version.empty()) {
    sub_str = base::ToUpperASCII(app.source) + " • " + app.version +
              (sub_str.empty() ? "" : " — " + sub_str);
  }
  auto* sub = txt->AddChildView(
      std::make_unique<views::Label>(base::UTF8ToUTF16(sub_str)));
  sub->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  sub->SetElideBehavior(gfx::ELIDE_TAIL);
  sub->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosAnnotation1, *sub);

  auto* prog = col->AddChildView(std::make_unique<views::ProgressBar>());
  prog->SetVisible(false);
  auto* status = col->AddChildView(std::make_unique<views::Label>());
  status->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  status->SetVisible(false);

  if (updates_mode) {
    auto* upd_btn = row->AddChildView(std::make_unique<ash::PillButton>(
        views::Button::PressedCallback(), u"Update",
        ash::PillButton::Type::kPrimaryWithoutIcon));
    upd_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        std::string("update"), app.app_id, upd_btn, prog, status));
  } else {
    row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&StoreRpcClient::LaunchApp,
                            base::Unretained(client_.get()), app.app_id,
                            app.desktop_id),
        u"Open", ash::PillButton::Type::kSecondaryWithoutIcon));
    auto* rm_btn = row->AddChildView(std::make_unique<ash::PillButton>(
        views::Button::PressedCallback(), u"Uninstall",
        ash::PillButton::Type::kAlertWithoutIcon));
    rm_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        std::string("uninstall"), app.app_id, rm_btn, prog, status));
  }

  return container;
}

void AmeliaStoreView::ShowDetail(const StoreAppEntry& app) {
  active_detail_app_id_ = app.app_id;

  const StoreAppSourceOption* active_src = nullptr;
  if (!app.sources.empty()) {
    for (const auto& s : app.sources) {
      if (s.app_id == selected_detail_source_app_id_) {
        active_src = &s;
        break;
      }
    }
    if (!active_src) {
      for (const auto& s : app.sources) {
        if (s.installed) {
          active_src = &s;
          break;
        }
      }
    }
    if (!active_src) {
      active_src = &app.sources.front();
    }
    selected_detail_source_app_id_ = active_src->app_id;
  } else {
    selected_detail_source_app_id_ = app.app_id;
  }

  const std::string eff_app_id =
      active_src ? active_src->app_id : app.app_id;
  const std::string eff_source =
      active_src ? active_src->source : app.source;
  const std::string eff_pkg =
      active_src ? active_src->package_name : app.package_name;
  const std::string eff_ver =
      active_src ? active_src->version : app.version;
  const std::string eff_desktop =
      active_src ? active_src->desktop_id : app.desktop_id;
  const bool eff_installed =
      active_src ? active_src->installed : app.installed;
  const bool eff_update =
      active_src ? active_src->update_available : app.update_available;

  detail_container_->RemoveAllChildViews();
  auto* scroll =
      detail_container_->AddChildView(std::make_unique<views::ScrollView>(
          views::ScrollView::ScrollWithLayers::kEnabled));
  scroll->SetHorizontalScrollBarMode(
      views::ScrollView::ScrollBarMode::kDisabled);
  scroll->ClipHeightTo(0, 10000);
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
      false, false));
  auto* nav_title = nav->AddChildView(
      MakeSectionHeader(base::UTF8ToUTF16(app.name)));
  nav->SetFlexForView(nav_title, 1);

  if (app.sources.size() > 1) {
    auto* src_slider = nav->AddChildView(
        std::make_unique<ash::TabSlider>(app.sources.size()));
    for (const auto& opt : app.sources) {
      std::u16string lbl = base::UTF8ToUTF16(
          opt.source == "flatpak" ? "Flatpak" : GetDistroPackageRepoLabel());
      auto* b = src_slider->AddButton(std::make_unique<ash::LabelSliderButton>(
          base::BindRepeating(
              [](AmeliaStoreView* self, StoreAppEntry entry,
                 std::string target_app_id) {
                self->selected_detail_source_app_id_ = std::move(target_app_id);
                self->ShowDetail(entry);
              },
              base::Unretained(this), app, opt.app_id),
          lbl));
      if (opt.app_id == eff_app_id) {
        b->SetSelected(true);
      }
    }
  }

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
                        " • " + base::ToUpperASCII(eff_source))));
  dev->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  dev->SetElideBehavior(gfx::ELIDE_TAIL);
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
  status->SetElideBehavior(gfx::ELIDE_TAIL);
  status->SetVisible(false);

  auto* actions = page->AddChildView(std::make_unique<views::BoxLayoutView>());
  actions->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  actions->SetMainAxisAlignment(views::BoxLayout::MainAxisAlignment::kStart);
  actions->SetBetweenChildSpacing(12);

  if (eff_installed) {
    actions->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&StoreRpcClient::LaunchApp,
                            base::Unretained(client_.get()), eff_app_id,
                            eff_desktop),
        u"Open", ash::PillButton::Type::kPrimaryLargeWithoutIcon));
    if (eff_update) {
      auto* upd_btn = actions->AddChildView(std::make_unique<ash::PillButton>(
          views::Button::PressedCallback(), u"Update",
          ash::PillButton::Type::kSecondaryLargeWithoutIcon));
      upd_btn->SetCallback(base::BindRepeating(
          &AmeliaStoreView::RunAppOperation, base::Unretained(this),
          std::string("update"), eff_app_id, upd_btn, prog, status));
    }
    auto* uninstall_btn = actions->AddChildView(std::make_unique<ash::PillButton>(
        views::Button::PressedCallback(), u"Uninstall",
        ash::PillButton::Type::kAlertLargeWithoutIcon));
    uninstall_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        std::string("uninstall"), eff_app_id, uninstall_btn, prog, status));
  } else {
    auto* install_btn = actions->AddChildView(std::make_unique<ash::PillButton>(
        views::Button::PressedCallback(),
        base::UTF8ToUTF16(
            "Install (" +
            (eff_source == "flatpak" ? std::string("Flatpak")
                                     : GetDistroPackageRepoLabel()) +
            ")"),
        ash::PillButton::Type::kPrimaryLargeWithoutIcon));
    install_btn->SetCallback(base::BindRepeating(
        &AmeliaStoreView::RunAppOperation, base::Unretained(this),
        std::string("install"), eff_app_id, install_btn, prog, status));
  }

  if (!app.screenshots.empty()) {
    auto* sc_scroll = page->AddChildView(std::make_unique<views::ScrollView>(
        views::ScrollView::ScrollWithLayers::kEnabled));
    sc_scroll->SetVerticalScrollBarMode(
        views::ScrollView::ScrollBarMode::kDisabled);
    sc_scroll->SetPreferredSize(gfx::Size(100, 210));
    auto sc_row = std::make_unique<views::BoxLayoutView>();
    sc_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    sc_row->SetBetweenChildSpacing(12);
    for (const std::string& sc_url : app.screenshots) {
      auto* frame = sc_row->AddChildView(std::make_unique<views::View>());
      frame->SetLayoutManager(std::make_unique<views::FillLayout>());
      frame->SetPreferredSize(gfx::Size(320, 196));
      frame->SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysSecondaryContainer, 14));
      FetchAndBindImage(sc_url, frame, gfx::Size(320, 196));
    }
    sc_scroll->SetContents(std::move(sc_row));
  }

  auto* desc_card = page->AddChildView(std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded));
  desc_card->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 8));
  desc_card->AddChildView(MakeSectionHeader(u"About this app"));
  auto* desc = desc_card->AddChildView(std::make_unique<views::Label>(
      base::UTF8ToUTF16(app.description.empty() ? app.summary : app.description)));
  desc->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  desc->SetMultiLine(true);
  desc->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosBody1, *desc);

  auto* info_card = page->AddChildView(std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded));
  info_card->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 10));
  info_card->AddChildView(MakeSectionHeader(u"Details"));
  info_card->AddChildView(MakeMetaRow(
      u"Version",
      base::UTF8ToUTF16(eff_ver.empty() ? "Latest" : eff_ver), false));
  info_card->AddChildView(MakeMetaRow(
      u"Source",
      base::UTF8ToUTF16(eff_source == "flatpak" ? "Flatpak"
                                                : GetDistroPackageRepoLabel()),
      true));
  info_card->AddChildView(MakeMetaRow(
      u"Package ID", base::UTF8ToUTF16(eff_pkg), true));
  if (!app.license.empty()) {
    info_card->AddChildView(
        MakeMetaRow(u"License", base::UTF8ToUTF16(app.license), true));
  }
  if (!app.developer.empty()) {
    info_card->AddChildView(
        MakeMetaRow(u"Developer", base::UTF8ToUTF16(app.developer), true));
  }
  if (!app.homepage_url.empty()) {
    info_card->AddChildView(
        MakeMetaRow(u"Website", base::UTF8ToUTF16(app.homepage_url), true));
  }

  main_container_->SetVisible(false);
  detail_container_->SetVisible(true);
}

void AmeliaStoreView::CloseDetail() {
  active_detail_app_id_.clear();
  selected_detail_source_app_id_.clear();
  detail_container_->SetVisible(false);
  main_container_->SetVisible(true);
}

BEGIN_METADATA(AmeliaStoreView)
END_METADATA

}
