#include "ash/amelia_shell/amelia_file_picker.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_settings_parsers.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/rounded_container.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ref.h"
#include "base/memory/weak_ptr.h"
#include "base/path_service.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/color/color_id.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/gfx/vector_icon_types.h"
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
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash::amelia {
namespace {

bool IsImageFile(const base::FilePath& path) {
  const std::string ext = base::ToLowerASCII(path.Extension());
  return ext == ".png" || ext == ".jpg" || ext == ".jpeg" ||
         ext == ".webp" || ext == ".bmp" || ext == ".gif" || ext == ".svg";
}

struct PreviewDecodeResult {
  SkBitmap bitmap;
  int orig_width = 0;
  int orig_height = 0;
  int64_t file_bytes = -1;
};

PreviewDecodeResult DecodePreviewImageOnWorker(const base::FilePath& path) {
  PreviewDecodeResult out;
  out.file_bytes = base::GetFileSize(path).value_or(-1);
  if (!IsImageFile(path)) {
    return out;
  }
  const std::string ext = base::ToLowerASCII(path.Extension());
  SkBitmap full;
  if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") {
    if (std::optional<std::vector<uint8_t>> bytes =
            base::ReadFileToBytes(path)) {
      if (ext == ".png") {
        full = gfx::PNGCodec::Decode(*bytes);
      } else {
        full = gfx::JPEGCodec::Decode(*bytes);
      }
    }
  }
  if (full.drawsNothing()) {
    full = DecodeImageViaGdkPixbuf(path, 0, 512);
  }
  if (!full.drawsNothing()) {
    out.orig_width = full.width();
    out.orig_height = full.height();
    out.bitmap = full;
  }
  return out;
}

class PlaceNavButton final : public views::Button {
  METADATA_HEADER(PlaceNavButton, views::Button)

 public:
  PlaceNavButton(const gfx::VectorIcon& icon,
                 const std::u16string& title,
                 PressedCallback callback)
      : views::Button(std::move(callback)), icon_(icon) {
    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(8, 12),
        10));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    icon_view_ = AddChildView(std::make_unique<views::ImageView>());
    label_ = AddChildView(std::make_unique<views::Label>(title));
    label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    label_->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody2, *label_);
    layout->SetFlexForView(label_, 1);

    UpdateVisuals();
  }

  void SetActive(bool active) {
    if (active_ == active) {
      return;
    }
    active_ = active;
    UpdateVisuals();
  }

  void StateChanged(ButtonState old_state) override {
    views::Button::StateChanged(old_state);
    UpdateVisuals();
  }

 private:
  void UpdateVisuals() {
    if (active_) {
      SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysPrimaryContainer, 12));
    } else if (GetState() == STATE_HOVERED || GetState() == STATE_PRESSED) {
      SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysHoverOnSubtle, 12));
    } else {
      SetBackground(nullptr);
    }
    const ui::ColorId fg = active_ ? cros_tokens::kCrosSysOnPrimaryContainer
                                   : cros_tokens::kCrosSysOnSurface;
    const ui::ColorId icon_fg = active_
                                    ? cros_tokens::kCrosSysOnPrimaryContainer
                                    : cros_tokens::kCrosSysOnSurfaceVariant;
    icon_view_->SetImage(ui::ImageModel::FromVectorIcon(*icon_, icon_fg, 18));
    label_->SetEnabledColor(fg);
    ash::TypographyProvider::Get()->StyleLabel(
        active_ ? ash::TypographyToken::kCrosButton2
                : ash::TypographyToken::kCrosBody2,
        *label_);
    SchedulePaint();
  }

  const raw_ref<const gfx::VectorIcon> icon_;
  raw_ptr<views::ImageView> icon_view_ = nullptr;
  raw_ptr<views::Label> label_ = nullptr;
  bool active_ = false;
};

BEGIN_METADATA(PlaceNavButton)
END_METADATA

class FileRowButton final : public views::Button {
  METADATA_HEADER(FileRowButton, views::Button)

 public:
  FileRowButton(const base::FilePath& path,
                bool is_dir,
                std::optional<int64_t> file_bytes,
                bool selected,
                PressedCallback callback)
      : views::Button(std::move(callback)),
        path_(path),
        is_dir_(is_dir),
        selected_(selected) {
    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(8, 12),
        10));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    icon_view_ = AddChildView(std::make_unique<views::ImageView>());
    name_label_ = AddChildView(std::make_unique<views::Label>(
        base::UTF8ToUTF16(path_.BaseName().value())));
    name_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    name_label_->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody2, *name_label_);
    layout->SetFlexForView(name_label_, 1);

    std::u16string meta;
    if (is_dir_) {
      meta = u"Folder";
    } else if (file_bytes.has_value() && *file_bytes >= 0) {
      meta = base::UTF8ToUTF16(
          FormatBytesHuman(static_cast<uint64_t>(*file_bytes)));
    }
    meta_label_ = AddChildView(std::make_unique<views::Label>(meta));
    meta_label_->SetHorizontalAlignment(gfx::ALIGN_RIGHT);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *meta_label_);

    UpdateVisuals();
  }

  const base::FilePath& path() const { return path_; }
  bool is_dir() const { return is_dir_; }

  void SetSelected(bool selected) {
    if (selected_ == selected) {
      return;
    }
    selected_ = selected;
    UpdateVisuals();
  }

  void StateChanged(ButtonState old_state) override {
    views::Button::StateChanged(old_state);
    UpdateVisuals();
  }

 private:
  void UpdateVisuals() {
    if (selected_) {
      SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysPrimaryContainer, 10));
    } else if (GetState() == STATE_HOVERED || GetState() == STATE_PRESSED) {
      SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysHoverOnSubtle, 10));
    } else {
      SetBackground(nullptr);
    }
    const gfx::VectorIcon& icon =
        is_dir_ ? ash::kFolderIcon
                : (IsImageFile(path_) ? ash::kCaptureModeImageIcon
                                      : ash::kFilesAppIcon);
    const ui::ColorId icon_color =
        selected_ ? cros_tokens::kCrosSysOnPrimaryContainer
                  : (is_dir_ ? cros_tokens::kCrosSysPrimary
                             : cros_tokens::kCrosSysOnSurfaceVariant);
    icon_view_->SetImage(ui::ImageModel::FromVectorIcon(icon, icon_color, 18));
    name_label_->SetEnabledColor(selected_
                                     ? cros_tokens::kCrosSysOnPrimaryContainer
                                     : cros_tokens::kCrosSysOnSurface);
    meta_label_->SetEnabledColor(
        selected_ ? cros_tokens::kCrosSysOnPrimaryContainer
                  : cros_tokens::kCrosSysOnSurfaceVariant);
    SchedulePaint();
  }

  base::FilePath path_;
  bool is_dir_ = false;
  bool selected_ = false;
  raw_ptr<views::ImageView> icon_view_ = nullptr;
  raw_ptr<views::Label> name_label_ = nullptr;
  raw_ptr<views::Label> meta_label_ = nullptr;
};

BEGIN_METADATA(FileRowButton)
END_METADATA

class AmeliaFilePickerView final : public views::WidgetDelegate,
                                   public views::View,
                                   public views::TextfieldController {
  METADATA_HEADER(AmeliaFilePickerView, views::View)

 public:
  views::Widget* GetWidget() override { return views::View::GetWidget(); }
  const views::Widget* GetWidget() const override {
    return views::View::GetWidget();
  }
  views::View* GetContentsView() override { return this; }

  AmeliaFilePickerView(
      const AmeliaFilePickerOptions& options,
      base::OnceCallback<void(const base::FilePath&)> callback)
      : options_(options), callback_(std::move(callback)) {
    SetTitle(options_.title);
    SetCanResize(true);
    SetHasWindowSizeControls(true);
    SetBackground(
        views::CreateSolidBackground(cros_tokens::kCrosSysAppBaseShaded));

    base::FilePath start = options_.initial_dir;
    if (start.empty() || !base::DirectoryExists(start)) {
      if (!base::PathService::Get(base::DIR_HOME, &start)) {
        start = base::FilePath("/");
      }
    }
    current_dir_ = start;

    auto* root_layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(14), 12));

    auto* top_bar = AddChildView(std::make_unique<views::BoxLayoutView>());
    top_bar->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    top_bar->SetBetweenChildSpacing(8);
    top_bar->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::NavigateUp,
                            base::Unretained(this)),
        u"Up", ash::PillButton::Type::kSecondaryWithIconLeading,
        &ash::kChevronUpSmallIcon));

    path_field_ = top_bar->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    path_field_->SetBackgroundMode(
        ash::SystemTextfield::BackgroundMode::kAlways);
    path_field_->set_controller(this);
    top_bar->SetFlexForView(path_field_, 1);

    top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::NavigateFromPathField,
                            base::Unretained(this)),
        u"Go", ash::PillButton::Type::kSecondaryWithoutIcon));

    hidden_btn_ = top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::ToggleHiddenFiles,
                            base::Unretained(this)),
        u"Hidden", ash::PillButton::Type::kSecondaryWithoutIcon));

    auto* body = AddChildView(std::make_unique<views::BoxLayoutView>());
    body->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    body->SetBetweenChildSpacing(12);
    root_layout->SetFlexForView(body, 1);

    auto* places_card = body->AddChildView(std::make_unique<views::BoxLayoutView>());
    places_card->SetPreferredSize(gfx::Size(196, 400));
    places_card->SetOrientation(views::BoxLayout::Orientation::kVertical);
    places_card->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kStretch);
    places_card->SetBetweenChildSpacing(4);

    base::FilePath home;
    base::PathService::Get(base::DIR_HOME, &home);
    auto add_place = [&](const gfx::VectorIcon& icon,
                         const std::u16string& label,
                         const base::FilePath& dir) {
      if (dir.empty() || !base::DirectoryExists(dir)) {
        return;
      }
      auto* btn = places_card->AddChildView(std::make_unique<PlaceNavButton>(
          icon, label,
          base::BindRepeating(&AmeliaFilePickerView::NavigateTo,
                              base::Unretained(this), dir)));
      places_.push_back({btn, dir});
    };
    if (!home.empty()) {
      add_place(ash::kFolderIcon, u"Home", home);
      add_place(ash::kCaptureModeImageIcon, u"Pictures",
                home.Append("Pictures"));
      add_place(ash::kHoldingSpaceDownloadIcon, u"Downloads",
                home.Append("Downloads"));
      add_place(ash::kSystemMenuComputerIcon, u"Desktop",
                home.Append("Desktop"));
    }
    add_place(ash::kCaptureModeImageIcon, u"Wallpapers",
              base::FilePath("/usr/share/backgrounds"));
    add_place(ash::kFilesAppIcon, u"System Icons",
              base::FilePath("/usr/share/icons"));

    auto* list_card = body->AddChildView(
        std::make_unique<ash::RoundedContainer>(
            ash::RoundedContainer::Behavior::kAllRounded));
    list_card->SetBackground(
        views::CreateRoundedRectBackground(cros_tokens::kCrosSysAppBase, 16));
    list_card->SetLayoutManager(std::make_unique<views::FillLayout>());
    body->SetFlexForView(list_card, 1);

    scroll_view_ = list_card->AddChildView(std::make_unique<views::ScrollView>(
        views::ScrollView::ScrollWithLayers::kEnabled));
    scroll_view_->SetHorizontalScrollBarMode(
        views::ScrollView::ScrollBarMode::kDisabled);
    scroll_view_->SetBackgroundColor(std::nullopt);
    scroll_view_->ClipHeightTo(0, 10000);

    list_contents_ =
        scroll_view_->SetContents(std::make_unique<views::BoxLayoutView>());
    list_contents_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    list_contents_->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kStretch);
    list_contents_->SetBetweenChildSpacing(2);
    list_contents_->SetBorder(views::CreateEmptyBorder(gfx::Insets(8)));

    preview_card_ = body->AddChildView(
        std::make_unique<ash::RoundedContainer>(
            ash::RoundedContainer::Behavior::kAllRounded));
    preview_card_->SetBackground(
        views::CreateRoundedRectBackground(cros_tokens::kCrosSysAppBase, 16));
    preview_card_->SetPreferredSize(gfx::Size(224, 400));
    preview_card_->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(14), 10));

    auto* preview_heading =
        preview_card_->AddChildView(std::make_unique<views::Label>(u"Preview"));
    preview_heading->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosTitle2, *preview_heading);
    preview_heading->SetEnabledColor(cros_tokens::kCrosSysOnSurface);

    auto* thumb_frame = preview_card_->AddChildView(
        std::make_unique<ash::RoundedContainer>(
            ash::RoundedContainer::Behavior::kAllRounded, 4, 12));
    thumb_frame->SetBackground(views::CreateRoundedRectBackground(
        cros_tokens::kCrosSysSystemOnBase, 12));
    thumb_frame->SetPreferredSize(gfx::Size(196, 148));
    thumb_frame->SetLayoutManager(std::make_unique<views::FillLayout>());
    preview_image_ =
        thumb_frame->AddChildView(std::make_unique<views::ImageView>());
    preview_image_->SetHorizontalAlignment(
        views::ImageView::Alignment::kCenter);
    preview_image_->SetVerticalAlignment(views::ImageView::Alignment::kCenter);
    preview_image_->SetImage(ui::ImageModel::FromVectorIcon(
        ash::kCaptureModeImageIcon, cros_tokens::kCrosSysOnSurfaceVariant, 40));

    preview_name_ =
        preview_card_->AddChildView(std::make_unique<views::Label>(u""));
    preview_name_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    preview_name_->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody2, *preview_name_);
    preview_name_->SetEnabledColor(cros_tokens::kCrosSysOnSurface);

    preview_meta_ = preview_card_->AddChildView(
        std::make_unique<views::Label>(u"Select an image to preview"));
    preview_meta_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    preview_meta_->SetMultiLine(true);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *preview_meta_);
    preview_meta_->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);

    preview_card_->SetVisible(ExpectsImages());

    auto* footer = AddChildView(std::make_unique<views::BoxLayoutView>());
    footer->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    footer->SetBetweenChildSpacing(8);
    footer->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    selection_label_ = footer->AddChildView(std::make_unique<views::Label>(u""));
    selection_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    selection_label_->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosBody2, *selection_label_);
    selection_label_->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    footer->SetFlexForView(selection_label_, 1);

    if (options_.mode == AmeliaFilePickerMode::kOpenFileOrDirectory) {
      footer->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaFilePickerView::SelectCurrentDirectory,
                              base::Unretained(this)),
          u"Use Current Folder", ash::PillButton::Type::kSecondaryWithoutIcon));
    }

    footer->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::Cancel,
                            base::Unretained(this)),
        u"Cancel", ash::PillButton::Type::kSecondaryWithoutIcon));

    select_btn_ = footer->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::ConfirmSelection,
                            base::Unretained(this)),
        u"Select", ash::PillButton::Type::kPrimaryWithoutIcon));

    ReloadDirectory();
  }

  ~AmeliaFilePickerView() override {
    if (callback_) {
      std::move(callback_).Run(base::FilePath());
    }
  }

  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override {
    return gfx::Size(860, 560);
  }

  gfx::Size GetMinimumSize() const override { return gfx::Size(680, 440); }

  bool OnKeyPressed(const ui::KeyEvent& event) override {
    if (event.key_code() == ui::VKEY_ESCAPE) {
      Cancel();
      return true;
    }
    return views::View::OnKeyPressed(event);
  }

  bool HandleKeyEvent(views::Textfield* sender,
                      const ui::KeyEvent& key_event) override {
    if (key_event.type() == ui::EventType::kKeyPressed) {
      if (key_event.key_code() == ui::VKEY_RETURN) {
        NavigateFromPathField();
        return true;
      }
      if (key_event.key_code() == ui::VKEY_ESCAPE) {
        Cancel();
        return true;
      }
    }
    return false;
  }

 private:
  struct PlaceEntry {
    raw_ptr<PlaceNavButton> button;
    base::FilePath dir;
  };

  bool ExpectsImages() const {
    for (const std::string& ext : options_.allowed_extensions) {
      std::string lower = base::ToLowerASCII(ext);
      if (lower == ".png" || lower == ".jpg" || lower == ".jpeg" ||
          lower == ".webp" || lower == ".bmp" || lower == ".svg") {
        return true;
      }
    }
    return false;
  }

  bool MatchesExtensions(const base::FilePath& file) const {
    if (options_.allowed_extensions.empty()) {
      return true;
    }
    const std::string lower = base::ToLowerASCII(file.value());
    for (const std::string& ext : options_.allowed_extensions) {
      if (base::EndsWith(lower, base::ToLowerASCII(ext))) {
        return true;
      }
    }
    return false;
  }

  void ToggleHiddenFiles() {
    show_hidden_ = !show_hidden_;
    hidden_btn_->SetText(show_hidden_ ? u"Showing hidden" : u"Hidden");
    ReloadDirectory();
  }

  void NavigateTo(const base::FilePath& dir) {
    if (!base::DirectoryExists(dir)) {
      return;
    }
    current_dir_ = dir;
    selected_path_.clear();
    ReloadDirectory();
  }

  void NavigateUp() {
    base::FilePath parent = current_dir_.DirName();
    if (parent != current_dir_) {
      NavigateTo(parent);
    }
  }

  void NavigateFromPathField() {
    base::FilePath entered(base::UTF16ToUTF8(path_field_->GetText()));
    if (base::DirectoryExists(entered)) {
      NavigateTo(entered);
    } else if (base::PathExists(entered)) {
      selected_path_ = entered;
      ConfirmSelection();
    }
  }

  void UpdateSelectionUI() {
    selection_label_->SetText(selected_path_.empty()
                                  ? u"Select a file or double-click to choose"
                                  : base::UTF8ToUTF16(
                                        selected_path_.BaseName().value()));
    select_btn_->SetEnabled(!selected_path_.empty());
    for (FileRowButton* row : rows_) {
      row->SetSelected(!row->is_dir() && row->path() == selected_path_);
    }
    UpdatePreview();
  }

  void UpdatePreview() {
    if (selected_path_.empty()) {
      preview_card_->SetVisible(ExpectsImages());
      preview_image_->SetImage(ui::ImageModel::FromVectorIcon(
          ash::kCaptureModeImageIcon, cros_tokens::kCrosSysOnSurfaceVariant,
          40));
      preview_image_->SetImageSize(gfx::Size(40, 40));
      preview_name_->SetText(u"");
      preview_meta_->SetText(u"Select a file to inspect");
      return;
    }
    const bool is_img = IsImageFile(selected_path_);
    preview_card_->SetVisible(ExpectsImages() || is_img);
    preview_name_->SetText(
        base::UTF8ToUTF16(selected_path_.BaseName().value()));
    if (!is_img) {
      preview_image_->SetImage(ui::ImageModel::FromVectorIcon(
          ash::kFilesAppIcon, cros_tokens::kCrosSysOnSurfaceVariant, 40));
      preview_image_->SetImageSize(gfx::Size(40, 40));
      int64_t sz = base::GetFileSize(selected_path_).value_or(-1);
      preview_meta_->SetText(
          sz >= 0
              ? base::UTF8ToUTF16(FormatBytesHuman(static_cast<uint64_t>(sz)))
              : u"File");
      return;
    }
    preview_meta_->SetText(u"Loading preview…");
    const uint64_t gen = ++preview_generation_;
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&DecodePreviewImageOnWorker, selected_path_),
        base::BindOnce(&AmeliaFilePickerView::OnPreviewDecoded,
                       weak_factory_.GetWeakPtr(), gen));
  }

  void OnPreviewDecoded(uint64_t gen, PreviewDecodeResult res) {
    if (gen != preview_generation_) {
      return;
    }
    if (!res.bitmap.drawsNothing() && res.orig_width > 0 &&
        res.orig_height > 0) {
      const double sx = 184.0 / static_cast<double>(res.orig_width);
      const double sy = 136.0 / static_cast<double>(res.orig_height);
      const double scale = std::min(1.0, std::min(sx, sy));
      const int w =
          std::max(1, static_cast<int>(res.orig_width * scale + 0.5));
      const int h =
          std::max(1, static_cast<int>(res.orig_height * scale + 0.5));
      gfx::ImageSkia scaled = gfx::ImageSkiaOperations::CreateResizedImage(
          gfx::ImageSkia::CreateFrom1xBitmap(res.bitmap),
          skia::ImageOperations::RESIZE_GOOD, gfx::Size(w, h));
      preview_image_->SetImage(ui::ImageModel::FromImageSkia(scaled));
      preview_image_->SetImageSize(gfx::Size(w, h));
      std::string meta =
          base::StringPrintf("%d \xc3\x97 %d", res.orig_width, res.orig_height);
      if (res.file_bytes >= 0) {
        meta += " \xe2\x80\xa2 " +
                FormatBytesHuman(static_cast<uint64_t>(res.file_bytes));
      }
      preview_meta_->SetText(base::UTF8ToUTF16(meta));
    } else {
      preview_image_->SetImage(ui::ImageModel::FromVectorIcon(
          ash::kCaptureModeImageIcon, cros_tokens::kCrosSysOnSurfaceVariant,
          40));
      preview_image_->SetImageSize(gfx::Size(40, 40));
      preview_meta_->SetText(
          res.file_bytes >= 0
              ? base::UTF8ToUTF16(
                    FormatBytesHuman(static_cast<uint64_t>(res.file_bytes)))
              : u"Preview unavailable");
    }
  }

  void OnEntryClicked(const base::FilePath& path,
                      bool is_dir,
                      const ui::Event& event) {
    if (is_dir) {
      NavigateTo(path);
      return;
    }
    if (selected_path_ == path ||
        (event.IsMouseEvent() &&
         event.AsMouseEvent()->GetClickCount() >= 2)) {
      selected_path_ = path;
      ConfirmSelection();
      return;
    }
    selected_path_ = path;
    UpdateSelectionUI();
  }

  void SelectCurrentDirectory() {
    selected_path_ = current_dir_;
    ConfirmSelection();
  }

  void ConfirmSelection() {
    if (selected_path_.empty()) {
      return;
    }
    base::FilePath chosen = selected_path_;
    if (callback_) {
      std::move(callback_).Run(chosen);
    }
    if (GetWidget()) {
      GetWidget()->Close();
    }
  }

  void Cancel() {
    if (callback_) {
      std::move(callback_).Run(base::FilePath());
    }
    if (GetWidget()) {
      GetWidget()->Close();
    }
  }

  void ReloadDirectory() {
    path_field_->SetText(base::UTF8ToUTF16(current_dir_.value()));
    for (const PlaceEntry& place : places_) {
      place.button->SetActive(place.dir == current_dir_);
    }

    rows_.clear();
    list_contents_->RemoveAllChildViews();
    std::vector<base::FilePath> dirs;
    std::vector<base::FilePath> files;
    base::FileEnumerator dir_en(current_dir_, false,
                                base::FileEnumerator::DIRECTORIES);
    for (base::FilePath d = dir_en.Next(); !d.empty(); d = dir_en.Next()) {
      if (show_hidden_ || !d.BaseName().value().starts_with(".")) {
        dirs.push_back(d);
      }
    }
    base::FileEnumerator file_en(current_dir_, false,
                                 base::FileEnumerator::FILES);
    for (base::FilePath f = file_en.Next(); !f.empty(); f = file_en.Next()) {
      if ((show_hidden_ || !f.BaseName().value().starts_with(".")) &&
          MatchesExtensions(f)) {
        files.push_back(f);
      }
    }
    auto cmp = [](const base::FilePath& a, const base::FilePath& b) {
      return base::ToLowerASCII(a.BaseName().value()) <
             base::ToLowerASCII(b.BaseName().value());
    };
    std::sort(dirs.begin(), dirs.end(), cmp);
    std::sort(files.begin(), files.end(), cmp);

    for (const base::FilePath& d : dirs) {
      auto* row = list_contents_->AddChildView(std::make_unique<FileRowButton>(
          d, true, std::nullopt, false,
          base::BindRepeating(&AmeliaFilePickerView::OnEntryClicked,
                              base::Unretained(this), d, true)));
      rows_.push_back(row);
    }
    for (const base::FilePath& f : files) {
      std::optional<int64_t> sz = base::GetFileSize(f);
      auto* row = list_contents_->AddChildView(std::make_unique<FileRowButton>(
          f, false, sz, selected_path_ == f,
          base::BindRepeating(&AmeliaFilePickerView::OnEntryClicked,
                              base::Unretained(this), f, false)));
      rows_.push_back(row);
    }
    if (dirs.empty() && files.empty()) {
      auto* empty = list_contents_->AddChildView(
          std::make_unique<views::Label>(u"No matching files in this folder."));
      ash::TypographyProvider::Get()->StyleLabel(
          ash::TypographyToken::kCrosBody2, *empty);
      empty->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
      empty->SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(24, 12)));
    }
    list_contents_->InvalidateLayout();
    UpdateSelectionUI();
  }

  AmeliaFilePickerOptions options_;
  base::OnceCallback<void(const base::FilePath&)> callback_;
  base::FilePath current_dir_;
  base::FilePath selected_path_;
  bool show_hidden_ = false;
  uint64_t preview_generation_ = 0;
  std::vector<PlaceEntry> places_;
  std::vector<raw_ptr<FileRowButton>> rows_;
  raw_ptr<ash::SystemTextfield> path_field_ = nullptr;
  raw_ptr<ash::PillButton> hidden_btn_ = nullptr;
  raw_ptr<views::ScrollView> scroll_view_ = nullptr;
  raw_ptr<views::BoxLayoutView> list_contents_ = nullptr;
  raw_ptr<ash::RoundedContainer> preview_card_ = nullptr;
  raw_ptr<views::ImageView> preview_image_ = nullptr;
  raw_ptr<views::Label> preview_name_ = nullptr;
  raw_ptr<views::Label> preview_meta_ = nullptr;
  raw_ptr<views::Label> selection_label_ = nullptr;
  raw_ptr<ash::PillButton> select_btn_ = nullptr;
  base::WeakPtrFactory<AmeliaFilePickerView> weak_factory_{this};
};

BEGIN_METADATA(AmeliaFilePickerView)
END_METADATA

}

AmeliaFilePickerOptions::AmeliaFilePickerOptions() = default;
AmeliaFilePickerOptions::AmeliaFilePickerOptions(
    const AmeliaFilePickerOptions&) = default;
AmeliaFilePickerOptions& AmeliaFilePickerOptions::operator=(
    const AmeliaFilePickerOptions&) = default;
AmeliaFilePickerOptions::~AmeliaFilePickerOptions() = default;

void ShowAmeliaFilePicker(
    const AmeliaFilePickerOptions& options,
    base::OnceCallback<void(const base::FilePath&)> callback) {
  if (!ash::Shell::HasInstance()) {
    std::move(callback).Run(base::FilePath());
    return;
  }
  auto* delegate = new AmeliaFilePickerView(options, std::move(callback));
  views::Widget* widget = views::Widget::CreateWindowWithContext(
      delegate, ash::Shell::GetPrimaryRootWindow(),
      gfx::Rect(120, 70, 860, 560));
  if (aura::Window* win = widget->GetNativeWindow()) {
    win->SetProperty(ash::kHideInShelfKey, true);
  }
  widget->Show();
}

}
