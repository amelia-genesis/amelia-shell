#include "ash/amelia_shell/amelia_personalization_window.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_file_picker.h"
#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_store/store_window.h"
#include "ash/shell.h"
#include "ash/style/color_palette_controller.h"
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
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/canvas.h"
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
    SetPreferredSize(gfx::Size(168, 122));
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(6), 4));
    SetBackground(views::CreateRoundedRectBackground(
        selected ? cros_tokens::kCrosSysPrimaryContainer
                 : cros_tokens::kCrosSysSystemOnBase,
        12));
    thumb_ = AddChildView(std::make_unique<views::ImageView>());
    thumb_->SetImageSize(gfx::Size(156, 88));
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

class AmeliaPersonalizationPanel final : public views::View,
                                         public views::TextfieldController {
  METADATA_HEADER(AmeliaPersonalizationPanel, views::View)

 public:
  explicit AmeliaPersonalizationPanel(const PersonalizationCallbacks& callbacks)
      : callbacks_(callbacks) {
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(8, 8), 16));

    ReadAmeliaWallpaperConfig(&current_wallpaper_path_,
                              &current_wallpaper_layout_);
    BuildStatusBanner();
    BuildThemeCard();
    BuildWallpaperCard();
    BuildLauncherLogoCard();
    BuildIconPackCard();
    BuildFontCard();
  }

  ~AmeliaPersonalizationPanel() override = default;

  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override {
    if (sender == papirus_search_) {
      RefreshPapirusGrid(base::UTF16ToUTF8(new_contents));
    } else if (sender == font_search_) {
      RefreshFontList(base::UTF16ToUTF8(new_contents));
    }
  }

 private:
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

  void BuildStatusBanner() {
    status_label_ = AddChildView(MakeCardSubtitle(
        u"Changes apply live across Amelia Shell without affecting GNOME."));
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
    dark_text->AddChildView(MakeCardSubtitle(u"Dark theme"));
    dark_row->SetFlexForView(dark_text, 1);

    dark_switch_ = dark_row->AddChildView(std::make_unique<ash::Switch>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnDarkModeToggled,
                            base::Unretained(this))));
    auto* dl = ash::DarkLightModeControllerImpl::Get();
    dark_switch_->SetIsOn(dl ? dl->IsDarkModeEnabled() : true);

    card->AddChildView(MakeCardSubtitle(u"Dynamic color scheme"));
    auto* scheme_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    scheme_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    scheme_row->SetBetweenChildSpacing(8);

    struct SchemeDef {
      const char16_t* label;
      ash::style::mojom::ColorScheme scheme;
    };
    constexpr std::array<SchemeDef, 4> kSchemes = {{
        {u"Tonal Spot", ash::style::mojom::ColorScheme::kTonalSpot},
        {u"Vibrant", ash::style::mojom::ColorScheme::kVibrant},
        {u"Expressive", ash::style::mojom::ColorScheme::kExpressive},
        {u"Neutral", ash::style::mojom::ColorScheme::kNeutral},
    }};
    for (const SchemeDef& def : kSchemes) {
      scheme_row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectColorScheme,
                              base::Unretained(this), def.scheme,
                              base::UTF16ToUTF8(def.label)),
          def.label, ash::PillButton::Type::kSecondaryWithoutIcon));
    }

    card->AddChildView(MakeCardSubtitle(u"Static accent colors"));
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

    auto* ctrl_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    ctrl_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    ctrl_row->SetBetweenChildSpacing(8);
    ctrl_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnChooseWallpaperFile,
                            base::Unretained(this)),
        u"Choose Image...", ash::PillButton::Type::kPrimaryWithoutIcon));

    constexpr std::array<std::pair<const char*, const char16_t*>, 4> kLayouts =
        {{
            {"fill", u"Fill"},
            {"center", u"Center"},
            {"stretch", u"Stretch"},
            {"tile", u"Tile"},
        }};
    for (const auto& [key, label] : kLayouts) {
      ctrl_row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectLayout,
                              base::Unretained(this), std::string(key)),
          label,
          current_wallpaper_layout_ == key
              ? ash::PillButton::Type::kPrimaryWithoutIcon
              : ash::PillButton::Type::kSecondaryWithoutIcon));
    }

    wallpaper_grid_ =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    wallpaper_grid_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    wallpaper_grid_->SetBetweenChildSpacing(8);

    RefreshWallpaperGallery();
  }

  void BuildLauncherLogoCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 10));
    card->AddChildView(MakeCardTitle(u"Launcher Logo"));
    card->AddChildView(MakeCardSubtitle(
        u"Choose the Amelia 8-pointed star, pick any Papirus icon, or upload SVG/PNG."));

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

    papirus_search_ = card->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    papirus_search_->SetPlaceholderText(
        u"Search Papirus icon library (e.g. star, firefox, linux, terminal)...");
    papirus_search_->set_controller(this);

    papirus_list_ =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    papirus_list_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    papirus_list_->SetBetweenChildSpacing(6);
    RefreshPapirusGrid("");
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
    header_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnImportIconPack,
                            base::Unretained(this)),
        u"Import Icon Pack...", ash::PillButton::Type::kPrimaryWithoutIcon));

    card->AddChildView(MakeCardSubtitle(
        u"Select an installed icon theme or import a folder / .tar.gz / .tar.xz / .zip archive."));

    icon_pack_list_ =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    icon_pack_list_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    icon_pack_list_->SetBetweenChildSpacing(6);
    RefreshIconPackList();
  }

  void BuildFontCard() {
    auto* card = AddChildView(std::make_unique<ash::RoundedContainer>(
        ash::RoundedContainer::Behavior::kAllRounded));
    card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 10));

    auto* header_row =
        card->AddChildView(std::make_unique<views::BoxLayoutView>());
    header_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    header_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    auto* title = header_row->AddChildView(MakeCardTitle(u"System Font"));
    header_row->SetFlexForView(title, 1);
    header_row->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectUiFont,
                            base::Unretained(this), std::string("Roboto")),
        u"Reset to Roboto", ash::PillButton::Type::kSecondaryWithoutIcon));

    card->AddChildView(MakeCardSubtitle(
        u"Enforced across Ash UI and all apps inside Amelia via isolated Fontconfig."));

    font_search_ = card->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    font_search_->SetPlaceholderText(u"Filter installed fonts...");
    font_search_->set_controller(this);

    font_list_ = card->AddChildView(std::make_unique<views::BoxLayoutView>());
    font_list_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    font_list_->SetBetweenChildSpacing(6);
    all_fonts_ = ListInstalledUiFonts();
    RefreshFontList("");
  }

  void OnDarkModeToggled() {
    if (auto* dl = ash::DarkLightModeControllerImpl::Get()) {
      const bool target = dark_switch_->GetIsOn();
      if (dl->IsDarkModeEnabled() != target) {
        dl->ToggleColorMode();
      }
      SetAmeliaBoolSetting("ash.personalization.dark_mode", target);
      NotifyThemeOrFontChanged();
      SetStatus(target ? "Dark theme enabled." : "Light theme enabled.");
    }
  }

  void OnSelectColorScheme(ash::style::mojom::ColorScheme scheme,
                           const std::string& label) {
    if (ash::Shell::HasInstance() &&
        ash::Shell::Get()->color_palette_controller()) {
      ash::Shell::Get()->color_palette_controller()->SetColorScheme(
          scheme, callbacks_.account_id, base::DoNothing());
      SetAmeliaStringSetting("ash.personalization.color_scheme", label);
      NotifyThemeOrFontChanged();
      SetStatus("Applied Material You scheme: " + label);
    }
  }

  void OnSelectStaticColor(SkColor color, const std::string& name) {
    if (ash::Shell::HasInstance() &&
        ash::Shell::Get()->color_palette_controller()) {
      ash::Shell::Get()->color_palette_controller()->SetStaticColor(
          color, callbacks_.account_id, base::DoNothing());
      SetStatus("Applied static accent: " + name);
      NotifyThemeOrFontChanged();
    }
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
    if (!current_wallpaper_path_.empty()) {
      WriteAmeliaWallpaperConfig(base::FilePath(current_wallpaper_path_),
                                 layout);
      NotifyWallpaperChanged();
    }
    SetStatus("Wallpaper layout set to: " + layout);
  }

  void RefreshWallpaperGallery() {
    if (!wallpaper_grid_) {
      return;
    }
    wallpaper_grid_->RemoveAllChildViews();
    std::vector<base::FilePath> walls = DiscoverAvailableWallpapers(
        base::FilePath(current_wallpaper_path_), 24);
    if (walls.empty()) {
      wallpaper_grid_->AddChildView(MakeCardSubtitle(
          u"No wallpapers found in ~/Pictures or /usr/share/backgrounds."));
      return;
    }
    views::BoxLayoutView* row = nullptr;
    for (size_t i = 0; i < walls.size(); ++i) {
      const base::FilePath& wp = walls[i];
      if (i % 4 == 0) {
        row = wallpaper_grid_->AddChildView(
            std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(8);
      }
      const bool selected = (wp.value() == current_wallpaper_path_);
      auto* tile = row->AddChildView(std::make_unique<WallpaperTileButton>(
              base::UTF8ToUTF16(wp.BaseName().value()), selected,
              base::BindRepeating(
                  &AmeliaPersonalizationPanel::ApplyWallpaperChoice,
                  weak_factory_.GetWeakPtr(), wp)));
      auto tracker = std::make_unique<views::ViewTracker>(tile);
      base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
          base::BindOnce(
              [](const base::FilePath& file) {
                SkBitmap bmp = DecodeImageViaGdkPixbuf(file, 0, 240);
                if (bmp.drawsNothing()) {
                  return gfx::ImageSkia();
                }
                gfx::ImageSkia raw = gfx::ImageSkia::CreateFrom1xBitmap(bmp);
                return gfx::ImageSkiaOperations::CreateResizedImage(
                    raw, skia::ImageOperations::RESIZE_GOOD,
                    gfx::Size(156, 88));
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

  void OnSelectPapirusLogo(const std::string& name) {
    if (SetLauncherLogoPapirus(name)) {
      SetStatus("Launcher logo set to Papirus icon: " + name);
    } else {
      SetStatus("Could not load Papirus icon: " + name);
    }
  }

  void RefreshPapirusGrid(const std::string& query) {
    if (!papirus_list_) {
      return;
    }
    papirus_list_->RemoveAllChildViews();
    std::vector<PapirusIconEntry> icons = ListPapirusIcons(query, 24);
    if (icons.empty()) {
      papirus_list_->AddChildView(MakeCardSubtitle(
          u"No matching Papirus icons found in /usr/share/icons/Papirus."));
      papirus_list_->InvalidateLayout();
      return;
    }
    views::BoxLayoutView* row = nullptr;
    for (size_t i = 0; i < icons.size(); ++i) {
      if (i % 4 == 0) {
        row = papirus_list_->AddChildView(
            std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(6);
      }
      row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectPapirusLogo,
                              base::Unretained(this), icons[i].name),
          base::UTF8ToUTF16(icons[i].name),
          ash::PillButton::Type::kSecondaryWithoutIcon));
    }
    papirus_list_->InvalidateLayout();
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
    std::string installed_name;
    std::string err;
    if (ImportIconPackFromPath(path, &installed_name, &err)) {
      OnSelectIconPack(installed_name);
      RefreshIconPackList();
      SetStatus("Imported and activated icon pack: " + installed_name);
    } else {
      SetStatus("Icon pack import failed: " + err);
    }
  }

  void OnSelectIconPack(const std::string& dir_name) {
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
    if (!icon_pack_list_) {
      return;
    }
    icon_pack_list_->RemoveAllChildViews();
    const std::string active =
        GetAmeliaStringSetting("ash.personalization.icon_theme", "Amelia-Icons");
    std::vector<IconPackInfo> packs = ListInstalledIconPacks();
    for (const IconPackInfo& pack : packs) {
      auto* row = icon_pack_list_->AddChildView(
          std::make_unique<views::BoxLayoutView>());
      row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      row->SetBetweenChildSpacing(8);
      row->SetCrossAxisAlignment(
          views::BoxLayout::CrossAxisAlignment::kCenter);

      auto* meta = row->AddChildView(std::make_unique<views::BoxLayoutView>());
      meta->SetOrientation(views::BoxLayout::Orientation::kVertical);
      std::string title_str = pack.display_name;
      if (pack.is_user_installed) {
        title_str += " (User)";
      }
      auto* name_lbl = meta->AddChildView(
          std::make_unique<views::Label>(base::UTF8ToUTF16(title_str)));
      name_lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
      ash::TypographyProvider::Get()->StyleLabel(
          ash::TypographyToken::kCrosBody1, *name_lbl);
      name_lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
      if (!pack.comment.empty()) {
        meta->AddChildView(MakeCardSubtitle(base::UTF8ToUTF16(pack.comment)));
      }
      row->SetFlexForView(meta, 1);

      const bool is_active = (pack.dir_name == active);
      row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectIconPack,
                              base::Unretained(this), pack.dir_name),
          is_active ? u"Active" : u"Use",
          is_active ? ash::PillButton::Type::kPrimaryWithoutIcon
                    : ash::PillButton::Type::kSecondaryWithoutIcon));
      if (pack.is_user_installed) {
        row->AddChildView(std::make_unique<ash::PillButton>(
            base::BindRepeating(&AmeliaPersonalizationPanel::OnRemoveIconPack,
                                base::Unretained(this), pack.dir_name),
            u"Remove", ash::PillButton::Type::kAlertWithoutIcon));
      }
    }
    icon_pack_list_->InvalidateLayout();
  }

  void OnSelectUiFont(const std::string& font_family) {
    SetAmeliaStringSetting("ash.personalization.ui_font", font_family);
    ash::TypographyProvider::SetUiFontFamily(font_family);
    NotifyThemeOrFontChanged();
    RefreshFontList(font_search_ ? base::UTF16ToUTF8(font_search_->GetText())
                                 : "");
    SetStatus("System font set to: " + font_family);
  }

  void RefreshFontList(const std::string& query) {
    if (!font_list_) {
      return;
    }
    font_list_->RemoveAllChildViews();
    const std::string active =
        GetAmeliaStringSetting("ash.personalization.ui_font", "Roboto");
    const std::string needle = base::ToLowerASCII(query);
    views::BoxLayoutView* row = nullptr;
    size_t shown = 0;
    for (const std::string& font : all_fonts_) {
      if (!needle.empty() &&
          base::ToLowerASCII(font).find(needle) == std::string::npos) {
        continue;
      }
      if (shown % 4 == 0) {
        row = font_list_->AddChildView(
            std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(6);
      }
      const bool is_active = (font == active);
      row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaPersonalizationPanel::OnSelectUiFont,
                              base::Unretained(this), font),
          base::UTF8ToUTF16(font),
          is_active ? ash::PillButton::Type::kPrimaryWithoutIcon
                    : ash::PillButton::Type::kSecondaryWithoutIcon));
      if (++shown >= 28) {
        break;
      }
    }
    font_list_->InvalidateLayout();
  }

  PersonalizationCallbacks callbacks_;
  std::string current_wallpaper_path_;
  std::string current_wallpaper_layout_ = "fill";
  std::vector<std::string> all_fonts_;
  raw_ptr<views::Label> status_label_ = nullptr;
  raw_ptr<ash::Switch> dark_switch_ = nullptr;
  raw_ptr<views::BoxLayoutView> wallpaper_grid_ = nullptr;
  raw_ptr<ash::SystemTextfield> papirus_search_ = nullptr;
  raw_ptr<views::BoxLayoutView> papirus_list_ = nullptr;
  raw_ptr<views::BoxLayoutView> icon_pack_list_ = nullptr;
  raw_ptr<ash::SystemTextfield> font_search_ = nullptr;
  raw_ptr<views::BoxLayoutView> font_list_ = nullptr;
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

    auto* scroll = AddChildView(std::make_unique<views::ScrollView>());
    scroll->SetBackgroundColor(std::nullopt);
    scroll->ClipHeightTo(0, 10000);
    auto* wrapper = scroll->SetContents(std::make_unique<views::BoxLayoutView>());
    wrapper->SetOrientation(views::BoxLayout::Orientation::kVertical);
    wrapper->SetBorder(views::CreateEmptyBorder(gfx::Insets(16)));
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
    return gfx::Size(920, 680);
  }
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
      gfx::Rect(120, 60, 920, 680));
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
  new StoreWidgetTracker(g_store_widget);
  g_store_widget->Show();
}

}
