#include "ash/amelia_shell/amelia_wifi_dialog.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_network_config.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/process/launch.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/flex_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash::amelia {

namespace {

class AmeliaWifiPasswordView;

views::Widget* g_wifi_dialog_widget = nullptr;
AmeliaWifiPasswordView* g_wifi_dialog_view = nullptr;

struct ConnectCommandResult {
  bool success = false;
  std::string message;
};

ConnectCommandResult ConnectWifiWithPasswordBlocking(
    const std::string& ssid,
    const std::string& password) {
  ConnectCommandResult res;
  res.success = ConnectWifiBlocking(ssid, password, false, &res.message);
  return res;
}

std::string FirstLineTrimmed(const std::string& text) {
  size_t nl = text.find('\n');
  std::string_view slice(text);
  if (nl != std::string::npos) {
    slice = slice.substr(0, nl);
  }
  return std::string(base::TrimWhitespaceASCII(slice, base::TRIM_ALL));
}

class AmeliaWifiPasswordView final : public views::WidgetDelegate,
                                     public views::View,
                                     public views::TextfieldController {
  METADATA_HEADER(AmeliaWifiPasswordView, views::View)

 public:
  views::Widget* GetWidget() override { return views::View::GetWidget(); }
  const views::Widget* GetWidget() const override {
    return views::View::GetWidget();
  }
  views::View* GetContentsView() override { return this; }

  AmeliaWifiPasswordView(const std::string& ssid,
                         base::OnceCallback<void(bool)> on_done)
      : ssid_(ssid), on_done_(std::move(on_done)) {
    SetTitle(u"Connect to Wi-Fi");
    SetCanResize(false);
    SetCanMaximize(false);
    SetCanMinimize(false);
    SetShowCloseButton(true);
    SetBackground(views::CreateSolidBackground(
        cros_tokens::kCrosSysSystemBaseElevatedOpaque));
    SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(20, 24)));

    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(), 14));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kStretch);

    auto* header = AddChildView(std::make_unique<views::View>());
    auto* header_layout =
        header->SetLayoutManager(std::make_unique<views::BoxLayout>(
            views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 12));
    header_layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    auto* icon = header->AddChildView(std::make_unique<views::ImageView>());
    icon->SetImage(ui::ImageModel::FromVectorIcon(
        ash::kUnifiedMenuWifi100PercentIcon, cros_tokens::kCrosSysPrimary,
        24));

    auto* title_col = header->AddChildView(std::make_unique<views::View>());
    title_col->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(), 2));
    auto* title = title_col->AddChildView(
        std::make_unique<views::Label>(base::UTF8ToUTF16(ssid_)));
    title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosTitle1, *title);

    auto* subtitle = title_col->AddChildView(std::make_unique<views::Label>(
        u"Enter the password to join this network."));
    subtitle->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    subtitle->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody2,
                                               *subtitle);

    auto* input_row = AddChildView(std::make_unique<views::View>());
    auto* input_layout =
        input_row->SetLayoutManager(std::make_unique<views::FlexLayout>());
    input_layout->SetOrientation(views::LayoutOrientation::kHorizontal)
        .SetCrossAxisAlignment(views::LayoutAlignment::kCenter)
        .SetDefault(views::kMarginsKey, gfx::Insets::TLBR(0, 0, 0, 8));

    password_field_ = input_row->AddChildView(
        std::make_unique<ash::SystemTextfield>(
            ash::SystemTextfield::Type::kMedium));
    password_field_->SetPlaceholderText(u"Wi-Fi password");
    password_field_->SetTextInputType(ui::TEXT_INPUT_TYPE_PASSWORD);
    password_field_->SetBackgroundMode(
        ash::SystemTextfield::BackgroundMode::kAlways);
    password_field_->set_controller(this);
    password_field_->SetProperty(
        views::kFlexBehaviorKey,
        views::FlexSpecification(views::MinimumFlexSizeRule::kScaleToZero,
                                 views::MaximumFlexSizeRule::kUnbounded));

    toggle_vis_button_ = input_row->AddChildView(
        std::make_unique<ash::PillButton>(
            base::BindRepeating(&AmeliaWifiPasswordView::ToggleVisibility,
                                base::Unretained(this)),
            u"Show", ash::PillButton::Type::kSecondaryWithoutIcon));

    status_label_ = AddChildView(std::make_unique<views::Label>(u""));
    status_label_->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    status_label_->SetMultiLine(true);
    status_label_->SetEnabledColor(cros_tokens::kCrosSysError);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosAnnotation1, *status_label_);

    auto* actions = AddChildView(std::make_unique<views::View>());
    auto* actions_layout =
        actions->SetLayoutManager(std::make_unique<views::BoxLayout>(
            views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 8));
    actions_layout->set_main_axis_alignment(
        views::BoxLayout::MainAxisAlignment::kEnd);

    actions->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaWifiPasswordView::Cancel,
                            base::Unretained(this)),
        u"Cancel", ash::PillButton::Type::kSecondaryWithoutIcon));

    connect_button_ = actions->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaWifiPasswordView::Submit,
                            base::Unretained(this)),
        u"Connect", ash::PillButton::Type::kPrimaryWithoutIcon));
    g_wifi_dialog_view = this;
  }

  ~AmeliaWifiPasswordView() override {
    if (g_wifi_dialog_view == this) {
      g_wifi_dialog_view = nullptr;
      g_wifi_dialog_widget = nullptr;
    }
    if (on_done_) {
      std::move(on_done_).Run(connected_);
    }
  }

  void WindowClosing() override {
    if (g_wifi_dialog_view == this) {
      g_wifi_dialog_view = nullptr;
      g_wifi_dialog_widget = nullptr;
    }
  }

  views::View* GetInitiallyFocusedView() override { return password_field_; }

  bool HandleKeyEvent(views::Textfield* sender,
                      const ui::KeyEvent& key_event) override {
    if (key_event.type() == ui::EventType::kKeyPressed) {
      if (key_event.key_code() == ui::VKEY_RETURN) {
        Submit();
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
  void ToggleVisibility() {
    password_visible_ = !password_visible_;
    password_field_->SetTextInputType(password_visible_
                                          ? ui::TEXT_INPUT_TYPE_TEXT
                                          : ui::TEXT_INPUT_TYPE_PASSWORD);
    toggle_vis_button_->SetText(password_visible_ ? u"Hide" : u"Show");
  }

  void Cancel() {
    if (GetWidget()) {
      GetWidget()->Close();
    }
  }

  void Submit() {
    if (connecting_) {
      return;
    }
    std::string password = base::UTF16ToUTF8(password_field_->GetText());
    connecting_ = true;
    connect_button_->SetEnabled(false);
    connect_button_->SetText(u"Connecting...");
    status_label_->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    status_label_->SetText(u"Authenticating with NetworkManager...");

    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(&ConnectWifiWithPasswordBlocking, ssid_, password),
        base::BindOnce(&AmeliaWifiPasswordView::OnConnectDone,
                       weak_factory_.GetWeakPtr()));
  }

  void OnConnectDone(ConnectCommandResult result) {
    connecting_ = false;
    if (result.success) {
      connected_ = true;
      if (GetWidget()) {
        GetWidget()->Close();
      }
      return;
    }
    connect_button_->SetEnabled(true);
    connect_button_->SetText(u"Connect");
    status_label_->SetEnabledColor(cros_tokens::kCrosSysError);
    std::string line = FirstLineTrimmed(result.message);
    status_label_->SetText(
        line.empty() ? u"Connection failed. Check password and try again."
                     : base::UTF8ToUTF16(line));
  }

  std::string ssid_;
  base::OnceCallback<void(bool)> on_done_;
  bool password_visible_ = false;
  bool connecting_ = false;
  bool connected_ = false;
  raw_ptr<ash::SystemTextfield> password_field_ = nullptr;
  raw_ptr<ash::PillButton> toggle_vis_button_ = nullptr;
  raw_ptr<ash::PillButton> connect_button_ = nullptr;
  raw_ptr<views::Label> status_label_ = nullptr;
  base::WeakPtrFactory<AmeliaWifiPasswordView> weak_factory_{this};
};

BEGIN_METADATA(AmeliaWifiPasswordView)
END_METADATA

}

void ShowAmeliaWifiPasswordDialog(
    const std::string& ssid,
    base::OnceCallback<void(bool connected)> on_done) {
  if (ssid.empty() || !ash::Shell::HasInstance()) {
    if (on_done) {
      std::move(on_done).Run(false);
    }
    return;
  }
  if (g_wifi_dialog_widget && !g_wifi_dialog_widget->IsClosed()) {
    g_wifi_dialog_widget->CloseNow();
  }
  g_wifi_dialog_widget = nullptr;
  g_wifi_dialog_view = nullptr;

  gfx::Rect work_area(0, 0, 1280, 720);
  if (auto* screen = display::Screen::Get()) {
    work_area = screen->GetPrimaryDisplay().work_area();
  }
  const int width = 420;
  const int height = 240;
  gfx::Rect bounds(work_area.x() + (work_area.width() - width) / 2,
                   work_area.y() + (work_area.height() - height) / 2, width,
                   height);

  auto* delegate = new AmeliaWifiPasswordView(ssid, std::move(on_done));
  g_wifi_dialog_widget = views::Widget::CreateWindowWithContext(
      delegate, ash::Shell::GetRootWindowForNewWindows(), bounds);
  if (aura::Window* win = g_wifi_dialog_widget->GetNativeWindow()) {
    win->SetProperty(ash::kHideInShelfKey, true);
  }
  g_wifi_dialog_widget->Show();
  g_wifi_dialog_widget->Activate();
}

}
