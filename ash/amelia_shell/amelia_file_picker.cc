#include "ash/amelia_shell/amelia_file_picker.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "ash/public/cpp/window_properties.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/rounded_container.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/path_service.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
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

class FileRowButton : public views::Button {
  METADATA_HEADER(FileRowButton, views::Button)

 public:
  FileRowButton(const std::u16string& label_text,
                bool is_dir,
                bool selected,
                PressedCallback callback)
      : views::Button(std::move(callback)) {
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(8, 12), 8));
    SetBackground(views::CreateRoundedRectBackground(
        selected ? cros_tokens::kCrosSysPrimaryContainer
                 : cros_tokens::kCrosSysSystemOnBase,
        10));
    auto* badge = AddChildView(
        std::make_unique<views::Label>(is_dir ? u"[DIR]" : u"FILE"));
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *badge);
    badge->SetEnabledColor(
        selected ? cros_tokens::kCrosSysOnPrimaryContainer
                 : cros_tokens::kCrosSysSecondary);
    auto* lbl = AddChildView(std::make_unique<views::Label>(label_text));
    lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody1,
                                               *lbl);
    lbl->SetEnabledColor(selected ? cros_tokens::kCrosSysOnPrimaryContainer
                                  : cros_tokens::kCrosSysOnSurface);
  }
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
    SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));

    base::FilePath start = options_.initial_dir;
    if (start.empty() || !base::DirectoryExists(start)) {
      if (!base::PathService::Get(base::DIR_HOME, &start)) {
        start = base::FilePath("/");
      }
    }
    current_dir_ = start;

    auto* root_layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 12));

    auto* top_bar = AddChildView(std::make_unique<views::BoxLayoutView>());
    top_bar->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    top_bar->SetBetweenChildSpacing(8);
    top_bar->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    auto* up_btn = top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::NavigateUp,
                            base::Unretained(this)),
        u"Up", ash::PillButton::Type::kSecondaryWithoutIcon));
    up_btn->SetPreferredSize(gfx::Size(64, 32));

    path_field_ = top_bar->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    path_field_->set_controller(this);
    top_bar->SetFlexForView(path_field_, 1);

    auto* go_btn = top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaFilePickerView::NavigateFromPathField,
                            base::Unretained(this)),
        u"Go", ash::PillButton::Type::kSecondaryWithoutIcon));
    go_btn->SetPreferredSize(gfx::Size(64, 32));

    auto* body = AddChildView(std::make_unique<views::BoxLayoutView>());
    body->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    body->SetBetweenChildSpacing(12);
    root_layout->SetFlexForView(body, 1);

    auto* places_card = body->AddChildView(
        std::make_unique<ash::RoundedContainer>(
            ash::RoundedContainer::Behavior::kAllRounded));
    places_card->SetPreferredSize(gfx::Size(168, 360));
    places_card->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(8), 6));

    base::FilePath home;
    base::PathService::Get(base::DIR_HOME, &home);
    auto add_place = [&](const std::u16string& label,
                         const base::FilePath& dir) {
      if (dir.empty() || !base::DirectoryExists(dir)) {
        return;
      }
      places_card->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaFilePickerView::NavigateTo,
                              base::Unretained(this), dir),
          label, ash::PillButton::Type::kFloatingWithoutIcon));
    };
    if (!home.empty()) {
      add_place(u"Home", home);
      add_place(u"Pictures", home.Append("Pictures"));
      add_place(u"Downloads", home.Append("Downloads"));
      add_place(u"Desktop", home.Append("Desktop"));
    }
    add_place(u"Wallpapers", base::FilePath("/usr/share/backgrounds"));
    add_place(u"System Icons", base::FilePath("/usr/share/icons"));

    auto* list_card = body->AddChildView(
        std::make_unique<ash::RoundedContainer>(
            ash::RoundedContainer::Behavior::kAllRounded));
    list_card->SetLayoutManager(std::make_unique<views::FillLayout>());
    body->SetFlexForView(list_card, 1);

    scroll_view_ = list_card->AddChildView(std::make_unique<views::ScrollView>(
        views::ScrollView::ScrollWithLayers::kEnabled));
    scroll_view_->SetBackgroundColor(std::nullopt);
    scroll_view_->ClipHeightTo(0, 10000);
    list_contents_ =
        scroll_view_->SetContents(std::make_unique<views::BoxLayoutView>());
    list_contents_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    list_contents_->SetBetweenChildSpacing(4);
    list_contents_->SetBorder(views::CreateEmptyBorder(gfx::Insets(8)));

    auto* footer = AddChildView(std::make_unique<views::BoxLayoutView>());
    footer->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    footer->SetBetweenChildSpacing(8);
    footer->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    selection_label_ = footer->AddChildView(std::make_unique<views::Label>(u""));
    selection_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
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
    return gfx::Size(720, 500);
  }

  bool HandleKeyEvent(views::Textfield* sender,
                      const ui::KeyEvent& key_event) override {
    if (key_event.type() == ui::EventType::kKeyPressed &&
        key_event.key_code() == ui::VKEY_RETURN) {
      NavigateFromPathField();
      return true;
    }
    return false;
  }

 private:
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

  void OnEntryClicked(const base::FilePath& path, bool is_dir) {
    if (is_dir) {
      NavigateTo(path);
      return;
    }
    if (selected_path_ == path) {
      ConfirmSelection();
      return;
    }
    selected_path_ = path;
    ReloadDirectory();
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
    selection_label_->SetText(selected_path_.empty()
                                  ? u"Select a file"
                                  : base::UTF8ToUTF16(
                                        selected_path_.BaseName().value()));
    select_btn_->SetEnabled(!selected_path_.empty());

    list_contents_->RemoveAllChildViews();
    std::vector<base::FilePath> dirs;
    std::vector<base::FilePath> files;
    base::FileEnumerator dir_en(current_dir_, false,
                                base::FileEnumerator::DIRECTORIES);
    for (base::FilePath d = dir_en.Next(); !d.empty(); d = dir_en.Next()) {
      if (!d.BaseName().value().starts_with(".")) {
        dirs.push_back(d);
      }
    }
    base::FileEnumerator file_en(current_dir_, false,
                                 base::FileEnumerator::FILES);
    for (base::FilePath f = file_en.Next(); !f.empty(); f = file_en.Next()) {
      if (!f.BaseName().value().starts_with(".") && MatchesExtensions(f)) {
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
      list_contents_->AddChildView(std::make_unique<FileRowButton>(
          base::UTF8ToUTF16(d.BaseName().value()), true, false,
          base::BindRepeating(&AmeliaFilePickerView::OnEntryClicked,
                              base::Unretained(this), d, true)));
    }
    for (const base::FilePath& f : files) {
      list_contents_->AddChildView(std::make_unique<FileRowButton>(
          base::UTF8ToUTF16(f.BaseName().value()), false,
          selected_path_ == f,
          base::BindRepeating(&AmeliaFilePickerView::OnEntryClicked,
                              base::Unretained(this), f, false)));
    }
    if (dirs.empty() && files.empty()) {
      auto* empty = list_contents_->AddChildView(
          std::make_unique<views::Label>(u"No matching files in this folder."));
      ash::TypographyProvider::Get()->StyleLabel(
          ash::TypographyToken::kCrosBody2, *empty);
      empty->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    }
    list_contents_->InvalidateLayout();
  }

  AmeliaFilePickerOptions options_;
  base::OnceCallback<void(const base::FilePath&)> callback_;
  base::FilePath current_dir_;
  base::FilePath selected_path_;
  raw_ptr<ash::SystemTextfield> path_field_ = nullptr;
  raw_ptr<views::ScrollView> scroll_view_ = nullptr;
  raw_ptr<views::BoxLayoutView> list_contents_ = nullptr;
  raw_ptr<views::Label> selection_label_ = nullptr;
  raw_ptr<ash::PillButton> select_btn_ = nullptr;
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
      gfx::Rect(160, 90, 720, 500));
  if (aura::Window* win = widget->GetNativeWindow()) {
    win->SetProperty(ash::kHideInShelfKey, true);
  }
  widget->Show();
}

}
