#include "ash/amelia_shell/amelia_personalization_window.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_file_picker.h"
#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_store/store_window.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/shell.h"
#include "ash/style/color_palette_controller.h"
#include "ash/style/combobox.h"
#include "ash/style/dark_light_mode_controller_impl.h"
#include "ash/style/mojom/color_scheme.mojom-shared.h"
#include "ash/style/pill_button.h"
#include "ash/style/rounded_container.h"
#include "ash/style/switch.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/timer/timer.h"
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/aura/window.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/base/models/simple_combobox_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/view_tracker.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/widget/widget_observer.h"

namespace ash::amelia {
namespace {

class AmeliaPersonalizationWindowDelegate;
views::Widget* g_personalization_widget = nullptr;
AmeliaPersonalizationWindowDelegate* g_personalization_view = nullptr;
views::Widget* g_store_widget = nullptr;
ash::amelia_store::AmeliaStoreView* g_store_view = nullptr;

constexpr std::array<int, 4> kFontSizeOptions = {11, 12, 13, 14};

class ColorSwatchButton : public views::Button {
  METADATA_HEADER(ColorSwatchButton, views::Button)

 public:
  ColorSwatchButton(SkColor color,
                    const std::u16string& tooltip,
                    PressedCallback callback)
      : views::Button(std::move(callback)), color_(color) {
    SetPreferredSize(gfx::Size(34, 34));
    SetTooltipText(tooltip);
  }

  void PaintButtonContents(gfx::Canvas* canvas) override {
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setColor(color_);
    gfx::PointF center(width() / 2.0f, height() / 2.0f);
    canvas->DrawCircle(center, 14.0f, flags);
  }

 private:
  SkColor color_;
};

BEGIN_METADATA(ColorSwatchButton)
END_METADATA

class WallpaperTileButton : public views::Button {
  METADATA_HEADER(WallpaperTileButton, views::Button)

 public:
  WallpaperTileButton(const std::u16string& title,
                      bool selected,
                      PressedCallback callback)
      : views::Button(std::move(callback)) {
    SetPreferredSize(gfx::Size(152, 114));
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(6), 4));
    SetBackground(views::CreateRoundedRectBackground(
        selected ? cros_tokens::kCrosSysPrimaryContainer
                 : cros_tokens::kCrosSysSystemOnBase,
        12));
    thumb_ = AddChildView(std::make_unique<views::ImageView>());
    thumb_->SetImageSize(gfx::Size(140, 80));
    auto* lbl = AddChildView(std::make_unique<views::Label>(title));
    lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    lbl->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *lbl);
    lbl->SetEnabledColor(selected ? cros_tokens::kCrosSysOnPrimaryContainer
                                  : cros_tokens::kCrosSysOnSurface);
  }

  void SetThumbnail(const gfx::ImageSkia& img) {
    if (!img.isNull()) {
      thumb_->SetImage(ui::ImageModel::FromImageSkia(img));
    }
  }

 private:
  raw_ptr<views::ImageView> thumb_ = nullptr;
};

BEGIN_METADATA(WallpaperTileButton)
END_METADATA

class ThemeIconTileButton : public views::Button {
  METADATA_HEADER(ThemeIconTileButton, views::Button)

 public:
  ThemeIconTileButton(const std::u16string& name, PressedCallback callback)
      : views::Button(std::move(callback)) {
    SetPreferredSize(gfx::Size(196, 40));
    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(6, 10), 8));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    SetBackground(views::CreateRoundedRectBackground(
        cros_tokens::kCrosSysSystemOnBase, 10));
    icon_view_ = AddChildView(std::make_unique<views::ImageView>());
    icon_view_->SetImageSize(gfx::Size(22, 22));
    auto* lbl = AddChildView(std::make_unique<views::Label>(name));
    lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    lbl->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *lbl);
    lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    layout->SetFlexForView(lbl, 1);
  }

  void SetIconImage(const gfx::ImageSkia& img) {
    if (!img.isNull()) {
      icon_view_->SetImage(ui::ImageModel::FromImageSkia(img));
    }
  }

 private:
  raw_ptr<views::ImageView> icon_view_ = nullptr;
};

BEGIN_METADATA(ThemeIconTileButton)
END_METADATA

std::unique_ptr<views::Label> MakeCardTitle(const std::u16string& text) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosTitle1,
                                             *lbl);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::Label> MakeCardSubtitle(const std::u16string& text) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  lbl->SetMultiLine(true);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody2,
                                             *lbl);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
  return lbl;
}

std::unique_ptr<views::View> MakeRowDivider() {
  auto div = std::make_unique<views::View>();
  div->SetPreferredSize(gfx::Size(1, 1));
  div->SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysSeparator));
  return div;
}

class AmeliaPersonalizationPanel final
    : public views::View,
      public views::TextfieldController,
      public ash::TypographyProvider::Observer {
  METADATA_HEADER(AmeliaPersonalizationPanel, views::View)

 public:
  explicit AmeliaPersonalizationPanel(const PersonalizationCallbacks& callbacks)
      : callbacks_(callbacks),
        io_runner_(base::ThreadPool::CreateSequencedTaskRunner(
            {base::MayBlock(), base::TaskPriority::USER_VISIBLE})) {
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(4, 0), 16));

    ReadAmeliaWallpaperConfig(&current_wallpaper_path_,
                              &current_wallpaper_layout_);
    const std::string active_font =
        GetAmeliaStringSetting("ash.personalization.ui_font", "Roboto");
    all_fonts_ = {active_font.empty() ? std::string("Roboto") : active_font};
    ash::TypographyProvider::AddObserver(this);
    RebuildAll();
    io_runner_->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ListInstalledUiFonts),
        base::BindOnce(&AmeliaPersonalizationPanel::OnFontsLoaded,
                       weak_factory_.GetWeakPtr()));
  }

  ~AmeliaPersonalizationPanel() override {
    ash::TypographyProvider::RemoveObserver(this);
  }

  void OnBoundsChanged(const gfx::Rect& previous_bounds) override {
    views::View::OnBoundsChanged(previous_bounds);
    const size_t new_wp_cols = ComputeWallpaperColumns();
    const size_t new_icon_cols = ComputeThemeIconColumns();
    if (new_wp_cols != wallpaper_columns_ && !loaded_wallpapers_.empty()) {
      wallpaper_columns_ = new_wp_cols;
      RenderWallpaperGrid();
    }
    if (new_icon_cols != theme_icon_columns_ && !loaded_theme_icons_.empty()) {
      theme_icon_columns_ = new_icon_cols;
      RenderThemeIconGrid();
    }
  }

  gfx::Size GetMinimumSize() const override { return gfx::Size(320, 240); }

  void OnTypographyChanged() override { UpdateTypographyPreview(); }

  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override {
    if (sender == theme_icon_search_) {
      theme_icon_search_timer_.Start(
          FROM_HERE, base::Milliseconds(150),
          base::BindOnce(&AmeliaPersonalizationPanel::RefreshThemeIconGrid,
                         weak_factory_.GetWeakPtr(),
                         base::UTF16ToUTF8(new_contents)));
    }
  }

 private:
  void RebuildAll() {
    scheme_buttons_.clear();
    layout_buttons_.clear();
    font_model_ = nullptr;
    status_label_ = nullptr;
    dark_switch_ = nullptr;
    wallpaper_grid_ = nullptr;
    theme_icon_search_ = nullptr;
    theme_icon_list_ = nullptr;
    icon_pack_model_ = nullptr;
    icon_pack_combobox_ = nullptr;
    remove_icon_pack_button_ = nullptr;
    font_combobox_ = nullptr;
    size_combobox_ = nullptr;
    font_preview_heading_ = nullptr;
    font_preview_body_ = nullptr;
    RemoveAllChildViews();

    BuildThemeCard();
    BuildWallpaperCard();
    BuildTypographyCard();
    BuildLauncherLogoCard();
    BuildIconPackCard();

    status_label_ = AddChildView(MakeCardSubtitle(u""));
  }

  void SetStatus(const std::string& msg) {
    if (status_label_) {
      status_label_->SetText(base::UTF8ToUTF16(msg));
    }
  }

  void NotifyThemeOrFontChanged() {
    if (callbacks_.on_theme_or_font_changed) {
      callbacks_.on_theme_or_font_changed.Run();
    }
  }

  void NotifyIconsChanged() {
    if (callbacks_.on_icons_changed) {
      callbacks_.on_icons_changed.Run();
    }
  }

  void NotifyWallpaperChanged() {
    if (callbacks_.on_wallpaper_changed) {
      callbacks_.on_wallpaper_changed.Run();
    }
  }

  void BuildThemeCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 12));
    card->AddChildView(MakeCardTitle(u"Theme & Material You"));

    auto* dark_row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
    dark_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    dark_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    auto* dark_text =
        dark_row->AddChildView(std::make_unique<views::BoxLayoutView>());
    dark_text->SetOrientation(views::BoxLayout::Orientation::kVertical);
    auto* dark_title =
        dark_text->AddChildView(std::make_unique<views::Label>(u"Dark theme"));
    dark_title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody1, *dark_title);
    dark_title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    dark_text->AddChildView(MakeCardSubtitle(
        u"Use dark surfaces across system menus and apps"));
    dark_row->SetFlexForView(dark_text, 1);

    dark_switch_ = dark_row->AddChildView(std::make_unique<ash::Switch>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnDarkModeToggled,
                            base::Unretained(this))));
    auto* dl = ash::DarkLightModeControllerImpl::Get();
    dark_switch_->SetIsOn(dl ? dl->IsDarkModeEnabled() : true);

    card->AddChildView(MakeRowDivider());
    card->AddChildView(MakeCardSubtitle(u"Dynamic color scheme"));
    auto* scheme_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    scheme_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    scheme_row->SetBetweenChildSpacing(8);

    const std::string saved_scheme =
        GetAmeliaStringSetting("ash.personalization.color_scheme", "tonal_spot");
    struct SchemeDef {
      const char* key;
      const char16_t* label;
      ash::style::mojom::ColorScheme scheme;
    };
    constexpr std::array<SchemeDef, 4> kSchemes = {{
        {"tonal_spot", u"Tonal Spot", ash::style::mojom::ColorScheme::kTonalSpot},
        {"vibrant", u"Vibrant", ash::style::mojom::ColorScheme::kVibrant},
        {"expressive", u"Expressive", ash::style::mojom::ColorScheme::kExpressive},
        {"neutral", u"Neutral", ash::style::mojom::ColorScheme::kNeutral},
    }};
    for (const SchemeDef& def : kSchemes) {
      const bool active = (saved_scheme == def.key);
      auto* btn = scheme_row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectColorScheme,
                              base::Unretained(this), def.scheme,
                              std::string(def.key),
                              base::UTF16ToUTF8(def.label)),
          def.label,
          active ? ash::PillButton::Type::kPrimaryWithoutIcon
                 : ash::PillButton::Type::kSecondaryWithoutIcon));
      scheme_buttons_.emplace_back(def.key, btn);
    }

    card->AddChildView(MakeRowDivider());
    card->AddChildView(MakeCardSubtitle(u"Static accent color"));
    auto* swatch_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    swatch_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    swatch_row->SetBetweenChildSpacing(10);

    struct SwatchDef {
      SkColor color;
      const char16_t* name;
    };
    constexpr std::array<SwatchDef, 6> kSwatches = {{
        {SkColorSetRGB(0x1a, 0x73, 0xe8), u"Amelia Blue"},
        {SkColorSetRGB(0x00, 0x89, 0x7b), u"Teal"},
        {SkColorSetRGB(0x5c, 0x6b, 0xc0), u"Indigo"},
        {SkColorSetRGB(0xd8, 0x1b, 0x60), u"Rose"},
        {SkColorSetRGB(0xf5, 0x7c, 0x00), u"Amber"},
        {SkColorSetRGB(0x2e, 0x7d, 0x32), u"Emerald"},
    }};
    for (const SwatchDef& sw : kSwatches) {
      swatch_row->AddChildView(std::make_unique<ColorSwatchButton>(
          sw.color, sw.name,
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectStaticColor,
                              base::Unretained(this), sw.color,
                              base::UTF16ToUTF8(sw.name))));
    }
  }

  void BuildWallpaperCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 12));
    card->AddChildView(MakeCardTitle(u"Wallpaper"));

    auto* btn_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    btn_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    btn_row->SetBetweenChildSpacing(8);
    btn_row->SetMainAxisAlignment(views::BoxLayout::MainAxisAlignment::kStart);
    btn_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnChooseWallpaperFile,
                            base::Unretained(this)),
        u"Choose Image...", ash::PillButton::Type::kPrimaryWithoutIcon));

    auto* ctrl_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    ctrl_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    ctrl_row->SetBetweenChildSpacing(8);
    ctrl_row->SetMainAxisAlignment(views::BoxLayout::MainAxisAlignment::kStart);

    constexpr std::array<std::pair<const char*, const char16_t*>, 4> kLayouts =
        {{
            {"fill", u"Fill"},
            {"center", u"Center"},
            {"stretch", u"Stretch"},
            {"tile", u"Tile"},
        }};
    for (const auto& [key, label] : kLayouts) {
      auto* btn = ctrl_row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectLayout,
                              base::Unretained(this), std::string(key)),
          label,
          current_wallpaper_layout_ == key
              ? ash::PillButton::Type::kPrimaryWithoutIcon
              : ash::PillButton::Type::kSecondaryWithoutIcon));
      layout_buttons_.emplace_back(key, btn);
    }

    wallpaper_grid_ =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    wallpaper_grid_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    wallpaper_grid_->SetBetweenChildSpacing(8);

    RefreshWallpaperGallery();
  }

  void BuildTypographyCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 12));

    auto* header_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    header_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    header_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    auto* title = header_row->AddChildView(MakeCardTitle(u"Typography"));
    header_row->SetFlexForView(title, 1);
    header_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnResetTypography,
                            base::Unretained(this)),
        u"Reset to Roboto", ash::PillButton::Type::kSecondaryWithoutIcon));

    const std::string active_font =
        GetAmeliaStringSetting("ash.personalization.ui_font", "Roboto");
    const int active_size =
        GetAmeliaIntSetting("ash.personalization.ui_font_size", 12);

    auto* font_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    font_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    font_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    font_row->SetBetweenChildSpacing(12);
    auto* font_text =
        font_row->AddChildView(std::make_unique<views::BoxLayoutView>());
    font_text->SetOrientation(views::BoxLayout::Orientation::kVertical);
    auto* font_lbl = font_text->AddChildView(
        std::make_unique<views::Label>(u"Interface font"));
    font_lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody1, *font_lbl);
    font_lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    font_text->AddChildView(
        MakeCardSubtitle(u"Applied across Amelia Shell, menus, and apps"));
    font_row->SetFlexForView(font_text, 1);

    std::vector<ui::SimpleComboboxModel::Item> font_items;
    size_t selected_font_idx = 0;
    for (size_t i = 0; i < all_fonts_.size(); ++i) {
      font_items.emplace_back(base::UTF8ToUTF16(all_fonts_[i]));
      if (all_fonts_[i] == active_font) {
        selected_font_idx = i;
      }
    }
    if (font_items.empty()) {
      font_items.emplace_back(u"Roboto");
      all_fonts_.push_back("Roboto");
    }
    auto font_model =
        std::make_unique<ui::SimpleComboboxModel>(std::move(font_items));
    font_model_ = font_model.get();
    font_combobox_ = font_row->AddChildView(
        std::make_unique<ash::Combobox>(std::move(font_model)));
    font_combobox_->SetSelectedIndex(selected_font_idx);
    font_combobox_->SetSelectionChangedCallback(base::BindRepeating(
        &AmeliaPersonalizationPanel::OnFontComboboxChanged,
        base::Unretained(this)));

    card->AddChildView(MakeRowDivider());

    auto* size_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    size_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    size_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    size_row->SetBetweenChildSpacing(12);
    auto* size_text =
        size_row->AddChildView(std::make_unique<views::BoxLayoutView>());
    size_text->SetOrientation(views::BoxLayout::Orientation::kVertical);
    auto* size_lbl =
        size_text->AddChildView(std::make_unique<views::Label>(u"Font size"));
    size_lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody1, *size_lbl);
    size_lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    size_text->AddChildView(
        MakeCardSubtitle(u"Adjust base text scale for the desktop shell"));
    size_row->SetFlexForView(size_text, 1);

    std::vector<ui::SimpleComboboxModel::Item> size_items;
    size_t selected_size_idx = 1;
    for (size_t i = 0; i < kFontSizeOptions.size(); ++i) {
      int px = kFontSizeOptions[i];
      std::u16string label =
          base::UTF8ToUTF16(std::to_string(px) + " px" +
                            (px == 12 ? " (Default)" : ""));
      size_items.emplace_back(std::move(label));
      if (px == active_size) {
        selected_size_idx = i;
      }
    }
    size_combobox_ = size_row->AddChildView(std::make_unique<ash::Combobox>(
        std::make_unique<ui::SimpleComboboxModel>(std::move(size_items))));
    size_combobox_->SetSelectedIndex(selected_size_idx);
    size_combobox_->SetSelectionChangedCallback(base::BindRepeating(
        &AmeliaPersonalizationPanel::OnFontSizeComboboxChanged,
        base::Unretained(this)));

    auto* preview = card->AddChildView(std::make_unique<views::BoxLayoutView>());
    preview->SetOrientation(views::BoxLayout::Orientation::kVertical);
    preview->SetBetweenChildSpacing(4);
    preview->SetInsideBorderInsets(gfx::Insets::VH(12, 14));
    preview->SetBackground(views::CreateRoundedRectBackground(
        cros_tokens::kCrosSysSystemOnBase, 12));

    font_preview_heading_ = preview->AddChildView(std::make_unique<views::Label>(
        u"Amelia Shell — Tiếng Việt & Typography Preview"));
    font_preview_heading_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    font_preview_heading_->SetEnabledColor(cros_tokens::kCrosSysOnSurface);

    font_preview_body_ = preview->AddChildView(std::make_unique<views::Label>(
        u"The quick brown fox jumps over the lazy dog. 0123456789 — ĂÂĐÊÔƠƯ"));
    font_preview_body_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    font_preview_body_->SetMultiLine(true);
    font_preview_body_->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);

    UpdateTypographyPreview();
  }

  void UpdateTypographyPreview() {
    const std::string fam = ash::TypographyProvider::GetUiFontFamily();
    const int sz = ash::TypographyProvider::GetUiFontSize();
    if (font_preview_heading_) {
      font_preview_heading_->SetFontList(gfx::FontList(
          {fam, "Roboto"}, gfx::Font::NORMAL, sz + 3, gfx::Font::Weight::MEDIUM));
    }
    if (font_preview_body_) {
      font_preview_body_->SetFontList(gfx::FontList(
          {fam, "Roboto"}, gfx::Font::NORMAL, sz, gfx::Font::Weight::NORMAL));
    }
  }

  void BuildLauncherLogoCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 10));
    card->AddChildView(MakeCardTitle(u"Launcher Logo"));
    card->AddChildView(MakeCardSubtitle(
        u"Use the Amelia 8-pointed star, choose an icon from your active icon "
        u"theme, or upload SVG/PNG."));

    auto* btn_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    btn_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    btn_row->SetBetweenChildSpacing(8);
    btn_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnUseAmeliaLogo,
                            base::Unretained(this)),
        u"Amelia 8-Star (Default)",
        ash::PillButton::Type::kPrimaryWithoutIcon));
    btn_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnUploadCustomLogo,
                            base::Unretained(this)),
        u"Upload SVG / PNG...", ash::PillButton::Type::kSecondaryWithoutIcon));

    theme_icon_search_ = card->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    theme_icon_search_->SetBackgroundMode(
        ash::SystemTextfield::BackgroundMode::kAlways);
    theme_icon_search_->SetPlaceholderText(
        u"Search icons from active theme (e.g. star, firefox, terminal, files)...");
    theme_icon_search_->set_controller(this);

    theme_icon_list_ =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    theme_icon_list_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    theme_icon_list_->SetBetweenChildSpacing(6);
    RefreshThemeIconGrid("");
  }

  void BuildIconPackCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 10));

    auto* header_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    header_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    header_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    auto* title = header_row->AddChildView(MakeCardTitle(u"Icon Packs"));
    header_row->SetFlexForView(title, 1);

    card->AddChildView(MakeCardSubtitle(
        u"Select an installed icon theme or import a folder / .tar.gz / .tar.xz / .zip archive."));

    auto* pack_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    pack_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    pack_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    pack_row->SetBetweenChildSpacing(8);

    auto pack_model =
        std::make_unique<ui::SimpleComboboxModel>(
            std::vector<ui::SimpleComboboxModel::Item>{});
    icon_pack_model_ = pack_model.get();
    icon_pack_combobox_ = pack_row->AddChildView(
        std::make_unique<ash::Combobox>(std::move(pack_model)));
    icon_pack_combobox_->SetSelectionChangedCallback(base::BindRepeating(
        &AmeliaPersonalizationPanel::OnIconPackComboboxChanged,
        base::Unretained(this)));
    pack_row->SetFlexForView(icon_pack_combobox_, 1);

    pack_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnImportIconPack,
                            base::Unretained(this)),
        u"Import...", ash::PillButton::Type::kSecondaryWithoutIcon));

    auto remove_button = std::make_unique<ash::PillButton>(
        base::BindRepeating(
            &AmeliaPersonalizationPanel::OnRemoveSelectedIconPack,
            base::Unretained(this)),
        u"Remove", ash::PillButton::Type::kAlertWithoutIcon);
    remove_button->SetEnabled(false);
    remove_icon_pack_button_ = pack_row->AddChildView(std::move(remove_button));

    RefreshIconPackList();
  }

  void OnDarkModeToggled() {
    if (auto* dl = ash::DarkLightModeControllerImpl::Get()) {
      const bool target = dark_switch_->GetIsOn();
      dl->SetAutoScheduleEnabled(false);
      if (dl->IsDarkModeEnabled() != target) {
        dl->ToggleColorMode();
      }
      SetAmeliaBoolSetting("ash.personalization.dark_mode", target);
      NotifyThemeOrFontChanged();
      SetStatus(target ? "Dark theme enabled." : "Light theme enabled.");
    }
  }

  void OnFontsLoaded(std::vector<std::string> fonts) {
    if (fonts.empty()) {
      fonts.push_back("Roboto");
    }
    all_fonts_ = std::move(fonts);
    if (!font_model_ || !font_combobox_) {
      return;
    }
    const std::string active_font =
        GetAmeliaStringSetting("ash.personalization.ui_font", "Roboto");
    std::vector<ui::SimpleComboboxModel::Item> items;
    items.reserve(all_fonts_.size());
    size_t selected_idx = 0;
    for (size_t i = 0; i < all_fonts_.size(); ++i) {
      items.emplace_back(base::UTF8ToUTF16(all_fonts_[i]));
      if (all_fonts_[i] == active_font) {
        selected_idx = i;
      }
    }
    font_model_->UpdateItemList(std::move(items));
    font_combobox_->SetSelectedIndex(selected_idx);
  }

  void OnSelectColorScheme(ash::style::mojom::ColorScheme scheme,
                           const std::string& key,
                           const std::string& label) {
    if (ash::Shell::HasInstance() &&
        ash::Shell::Get()->color_palette_controller()) {
      ash::Shell::Get()->color_palette_controller()->SetColorScheme(
          scheme, callbacks_.account_id, base::DoNothing());
      SetAmeliaStringSetting("ash.personalization.color_scheme", key);
      for (const auto& [btn_key, btn] : scheme_buttons_) {
        if (btn) {
          btn->SetPillButtonType(
              btn_key == key
                  ? ash::PillButton::Type::kPrimaryWithoutIcon
                  : ash::PillButton::Type::kSecondaryWithoutIcon);
        }
      }
      NotifyThemeOrFontChanged();
      SetStatus("Applied Material You scheme: " + label);
    }
  }

  void OnSelectStaticColor(SkColor color, const std::string& name) {
    if (ash::Shell::HasInstance() &&
        ash::Shell::Get()->color_palette_controller()) {
      ash::Shell::Get()->color_palette_controller()->SetStaticColor(
          color, callbacks_.account_id, base::DoNothing());
      std::string hex = base::StringPrintf("%02x%02x%02x", SkColorGetR(color),
                                           SkColorGetG(color),
                                           SkColorGetB(color));
      SetAmeliaStringSetting("ash.personalization.color_scheme", "static");
      SetAmeliaStringSetting("ash.personalization.static_color", hex);
      for (const auto& [btn_key, btn] : scheme_buttons_) {
        if (btn) {
          btn->SetPillButtonType(ash::PillButton::Type::kSecondaryWithoutIcon);
        }
      }
      SetStatus("Applied static accent: " + name);
      NotifyThemeOrFontChanged();
    }
  }

  void OnFontComboboxChanged() {
    if (!font_combobox_) {
      return;
    }
    auto idx = font_combobox_->GetSelectedIndex();
    if (!idx || *idx >= all_fonts_.size()) {
      return;
    }
    const std::string& family = all_fonts_[*idx];
    const int size = ash::TypographyProvider::GetUiFontSize();
    SetAmeliaStringSetting("ash.personalization.ui_font", family);
    ash::TypographyProvider::SetUiFont(family, size);
    NotifyThemeOrFontChanged();
    SetStatus("System font updated to: " + family);
  }

  void OnFontSizeComboboxChanged() {
    if (!size_combobox_) {
      return;
    }
    auto idx = size_combobox_->GetSelectedIndex();
    if (!idx || *idx >= kFontSizeOptions.size()) {
      return;
    }
    const int size = kFontSizeOptions[*idx];
    const std::string family = ash::TypographyProvider::GetUiFontFamily();
    SetAmeliaIntSetting("ash.personalization.ui_font_size", size);
    ash::TypographyProvider::SetUiFont(family, size);
    NotifyThemeOrFontChanged();
    SetStatus("Font size set to: " + std::to_string(size) + " px");
  }

  void OnResetTypography() {
    SetAmeliaStringSetting("ash.personalization.ui_font", "Roboto");
    SetAmeliaIntSetting("ash.personalization.ui_font_size", 12);
    ash::TypographyProvider::SetUiFont("Roboto", 12);
    if (font_combobox_) {
      font_combobox_->SelectValue(u"Roboto");
    }
    if (size_combobox_) {
      size_combobox_->SetSelectedIndex(1);
    }
    NotifyThemeOrFontChanged();
    SetStatus("Restored default typography (Roboto, 12 px).");
  }

  void OnChooseWallpaperFile() {
    AmeliaFilePickerOptions opts;
    opts.title = u"Choose Wallpaper Image";
    opts.mode = AmeliaFilePickerMode::kOpenFile;
    opts.allowed_extensions = {".png", ".jpg", ".jpeg", ".webp", ".bmp"};
    ShowAmeliaFilePicker(
        opts, base::BindOnce(&AmeliaPersonalizationPanel::ApplyWallpaperChoice,
                             weak_factory_.GetWeakPtr()));
  }

  void ApplyWallpaperChoice(const base::FilePath& path) {
    if (path.empty()) {
      return;
    }
    if (WriteAmeliaWallpaperConfig(path, current_wallpaper_layout_)) {
      current_wallpaper_path_ = path.value();
      NotifyWallpaperChanged();
      RefreshWallpaperGallery();
      SetStatus("Applied wallpaper: " + path.BaseName().value());
    }
  }

  void OnSelectLayout(const std::string& layout) {
    current_wallpaper_layout_ = layout;
    for (const auto& [btn_key, btn] : layout_buttons_) {
      if (btn) {
        btn->SetPillButtonType(
            btn_key == layout
                ? ash::PillButton::Type::kPrimaryWithoutIcon
                : ash::PillButton::Type::kSecondaryWithoutIcon);
      }
    }
    if (!current_wallpaper_path_.empty()) {
      WriteAmeliaWallpaperConfig(base::FilePath(current_wallpaper_path_),
                                 layout);
      NotifyWallpaperChanged();
    }
    SetStatus("Wallpaper layout set to: " + layout);
  }

  size_t ComputeWallpaperColumns() const {
    const int avail = width() > 0 ? width() - 32 : 660;
    return std::max<size_t>(1, static_cast<size_t>((avail + 8) / (152 + 8)));
  }

  size_t ComputeThemeIconColumns() const {
    const int avail = width() > 0 ? width() - 32 : 660;
    return std::max<size_t>(1, static_cast<size_t>((avail + 8) / (196 + 8)));
  }

  void RefreshWallpaperGallery() {
    if (!wallpaper_grid_) {
      return;
    }
    const uint64_t gen = ++wallpaper_generation_;
    wallpaper_grid_->RemoveAllChildViews();
    wallpaper_grid_->AddChildView(MakeCardSubtitle(u"Loading wallpapers..."));
    io_runner_->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(&DiscoverAvailableWallpapers,
                       base::FilePath(current_wallpaper_path_), 24),
        base::BindOnce(&AmeliaPersonalizationPanel::OnWallpapersLoaded,
                       weak_factory_.GetWeakPtr(), gen));
  }

  void OnWallpapersLoaded(uint64_t gen, std::vector<base::FilePath> walls) {
    if (gen != wallpaper_generation_ || !wallpaper_grid_) {
      return;
    }
    loaded_wallpapers_ = std::move(walls);
    wallpaper_columns_ = ComputeWallpaperColumns();
    RenderWallpaperGrid();
  }

  void RenderWallpaperGrid() {
    if (!wallpaper_grid_) {
      return;
    }
    wallpaper_grid_->RemoveAllChildViews();
    if (loaded_wallpapers_.empty()) {
      wallpaper_grid_->AddChildView(MakeCardSubtitle(
          u"No wallpapers found in ~/Pictures or /usr/share/backgrounds."));
      wallpaper_grid_->InvalidateLayout();
      return;
    }
    const size_t cols = std::max<size_t>(1, wallpaper_columns_);
    views::BoxLayoutView* row = nullptr;
    for (size_t i = 0; i < loaded_wallpapers_.size(); ++i) {
      const base::FilePath& wp = loaded_wallpapers_[i];
      if (i % cols == 0) {
        row = wallpaper_grid_->AddChildView(
            std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(8);
      }
      const bool selected = (wp.value() == current_wallpaper_path_);
      auto* tile = row->AddChildView(std::make_unique<WallpaperTileButton>(
          base::UTF8ToUTF16(wp.BaseName().value()), selected,
          base::BindRepeating(&AmeliaPersonalizationPanel::ApplyWallpaperChoice,
                              weak_factory_.GetWeakPtr(), wp)));
      auto tracker = std::make_unique<views::ViewTracker>(tile);
      io_runner_->PostTaskAndReplyWithResult(
          FROM_HERE,
          base::BindOnce(
              [](const base::FilePath& file) {
                SkBitmap bmp = DecodeImageViaGdkPixbuf(file, 0, 240);
                if (bmp.drawsNothing()) {
                  return gfx::ImageSkia();
                }
                gfx::ImageSkia raw = gfx::ImageSkia::CreateFrom1xBitmap(bmp);
                return gfx::ImageSkiaOperations::CreateResizedImage(
                    raw, skia::ImageOperations::RESIZE_GOOD,
                    gfx::Size(140, 80));
              },
              wp),
          base::BindOnce(
              [](std::unique_ptr<views::ViewTracker> vt, gfx::ImageSkia img) {
                if (views::View* v = vt->view()) {
                  static_cast<WallpaperTileButton*>(v)->SetThumbnail(img);
                }
              },
              std::move(tracker)));
    }
    wallpaper_grid_->InvalidateLayout();
  }

  void OnUseAmeliaLogo() {
    SetLauncherLogoAmelia();
    SetStatus("Restored default Amelia 8-pointed star logo.");
  }

  void OnUploadCustomLogo() {
    AmeliaFilePickerOptions opts;
    opts.title = u"Upload Custom Launcher Logo";
    opts.mode = AmeliaFilePickerMode::kOpenFile;
    opts.allowed_extensions = {".svg", ".png", ".webp", ".jpg", ".jpeg"};
    ShowAmeliaFilePicker(
        opts,
        base::BindOnce(&AmeliaPersonalizationPanel::OnCustomLogoPicked,
                       weak_factory_.GetWeakPtr()));
  }

  void OnCustomLogoPicked(const base::FilePath& path) {
    if (path.empty()) {
      return;
    }
    std::string err;
    if (ImportCustomLauncherLogo(path, &err)) {
      SetStatus("Applied custom launcher logo: " + path.BaseName().value());
    } else {
      SetStatus("Logo upload failed: " + err);
    }
  }

  void OnSelectThemeLogo(const std::string& name) {
    if (SetLauncherLogoThemeIcon(name)) {
      SetStatus("Launcher logo set to theme icon: " + name);
    } else {
      SetStatus("Could not load theme icon: " + name);
    }
  }

  void RefreshThemeIconGrid(const std::string& query) {
    if (!theme_icon_list_) {
      return;
    }
    const uint64_t gen = ++theme_icon_generation_;
    theme_icon_list_->RemoveAllChildViews();
    theme_icon_list_->AddChildView(MakeCardSubtitle(u"Searching icons..."));
    io_runner_->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ListThemeIcons, query, 18),
        base::BindOnce(&AmeliaPersonalizationPanel::OnThemeIconsLoaded,
                       weak_factory_.GetWeakPtr(), gen));
  }

  void OnThemeIconsLoaded(uint64_t gen,
                          std::vector<ThemeIconEntry> icons) {
    if (gen != theme_icon_generation_ || !theme_icon_list_) {
      return;
    }
    loaded_theme_icons_ = std::move(icons);
    theme_icon_columns_ = ComputeThemeIconColumns();
    RenderThemeIconGrid();
  }

  void RenderThemeIconGrid() {
    if (!theme_icon_list_) {
      return;
    }
    theme_icon_list_->RemoveAllChildViews();
    if (loaded_theme_icons_.empty()) {
      theme_icon_list_->AddChildView(MakeCardSubtitle(
          u"No matching icons found in active icon theme."));
      theme_icon_list_->InvalidateLayout();
      return;
    }
    const size_t cols = std::max<size_t>(1, theme_icon_columns_);
    views::BoxLayoutView* row = nullptr;
    for (size_t i = 0; i < loaded_theme_icons_.size(); ++i) {
      if (i % cols == 0) {
        row = theme_icon_list_->AddChildView(
            std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(8);
      }
      auto* tile = row->AddChildView(std::make_unique<ThemeIconTileButton>(
          base::UTF8ToUTF16(loaded_theme_icons_[i].name),
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectThemeLogo,
                              base::Unretained(this),
                              loaded_theme_icons_[i].name)));
      auto tracker = std::make_unique<views::ViewTracker>(tile);
      io_runner_->PostTaskAndReplyWithResult(
          FROM_HERE,
          base::BindOnce(
              [](const base::FilePath& file) {
                SkBitmap bmp = DecodeImageViaGdkPixbuf(file, 22, 22);
                if (bmp.drawsNothing()) {
                  return gfx::ImageSkia();
                }
                return gfx::ImageSkia::CreateFrom1xBitmap(bmp);
              },
              loaded_theme_icons_[i].path),
          base::BindOnce(
              [](std::unique_ptr<views::ViewTracker> vt, gfx::ImageSkia img) {
                if (views::View* v = vt->view()) {
                  static_cast<ThemeIconTileButton*>(v)->SetIconImage(img);
                }
              },
              std::move(tracker)));
    }
    theme_icon_list_->InvalidateLayout();
  }

  void OnImportIconPack() {
    AmeliaFilePickerOptions opts;
    opts.title = u"Import Icon Pack (Folder or Archive)";
    opts.mode = AmeliaFilePickerMode::kOpenFileOrDirectory;
    opts.allowed_extensions = {".tar.gz", ".tgz", ".tar.xz", ".tar.bz2",
                               ".tar", ".zip"};
    ShowAmeliaFilePicker(
        opts, base::BindOnce(&AmeliaPersonalizationPanel::OnIconPackPicked,
                             weak_factory_.GetWeakPtr()));
  }

  void OnIconPackPicked(const base::FilePath& path) {
    if (path.empty()) {
      return;
    }
    SetStatus("Importing icon pack...");
    struct ImportResult {
      bool ok = false;
      std::string installed_name;
      std::string error;
    };
    io_runner_->PostTaskAndReplyWithResult(
        FROM_HERE,
        base::BindOnce(
            [](const base::FilePath& src) {
              ImportResult res;
              res.ok = ImportIconPackFromPath(src, &res.installed_name,
                                              &res.error);
              return res;
            },
            path),
        base::BindOnce(
            [](base::WeakPtr<AmeliaPersonalizationPanel> self,
               ImportResult res) {
              if (!self) {
                return;
              }
              if (res.ok) {
                self->OnSelectIconPack(res.installed_name);
                self->SetStatus("Imported and activated icon pack: " +
                                res.installed_name);
              } else {
                self->SetStatus("Icon pack import failed: " + res.error);
              }
            },
            weak_factory_.GetWeakPtr()));
  }

  void OnIconPackComboboxChanged() {
    if (!icon_pack_combobox_) {
      return;
    }
    UpdateRemoveIconPackButton();
    const std::optional<size_t> idx = icon_pack_combobox_->GetSelectedIndex();
    if (!idx || *idx >= icon_packs_.size()) {
      return;
    }
    const std::string& dir_name = icon_packs_[*idx].dir_name;
    if (dir_name == active_icon_pack_) {
      return;
    }
    OnSelectIconPack(dir_name);
  }

  void OnRemoveSelectedIconPack() {
    if (!icon_pack_combobox_) {
      return;
    }
    const std::optional<size_t> idx = icon_pack_combobox_->GetSelectedIndex();
    if (!idx || *idx >= icon_packs_.size()) {
      return;
    }
    OnRemoveIconPack(icon_packs_[*idx].dir_name);
  }

  void UpdateRemoveIconPackButton() {
    if (!remove_icon_pack_button_ || !icon_pack_combobox_) {
      return;
    }
    const std::optional<size_t> idx = icon_pack_combobox_->GetSelectedIndex();
    const bool can_remove =
        idx && *idx < icon_packs_.size() && icon_packs_[*idx].is_user_installed;
    remove_icon_pack_button_->SetEnabled(can_remove);
  }

  void OnSelectIconPack(const std::string& dir_name) {
    active_icon_pack_ = dir_name;
    SetAmeliaStringSetting("ash.personalization.icon_theme", dir_name);
    NotifyThemeOrFontChanged();
    NotifyIconsChanged();
    RefreshIconPackList();
    SetStatus("Active icon theme: " + dir_name);
  }

  void OnRemoveIconPack(const std::string& dir_name) {
    std::string err;
    if (RemoveUserIconPack(dir_name, &err)) {
      if (GetAmeliaStringSetting("ash.personalization.icon_theme", "") ==
          dir_name) {
        active_icon_pack_ = "Amelia-Icons";
        SetAmeliaStringSetting("ash.personalization.icon_theme",
                               "Amelia-Icons");
        NotifyThemeOrFontChanged();
        NotifyIconsChanged();
      }
      RefreshIconPackList();
      SetStatus("Removed icon pack: " + dir_name);
    } else {
      SetStatus("Failed to remove icon pack: " + err);
    }
  }

  void RefreshIconPackList() {
    if (!icon_pack_combobox_ || !icon_pack_model_) {
      return;
    }
    const uint64_t gen = ++icon_pack_generation_;
    io_runner_->PostTaskAndReplyWithResult(
        FROM_HERE, base::BindOnce(&ListInstalledIconPacks),
        base::BindOnce(&AmeliaPersonalizationPanel::OnIconPacksLoaded,
                       weak_factory_.GetWeakPtr(), gen));
  }

  void OnIconPacksLoaded(uint64_t gen, std::vector<IconPackInfo> packs) {
    if (gen != icon_pack_generation_ || !icon_pack_combobox_ ||
        !icon_pack_model_) {
      return;
    }
    icon_packs_ = std::move(packs);
    const std::string active = GetAmeliaStringSetting(
        "ash.personalization.icon_theme", "Amelia-Icons");
    active_icon_pack_ = active;
    std::vector<ui::SimpleComboboxModel::Item> items;
    items.reserve(icon_packs_.size());
    std::optional<size_t> selected_idx;
    for (size_t i = 0; i < icon_packs_.size(); ++i) {
      const IconPackInfo& pack = icon_packs_[i];
      std::string title_str = pack.display_name;
      if (pack.is_user_installed) {
        title_str += " (User)";
      }
      items.emplace_back(base::UTF8ToUTF16(title_str));
      if (pack.dir_name == active) {
        selected_idx = i;
      }
    }
    icon_pack_model_->UpdateItemList(std::move(items));
    if (!selected_idx && !icon_packs_.empty()) {
      selected_idx = 0;
    }
    icon_pack_combobox_->SetSelectedIndex(selected_idx);
    UpdateRemoveIconPackButton();
  }

  PersonalizationCallbacks callbacks_;
  scoped_refptr<base::SequencedTaskRunner> io_runner_;
  base::OneShotTimer theme_icon_search_timer_;
  uint64_t wallpaper_generation_ = 0;
  uint64_t theme_icon_generation_ = 0;
  uint64_t icon_pack_generation_ = 0;
  std::string current_wallpaper_path_;
  std::string current_wallpaper_layout_ = "fill";
  size_t wallpaper_columns_ = 3;
  size_t theme_icon_columns_ = 2;
  std::vector<base::FilePath> loaded_wallpapers_;
  std::vector<ThemeIconEntry> loaded_theme_icons_;
  std::vector<std::string> all_fonts_;
  std::vector<std::pair<std::string, raw_ptr<ash::PillButton>>> scheme_buttons_;
  std::vector<std::pair<std::string, raw_ptr<ash::PillButton>>> layout_buttons_;
  std::vector<IconPackInfo> icon_packs_;
  std::string active_icon_pack_ = "Amelia-Icons";
  raw_ptr<ui::SimpleComboboxModel> icon_pack_model_ = nullptr;
  raw_ptr<ash::Combobox> icon_pack_combobox_ = nullptr;
  raw_ptr<ash::PillButton> remove_icon_pack_button_ = nullptr;
  raw_ptr<ui::SimpleComboboxModel> font_model_ = nullptr;
  raw_ptr<views::Label> status_label_ = nullptr;
  raw_ptr<ash::Switch> dark_switch_ = nullptr;
  raw_ptr<views::BoxLayoutView> wallpaper_grid_ = nullptr;
  raw_ptr<ash::SystemTextfield> theme_icon_search_ = nullptr;
  raw_ptr<views::BoxLayoutView> theme_icon_list_ = nullptr;
  raw_ptr<ash::Combobox> font_combobox_ = nullptr;
  raw_ptr<ash::Combobox> size_combobox_ = nullptr;
  raw_ptr<views::Label> font_preview_heading_ = nullptr;
  raw_ptr<views::Label> font_preview_body_ = nullptr;
  base::WeakPtrFactory<AmeliaPersonalizationPanel> weak_factory_{this};
};

BEGIN_METADATA(AmeliaPersonalizationPanel)
END_METADATA

class AmeliaPersonalizationWindowDelegate final : public views::WidgetDelegate,
                                                  public views::View {
  METADATA_HEADER(AmeliaPersonalizationWindowDelegate, views::View)

 public:
  views::Widget* GetWidget() override { return views::View::GetWidget(); }
  const views::Widget* GetWidget() const override {
    return views::View::GetWidget();
  }
  views::View* GetContentsView() override { return this; }
  explicit AmeliaPersonalizationWindowDelegate(
      const PersonalizationCallbacks& callbacks) {
    SetTitle(u"Wallpaper & Style");
    SetCanResize(true);
    SetCanMaximize(true);
    SetCanMinimize(true);
    SetHasWindowSizeControls(true);
    SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));
    SetLayoutManager(std::make_unique<views::FillLayout>());

    auto* scroll = AddChildView(std::make_unique<views::ScrollView>(
        views::ScrollView::ScrollWithLayers::kEnabled));
    scroll->SetBackgroundColor(std::nullopt);
    scroll->SetHorizontalScrollBarMode(
        views::ScrollView::ScrollBarMode::kDisabled);
    scroll->ClipHeightTo(0, 10000);
    auto* wrapper = scroll->SetContents(std::make_unique<views::BoxLayoutView>());
    wrapper->SetOrientation(views::BoxLayout::Orientation::kVertical);
    wrapper->SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(16, 24)));
    wrapper->AddChildView(CreateAmeliaPersonalizationPanel(callbacks));
    g_personalization_view = this;
  }

  ~AmeliaPersonalizationWindowDelegate() override {
    if (g_personalization_view == this) {
      g_personalization_view = nullptr;
      g_personalization_widget = nullptr;
    }
  }

  void WindowClosing() override {
    if (g_personalization_view == this) {
      g_personalization_view = nullptr;
      g_personalization_widget = nullptr;
    }
  }

  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override {
    return gfx::Size(860, 660);
  }

  gfx::Size GetMinimumSize() const override { return gfx::Size(640, 480); }
};

BEGIN_METADATA(AmeliaPersonalizationWindowDelegate)
END_METADATA

class StoreWidgetTracker final : public views::WidgetObserver {
 public:
  explicit StoreWidgetTracker(views::Widget* widget) : widget_(widget) {
    if (widget_) {
      widget_->AddObserver(this);
    }
  }

  ~StoreWidgetTracker() override {
    if (widget_) {
      widget_->RemoveObserver(this);
    }
  }

  void OnWidgetDestroyed(views::Widget* widget) override {
    if (widget == widget_) {
      widget_->RemoveObserver(this);
      widget_ = nullptr;
    }
    if (g_store_widget == widget) {
      g_store_widget = nullptr;
      g_store_view = nullptr;
    }
    delete this;
  }

 private:
  raw_ptr<views::Widget> widget_ = nullptr;
};

}

PersonalizationCallbacks::PersonalizationCallbacks() = default;
PersonalizationCallbacks::PersonalizationCallbacks(
    const PersonalizationCallbacks&) = default;
PersonalizationCallbacks& PersonalizationCallbacks::operator=(
    const PersonalizationCallbacks&) = default;
PersonalizationCallbacks::~PersonalizationCallbacks() = default;

std::unique_ptr<views::View> CreateAmeliaPersonalizationPanel(
    const PersonalizationCallbacks& callbacks) {
  return std::make_unique<AmeliaPersonalizationPanel>(callbacks);
}

void ShowAmeliaPersonalizationWindow(
    const PersonalizationCallbacks& callbacks) {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  if (g_personalization_widget && !g_personalization_widget->IsClosed()) {
    g_personalization_widget->Show();
    g_personalization_widget->Activate();
    return;
  }
  auto* delegate = new AmeliaPersonalizationWindowDelegate(callbacks);
  g_personalization_widget = views::Widget::CreateWindowWithContext(
      delegate, ash::Shell::GetPrimaryRootWindow(),
      gfx::Rect(120, 60, 860, 660));
  if (aura::Window* win = g_personalization_widget->GetNativeWindow()) {
    win->SetProperty(ash::kAppIDKey, std::string("amelia-wallpaper.desktop"));
  }
  g_personalization_widget->Show();
}

void ShowAmeliaStoreWindow(const std::string& initial_app_id) {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  if (g_store_widget && !g_store_widget->IsClosed()) {
    if (g_store_view && !initial_app_id.empty()) {
      g_store_view->OpenAppById(initial_app_id);
    }
    g_store_widget->Show();
    g_store_widget->Activate();
    return;
  }
  auto* store_view = new ash::amelia_store::AmeliaStoreView(initial_app_id);
  g_store_view = store_view;
  g_store_widget = views::Widget::CreateWindowWithContext(
      store_view, ash::Shell::GetPrimaryRootWindow(),
      gfx::Rect(80, 40, 1120, 720));
  if (aura::Window* win = g_store_widget->GetNativeWindow()) {
    win->SetProperty(ash::kAppIDKey, std::string("amelia-store.desktop"));
  }
  new StoreWidgetTracker(g_store_widget);
  g_store_widget->Show();
}

}
