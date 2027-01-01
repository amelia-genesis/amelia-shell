#include "ash/amelia_shell/amelia_polkit_agent.h"

#include <pwd.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/public/cpp/shell_window_ids.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/memory/raw_ptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "dbus/bus.h"
#include "dbus/exported_object.h"
#include "dbus/message.h"
#include "dbus/object_path.h"
#include "dbus/object_proxy.h"
#include "ui/aura/window.h"
#include "ui/base/ime/text_edit_commands.h"
#include "ui/base/ime/text_input_type.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/base/models/simple_combobox_model.h"
#include "ui/base/mojom/ui_base_types.mojom-shared.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/touch_selection/touch_editing_controller.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/combobox/combobox.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/textfield/textfield.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/view.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash::amelia {
namespace {

constexpr char kAgentObjectPath[] = "/org/amelia/PolicyKit1/AuthenticationAgent";
constexpr char kAgentInterface[] = "org.freedesktop.PolicyKit1.AuthenticationAgent";
constexpr char kAuthorityService[] = "org.freedesktop.PolicyKit1";
constexpr char kAuthorityObjectPath[] = "/org/freedesktop/PolicyKit1/Authority";
constexpr char kAuthorityInterface[] = "org.freedesktop.PolicyKit1.Authority";
constexpr char kErrorCancelled[] = "org.freedesktop.PolicyKit1.Error.Cancelled";
constexpr char kErrorFailed[] = "org.freedesktop.PolicyKit1.Error.Failed";
constexpr int kMaxAuthAttempts = 3;

uint64_t ReadProcessStartTime() {
  std::string stat_contents;
  if (!base::ReadFileToString(base::FilePath("/proc/self/stat"),
                              &stat_contents)) {
    return 0;
  }
  size_t close_paren = stat_contents.rfind(')');
  if (close_paren == std::string::npos || close_paren + 2 >= stat_contents.size()) {
    return 0;
  }
  std::vector<std::string_view> fields = base::SplitStringPiece(
      std::string_view(stat_contents).substr(close_paren + 2), " ",
      base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  if (fields.size() <= 19) {
    return 0;
  }
  uint64_t start_time = 0;
  if (!base::StringToUint64(fields[19], &start_time)) {
    return 0;
  }
  return start_time;
}

void WritePolkitSubject(dbus::MessageWriter* writer,
                        const std::string& resolved_session_id) {
  dbus::MessageWriter subject_writer(nullptr);
  writer->OpenStruct(&subject_writer);

  const char* session_id_env = std::getenv("XDG_SESSION_ID");
  std::string session_id =
      (session_id_env && *session_id_env) ? session_id_env : resolved_session_id;
  if (!session_id.empty()) {
    subject_writer.AppendString("unix-session");
    dbus::MessageWriter details_writer(nullptr);
    subject_writer.OpenArray("{sv}", &details_writer);
    dbus::MessageWriter entry_writer(nullptr);
    details_writer.OpenDictEntry(&entry_writer);
    entry_writer.AppendString("session-id");
    entry_writer.AppendVariantOfString(session_id);
    details_writer.CloseContainer(&entry_writer);
    subject_writer.CloseContainer(&details_writer);
  } else {
    subject_writer.AppendString("unix-process");
    dbus::MessageWriter details_writer(nullptr);
    subject_writer.OpenArray("{sv}", &details_writer);

    {
      dbus::MessageWriter entry_writer(nullptr);
      details_writer.OpenDictEntry(&entry_writer);
      entry_writer.AppendString("pid");
      entry_writer.AppendVariantOfUint32(static_cast<uint32_t>(getpid()));
      details_writer.CloseContainer(&entry_writer);
    }
    {
      dbus::MessageWriter entry_writer(nullptr);
      details_writer.OpenDictEntry(&entry_writer);
      entry_writer.AppendString("start-time");
      entry_writer.AppendVariantOfUint64(ReadProcessStartTime());
      details_writer.CloseContainer(&entry_writer);
    }
    {
      dbus::MessageWriter entry_writer(nullptr);
      details_writer.OpenDictEntry(&entry_writer);
      entry_writer.AppendString("uid");
      entry_writer.AppendVariantOfInt32(static_cast<int32_t>(getuid()));
      details_writer.CloseContainer(&entry_writer);
    }

    subject_writer.CloseContainer(&details_writer);
  }

  writer->CloseContainer(&subject_writer);
}

std::string ResolveLocale() {
  const char* lang = std::getenv("LC_ALL");
  if (!lang || !*lang) {
    lang = std::getenv("LANG");
  }
  if (!lang || !*lang) {
    return "en_US.UTF-8";
  }
  return lang;
}

std::optional<PolkitIdentity> IdentityFromUid(uint32_t uid) {
  struct passwd* pw = getpwuid(static_cast<uid_t>(uid));
  if (!pw || !pw->pw_name || !*pw->pw_name) {
    return std::nullopt;
  }
  PolkitIdentity id;
  id.uid = uid;
  id.username = pw->pw_name;
  id.display_name = pw->pw_name;
  if (pw->pw_gecos && *pw->pw_gecos) {
    std::string_view gecos(pw->pw_gecos);
    size_t comma = gecos.find(',');
    std::string_view full_name =
        comma == std::string_view::npos ? gecos : gecos.substr(0, comma);
    if (!full_name.empty()) {
      id.display_name = std::string(full_name) + " (" + id.username + ")";
    }
  }
  return id;
}

class PolkitPasswordField final : public ash::SystemTextfield {
  METADATA_HEADER(PolkitPasswordField, ash::SystemTextfield)

 public:
  PolkitPasswordField()
      : ash::SystemTextfield(ash::SystemTextfield::Type::kMedium) {
    SetTextInputType(ui::TEXT_INPUT_TYPE_PASSWORD);
    SetBackgroundMode(ash::SystemTextfield::BackgroundMode::kAlways);
  }

  PolkitPasswordField(const PolkitPasswordField&) = delete;
  PolkitPasswordField& operator=(const PolkitPasswordField&) = delete;
  ~PolkitPasswordField() override = default;

  bool IsTextEditCommandEnabled(ui::TextEditCommand command) const override {
    if (command == ui::TextEditCommand::PASTE ||
        command == ui::TextEditCommand::UNDO ||
        command == ui::TextEditCommand::REDO) {
      return false;
    }
    return ash::SystemTextfield::IsTextEditCommandEnabled(command);
  }

  bool IsCommandIdEnabled(int command_id, bool can_paste) const override {
    if (command_id ==
            std::to_underlying(ui::TouchEditable::MenuCommands::kPaste) ||
        command_id == views::Textfield::kUndo) {
      return false;
    }
    return ash::SystemTextfield::IsCommandIdEnabled(command_id, can_paste);
  }

  bool IsCommandIdEnabled(int command_id) const override {
    if (command_id ==
            std::to_underlying(ui::TouchEditable::MenuCommands::kPaste) ||
        command_id == views::Textfield::kUndo) {
      return false;
    }
    return ash::SystemTextfield::IsCommandIdEnabled(command_id);
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    if (event.IsOnlyMiddleMouseButton()) {
      return true;
    }
    if (!IsActive() && event.IsOnlyLeftMouseButton()) {
      SetActive(true);
    }
    return ash::SystemTextfield::OnMousePressed(event);
  }

  bool CanDrop(const ui::OSExchangeData& data) override { return false; }
};

BEGIN_METADATA(PolkitPasswordField)
END_METADATA

}

struct AmeliaPolkitAgent::PendingRequest {
  std::string action_id;
  std::string message;
  std::string icon_name;
  std::string cookie;
  std::vector<PolkitIdentity> identities;
  dbus::ExportedObject::ResponseSender sender;
  std::unique_ptr<dbus::Response> success_reply;
  std::unique_ptr<dbus::ErrorResponse> cancel_reply;
  std::unique_ptr<dbus::ErrorResponse> fail_reply;
};

class PolkitDialogView final : public views::View,
                               public views::TextfieldController {
  METADATA_HEADER(PolkitDialogView, views::View)

 public:
  PolkitDialogView(const std::string& message,
                   const std::vector<PolkitIdentity>& identities,
                   base::RepeatingCallback<void(std::string)> on_submit,
                   base::RepeatingCallback<void(size_t)> on_identity_changed,
                   base::RepeatingClosure on_cancel)
      : on_submit_(std::move(on_submit)),
        on_identity_changed_(std::move(on_identity_changed)),
        on_cancel_(std::move(on_cancel)) {
    SetBackground(views::CreateSolidBackground(
        cros_tokens::kCrosSysSystemBaseElevatedOpaque));
    SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(20, 24)));

    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(), 12));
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
        ash::kLockScreenAlertIcon, cros_tokens::kCrosSysPrimary, 24));

    auto* title_col = header->AddChildView(std::make_unique<views::View>());
    title_col->SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(), 2));
    header_layout->SetFlexForView(title_col, 1);

    auto* title = title_col->AddChildView(
        std::make_unique<views::Label>(u"Authentication Required"));
    title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosTitle1, *title);

    auto* msg_label = AddChildView(std::make_unique<views::Label>(
        base::UTF8ToUTF16(message.empty()
                              ? "Authentication is needed to perform this action."
                              : message)));
    msg_label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    msg_label->SetMultiLine(true);
    msg_label->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody2,
                                               *msg_label);

    if (identities.size() > 1) {
      std::vector<ui::SimpleComboboxModel::Item> items;
      items.reserve(identities.size());
      for (const PolkitIdentity& id : identities) {
        items.emplace_back(base::UTF8ToUTF16(id.display_name));
      }
      identity_box_ = AddChildView(std::make_unique<views::Combobox>(
          std::make_unique<ui::SimpleComboboxModel>(std::move(items))));
      identity_box_->SetSelectedIndex(0);
      identity_box_->SetCallback(base::BindRepeating(
          &PolkitDialogView::HandleIdentityChanged, base::Unretained(this)));
    } else if (!identities.empty()) {
      auto* user_label = AddChildView(std::make_unique<views::Label>(
          u"User: " + base::UTF8ToUTF16(identities[0].display_name)));
      user_label->SetHorizontalAlignment(gfx::ALIGN_LEFT);
      user_label->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
      ash::TypographyProvider::Get()->StyleLabel(
          ash::TypographyToken::kCrosBody2, *user_label);
    }

    password_field_ = AddChildView(std::make_unique<PolkitPasswordField>());
    password_field_->SetPlaceholderText(u"Password");
    password_field_->set_controller(this);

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

    cancel_button_ = actions->AddChildView(std::make_unique<ash::PillButton>(
        on_cancel_, u"Cancel", ash::PillButton::Type::kSecondaryWithoutIcon));

    auth_button_ = actions->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&PolkitDialogView::HandleSubmit,
                            base::Unretained(this)),
        u"Authenticate", ash::PillButton::Type::kPrimaryWithoutIcon));
  }

  ~PolkitDialogView() override = default;

  views::View* password_field() { return password_field_; }

  void SetPrompt(bool echo_on, const std::string& prompt) {
    if (!password_field_) {
      return;
    }
    password_field_->SetTextInputType(echo_on ? ui::TEXT_INPUT_TYPE_TEXT
                                              : ui::TEXT_INPUT_TYPE_PASSWORD);
    if (!prompt.empty()) {
      password_field_->SetPlaceholderText(base::UTF8ToUTF16(prompt));
    }
    password_field_->SetEnabled(true);
    if (auth_button_) {
      auth_button_->SetEnabled(true);
      auth_button_->SetText(u"Authenticate");
    }
    password_field_->SetActive(true);
    password_field_->RequestFocus();
  }

  void SetStatus(bool is_error, const std::string& text) {
    if (!status_label_) {
      return;
    }
    status_label_->SetEnabledColor(is_error ? cros_tokens::kCrosSysError
                                            : cros_tokens::kCrosSysOnSurfaceVariant);
    status_label_->SetText(base::UTF8ToUTF16(text));
    UpdateWidgetHeightIfNeeded();
  }

  void ClearAndFocusPassword() {
    if (password_field_) {
      password_field_->SetTextInputType(ui::TEXT_INPUT_TYPE_PASSWORD);
      password_field_->SetPlaceholderText(u"Password");
      password_field_->SetText(u"");
      password_field_->ClearEditHistory();
      password_field_->SetEnabled(true);
      password_field_->SetActive(true);
      password_field_->RequestFocus();
    }
    if (auth_button_) {
      auth_button_->SetEnabled(true);
      auth_button_->SetText(u"Authenticate");
    }
  }

  bool HandleKeyEvent(views::Textfield* sender,
                      const ui::KeyEvent& key_event) override {
    if (key_event.type() == ui::EventType::kKeyPressed) {
      if (key_event.key_code() == ui::VKEY_RETURN) {
        HandleSubmit();
        return true;
      }
      if (key_event.key_code() == ui::VKEY_ESCAPE) {
        if (on_cancel_) {
          on_cancel_.Run();
        }
        return true;
      }
    }
    return false;
  }

 private:
  void HandleIdentityChanged() {
    if (!identity_box_ || !on_identity_changed_) {
      return;
    }
    std::optional<size_t> index = identity_box_->GetSelectedIndex();
    if (index.has_value()) {
      on_identity_changed_.Run(*index);
    }
  }

  void HandleSubmit() {
    if (!password_field_ || !on_submit_) {
      return;
    }
    std::string password = base::UTF16ToUTF8(password_field_->GetText());
    password_field_->SetText(u"");
    password_field_->ClearEditHistory();
    password_field_->SetEnabled(false);
    if (auth_button_) {
      auth_button_->SetEnabled(false);
      auth_button_->SetText(u"Checking...");
    }
    SetStatus(false, "Verifying credentials...");
    on_submit_.Run(std::move(password));
  }

  void UpdateWidgetHeightIfNeeded() {
    views::Widget* widget = GetWidget();
    if (!widget || widget->IsClosed()) {
      return;
    }
    gfx::Rect bounds = widget->GetWindowBoundsInScreen();
    const int width = bounds.width() > 0 ? bounds.width() : 440;
    gfx::Rect work_area(0, 0, 1280, 720);
    if (auto* screen = display::Screen::Get()) {
      work_area = screen->GetPrimaryDisplay().work_area();
    }
    const int max_height = std::max(bounds.height(), work_area.height() - 48);
    const int desired_height = std::min(
        max_height, std::max(bounds.height(), GetHeightForWidth(width)));
    if (desired_height > bounds.height()) {
      bounds.set_y(std::max(
          work_area.y(),
          work_area.y() + (work_area.height() - desired_height) / 2));
      bounds.set_height(desired_height);
      widget->SetBounds(bounds);
    }
  }

  base::RepeatingCallback<void(std::string)> on_submit_;
  base::RepeatingCallback<void(size_t)> on_identity_changed_;
  base::RepeatingClosure on_cancel_;
  raw_ptr<views::Combobox> identity_box_ = nullptr;
  raw_ptr<PolkitPasswordField> password_field_ = nullptr;
  raw_ptr<views::Label> status_label_ = nullptr;
  raw_ptr<ash::PillButton> cancel_button_ = nullptr;
  raw_ptr<ash::PillButton> auth_button_ = nullptr;
};

BEGIN_METADATA(PolkitDialogView)
END_METADATA

AmeliaPolkitAgent::AmeliaPolkitAgent() = default;

AmeliaPolkitAgent::~AmeliaPolkitAgent() {
  Stop();
}

void AmeliaPolkitAgent::Start(scoped_refptr<dbus::Bus> system_bus) {
  if (!system_bus || system_bus_) {
    return;
  }
  stopping_ = false;
  resolving_session_ = false;
  resolved_session_id_.clear();
  system_bus_ = std::move(system_bus);
  exported_methods_count_ = 0;

  authority_proxy_ = system_bus_->GetObjectProxy(
      kAuthorityService, dbus::ObjectPath(kAuthorityObjectPath));

  dbus::ObjectProxy* dbus_proxy = system_bus_->GetObjectProxy(
      "org.freedesktop.DBus", dbus::ObjectPath("/org/freedesktop/DBus"));
  dbus_proxy->ConnectToSignal(
      "org.freedesktop.DBus", "NameOwnerChanged",
      base::BindRepeating(&AmeliaPolkitAgent::OnNameOwnerChanged,
                          weak_factory_.GetWeakPtr()),
      base::BindOnce(&AmeliaPolkitAgent::OnSignalConnected,
                     weak_factory_.GetWeakPtr()));

  exported_object_ =
      system_bus_->GetExportedObject(dbus::ObjectPath(kAgentObjectPath));
  exported_object_->ExportMethod(
      kAgentInterface, "BeginAuthentication",
      base::BindRepeating(&AmeliaPolkitAgent::OnBeginAuthentication,
                          weak_factory_.GetWeakPtr()),
      base::BindOnce(&AmeliaPolkitAgent::OnMethodExported,
                     weak_factory_.GetWeakPtr()));
  exported_object_->ExportMethod(
      kAgentInterface, "CancelAuthentication",
      base::BindRepeating(&AmeliaPolkitAgent::OnCancelAuthentication,
                          weak_factory_.GetWeakPtr()),
      base::BindOnce(&AmeliaPolkitAgent::OnMethodExported,
                     weak_factory_.GetWeakPtr()));
}

void AmeliaPolkitAgent::Stop() {
  if (stopping_) {
    return;
  }
  stopping_ = true;

  if (helper_session_) {
    helper_session_->Cancel();
    helper_session_.reset();
  }
  CloseActiveDialog();

  if (active_request_) {
    if (active_request_->sender && active_request_->cancel_reply) {
      std::move(active_request_->sender)
          .Run(std::move(active_request_->cancel_reply));
    }
    active_request_.reset();
  }
  while (!queue_.empty()) {
    auto req = std::move(queue_.front());
    queue_.pop_front();
    if (req->sender && req->cancel_reply) {
      std::move(req->sender).Run(std::move(req->cancel_reply));
    }
  }

  if (registered_) {
    UnregisterWithAuthority();
    registered_ = false;
  }
  if (system_bus_ && exported_object_) {
    system_bus_->UnregisterExportedObject(dbus::ObjectPath(kAgentObjectPath));
  }
  exported_object_ = nullptr;
  authority_proxy_ = nullptr;
  system_bus_.reset();
}

void AmeliaPolkitAgent::SetLocked(bool locked) {
  locked_ = locked;
  if (!locked_) {
    return;
  }
  while (!queue_.empty()) {
    auto req = std::move(queue_.front());
    queue_.pop_front();
    if (req->sender && req->cancel_reply) {
      std::move(req->sender).Run(std::move(req->cancel_reply));
    }
  }
  if (active_request_) {
    CancelActiveRequest("Authentication cancelled while screen is locked.");
  }
}

void AmeliaPolkitAgent::OnMethodExported(const std::string& interface_name,
                                         const std::string& method_name,
                                         bool success) {
  if (stopping_) {
    return;
  }
  if (!success) {
    LOG(WARNING) << "Amelia polkit agent failed to export " << interface_name
                 << "." << method_name;
    return;
  }
  ++exported_methods_count_;
  if (exported_methods_count_ == 2) {
    RegisterWithAuthority();
  }
}

void AmeliaPolkitAgent::OnSignalConnected(const std::string& interface_name,
                                          const std::string& signal_name,
                                          bool success) {
  if (!success) {
    LOG(WARNING) << "Amelia polkit agent failed to connect " << interface_name
                 << "." << signal_name;
  }
}

void AmeliaPolkitAgent::OnNameOwnerChanged(dbus::Signal* signal) {
  if (stopping_ || !signal || exported_methods_count_ < 2) {
    return;
  }
  dbus::MessageReader reader(signal);
  std::string name;
  std::string old_owner;
  std::string new_owner;
  if (!reader.PopString(&name) || !reader.PopString(&old_owner) ||
      !reader.PopString(&new_owner)) {
    return;
  }
  if (name == kAuthorityService) {
    registered_ = false;
    if (!new_owner.empty()) {
      RegisterWithAuthority();
    }
  }
}

void AmeliaPolkitAgent::RegisterWithAuthority() {
  if (stopping_ || !authority_proxy_) {
    return;
  }
  const char* session_id_env = std::getenv("XDG_SESSION_ID");
  if ((!session_id_env || !*session_id_env) && resolved_session_id_.empty() &&
      !resolving_session_ && system_bus_) {
    resolving_session_ = true;
    dbus::ObjectProxy* login_manager = system_bus_->GetObjectProxy(
        "org.freedesktop.login1", dbus::ObjectPath("/org/freedesktop/login1"));
    dbus::MethodCall get_session_call("org.freedesktop.login1.Manager",
                                      "GetSessionByPID");
    dbus::MessageWriter get_writer(&get_session_call);
    get_writer.AppendUint32(static_cast<uint32_t>(getpid()));
    login_manager->CallMethod(
        &get_session_call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
        base::BindOnce(&AmeliaPolkitAgent::OnLogindSessionResolved,
                       weak_factory_.GetWeakPtr()));
    return;
  }
  dbus::MethodCall call(kAuthorityInterface, "RegisterAuthenticationAgent");
  dbus::MessageWriter writer(&call);
  WritePolkitSubject(&writer, resolved_session_id_);
  writer.AppendString(ResolveLocale());
  writer.AppendString(kAgentObjectPath);
  authority_proxy_->CallMethod(
      &call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
      base::BindOnce(&AmeliaPolkitAgent::OnRegisterResponse,
                     weak_factory_.GetWeakPtr()));
}

void AmeliaPolkitAgent::OnLogindSessionResolved(dbus::Response* response) {
  if (stopping_) {
    return;
  }
  if (!response || !system_bus_) {
    RegisterWithAuthority();
    return;
  }
  dbus::MessageReader reader(response);
  dbus::ObjectPath session_path;
  if (!reader.PopObjectPath(&session_path) || !session_path.IsValid()) {
    RegisterWithAuthority();
    return;
  }
  dbus::ObjectProxy* session_proxy =
      system_bus_->GetObjectProxy("org.freedesktop.login1", session_path);
  dbus::MethodCall id_call("org.freedesktop.DBus.Properties", "Get");
  dbus::MessageWriter writer(&id_call);
  writer.AppendString("org.freedesktop.login1.Session");
  writer.AppendString("Id");
  session_proxy->CallMethod(
      &id_call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
      base::BindOnce(&AmeliaPolkitAgent::OnLogindSessionIdLoaded,
                     weak_factory_.GetWeakPtr()));
}

void AmeliaPolkitAgent::OnLogindSessionIdLoaded(dbus::Response* response) {
  if (stopping_) {
    return;
  }
  if (response) {
    dbus::MessageReader reader(response);
    std::string id;
    if (reader.PopVariantOfString(&id) && !id.empty()) {
      resolved_session_id_ = std::move(id);
    }
  }
  RegisterWithAuthority();
}

void AmeliaPolkitAgent::UnregisterWithAuthority() {
  if (!authority_proxy_) {
    return;
  }
  dbus::MethodCall call(kAuthorityInterface, "UnregisterAuthenticationAgent");
  dbus::MessageWriter writer(&call);
  WritePolkitSubject(&writer, resolved_session_id_);
  writer.AppendString(kAgentObjectPath);
  authority_proxy_->CallMethod(&call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
                               base::DoNothing());
}

void AmeliaPolkitAgent::OnRegisterResponse(dbus::Response* response) {
  if (stopping_) {
    return;
  }
  if (!response) {
    registered_ = false;
    LOG(WARNING) << "Amelia polkit agent registration failed.";
    return;
  }
  registered_ = true;
  LOG(INFO) << "Amelia polkit authentication agent registered.";
}

void AmeliaPolkitAgent::OnBeginAuthentication(
    dbus::MethodCall* method_call,
    dbus::ExportedObject::ResponseSender sender) {
  auto req = std::make_unique<PendingRequest>();
  req->sender = std::move(sender);
  req->success_reply = dbus::Response::FromMethodCall(method_call);
  req->cancel_reply = dbus::ErrorResponse::FromMethodCall(
      method_call, kErrorCancelled,
      "Authentication dialog was dismissed by the user.");
  req->fail_reply = dbus::ErrorResponse::FromMethodCall(
      method_call, kErrorFailed, "Authentication failed.");

  if (stopping_ || locked_) {
    std::move(req->sender).Run(std::move(req->cancel_reply));
    return;
  }

  dbus::MessageReader reader(method_call);
  if (!reader.PopString(&req->action_id) || !reader.PopString(&req->message) ||
      !reader.PopString(&req->icon_name)) {
    std::move(req->sender).Run(std::move(req->fail_reply));
    return;
  }

  dbus::MessageReader details_reader(nullptr);
  if (!reader.PopArray(&details_reader)) {
    std::move(req->sender).Run(std::move(req->fail_reply));
    return;
  }
  while (details_reader.HasMoreData()) {
    dbus::MessageReader entry_reader(nullptr);
    if (!details_reader.PopDictEntry(&entry_reader)) {
      break;
    }
    std::string k;
    std::string v;
    entry_reader.PopString(&k);
    entry_reader.PopString(&v);
  }

  if (!reader.PopString(&req->cookie)) {
    std::move(req->sender).Run(std::move(req->fail_reply));
    return;
  }

  dbus::MessageReader identities_reader(nullptr);
  if (reader.PopArray(&identities_reader)) {
    while (identities_reader.HasMoreData()) {
      dbus::MessageReader identity_struct(nullptr);
      if (!identities_reader.PopStruct(&identity_struct)) {
        break;
      }
      std::string kind;
      if (!identity_struct.PopString(&kind)) {
        continue;
      }
      dbus::MessageReader id_details(nullptr);
      if (!identity_struct.PopArray(&id_details)) {
        continue;
      }
      std::optional<uint32_t> uid;
      while (id_details.HasMoreData()) {
        dbus::MessageReader entry(nullptr);
        if (!id_details.PopDictEntry(&entry)) {
          break;
        }
        std::string key;
        if (!entry.PopString(&key)) {
          continue;
        }
        if (kind == "unix-user" && key == "uid") {
          uint32_t parsed_uid = 0;
          if (entry.PopVariantOfUint32(&parsed_uid)) {
            uid = parsed_uid;
          }
        }
      }
      if (uid.has_value()) {
        if (std::optional<PolkitIdentity> resolved = IdentityFromUid(*uid)) {
          req->identities.push_back(std::move(*resolved));
        }
      }
    }
  }

  if (req->identities.empty()) {
    if (std::optional<PolkitIdentity> fallback =
            IdentityFromUid(static_cast<uint32_t>(getuid()))) {
      req->identities.push_back(std::move(*fallback));
    }
  }

  if (req->identities.empty()) {
    std::move(req->sender).Run(std::move(req->fail_reply));
    return;
  }

  queue_.push_back(std::move(req));
  if (!active_request_) {
    ProcessNextRequest();
  }
}

void AmeliaPolkitAgent::OnCancelAuthentication(
    dbus::MethodCall* method_call,
    dbus::ExportedObject::ResponseSender sender) {
  dbus::MessageReader reader(method_call);
  std::string cookie;
  reader.PopString(&cookie);
  std::move(sender).Run(dbus::Response::FromMethodCall(method_call));

  if (active_request_ && active_request_->cookie == cookie) {
    CancelActiveRequest("Authentication cancelled by PolicyKit.");
    return;
  }
  for (auto it = queue_.begin(); it != queue_.end(); ++it) {
    if ((*it)->cookie == cookie) {
      auto req = std::move(*it);
      queue_.erase(it);
      if (req->sender && req->cancel_reply) {
        std::move(req->sender).Run(std::move(req->cancel_reply));
      }
      break;
    }
  }
}

void AmeliaPolkitAgent::ProcessNextRequest() {
  if (stopping_ || active_request_ || queue_.empty()) {
    return;
  }
  if (!ash::Shell::HasInstance() || !ash::Shell::GetPrimaryRootWindow()) {
    auto req = std::move(queue_.front());
    queue_.pop_front();
    if (req->sender && req->fail_reply) {
      std::move(req->sender).Run(std::move(req->fail_reply));
    }
    ProcessNextRequest();
    return;
  }

  active_request_ = std::move(queue_.front());
  queue_.pop_front();
  selected_identity_index_ = 0;
  attempts_remaining_ = kMaxAuthAttempts;
  awaiting_prompt_ = false;

  auto contents = std::make_unique<PolkitDialogView>(
      active_request_->message, active_request_->identities,
      base::BindRepeating(&AmeliaPolkitAgent::SubmitPassword,
                          weak_factory_.GetWeakPtr()),
      base::BindRepeating(&AmeliaPolkitAgent::SelectIdentity,
                          weak_factory_.GetWeakPtr()),
      base::BindRepeating(&AmeliaPolkitAgent::CancelActiveRequestIfCookieMatches,
                          weak_factory_.GetWeakPtr(), active_request_->cookie,
                          std::string("Authentication cancelled by user.")));
  dialog_view_ = contents.get();

  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  dialog_delegate_ = std::make_unique<views::WidgetDelegate>();
  dialog_delegate_->SetModalType(ui::mojom::ModalType::kSystem);
  dialog_view_ = dialog_delegate_->SetContentsView(std::move(contents));
  dialog_delegate_->SetInitiallyFocusedView(dialog_view_->password_field());
  params.delegate = dialog_delegate_.get();
  params.parent = ash::Shell::GetPrimaryRootWindow()->GetChildById(
      ash::kShellWindowId_SystemModalContainer);
  params.name = "AmeliaPolkitDialog";

  gfx::Rect work_area(0, 0, 1280, 720);
  if (auto* screen = display::Screen::Get()) {
    work_area = screen->GetPrimaryDisplay().work_area();
  }
  const int width = 440;
  const int min_height = active_request_->identities.size() > 1 ? 320 : 280;
  const int max_height = std::max(min_height, work_area.height() - 48);
  const int preferred_height = dialog_view_->GetHeightForWidth(width) + 24;
  const int height = std::clamp(preferred_height, min_height, max_height);
  params.bounds =
      gfx::Rect(work_area.x() + (work_area.width() - width) / 2,
                work_area.y() + (work_area.height() - height) / 2, width,
                height);

  dialog_widget_ = std::make_unique<views::Widget>();
  dialog_widget_->Init(std::move(params));
  dialog_widget_observation_.Observe(dialog_widget_.get());
  if (aura::Window* win = dialog_widget_->GetNativeWindow()) {
    win->SetProperty(ash::kHideInShelfKey, true);
  }
  dialog_widget_->Show();
  dialog_widget_->Activate();

  StartHelperForCurrentIdentity();
}

void AmeliaPolkitAgent::OnWidgetDestroying(views::Widget* widget) {
  if (widget != dialog_widget_.get()) {
    return;
  }
  dialog_widget_observation_.Reset();
  dialog_view_ = nullptr;
  if (!closing_dialog_ && active_request_) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&AmeliaPolkitAgent::CancelActiveRequestIfCookieMatches,
                       weak_factory_.GetWeakPtr(), active_request_->cookie,
                       std::string("Authentication dialog closed.")));
  }
}

void AmeliaPolkitAgent::StartHelperForCurrentIdentity() {
  if (!active_request_ ||
      selected_identity_index_ >= active_request_->identities.size()) {
    return;
  }
  if (helper_session_) {
    helper_session_->Cancel();
    helper_session_.reset();
  }
  const uint64_t serial = ++session_serial_;
  awaiting_prompt_ = false;
  helper_session_ = std::make_unique<AmeliaPolkitHelperSession>();
  const std::string& username =
      active_request_->identities[selected_identity_index_].username;
  helper_session_->Start(
      username, active_request_->cookie,
      base::BindRepeating(&AmeliaPolkitAgent::OnHelperPrompt,
                          weak_factory_.GetWeakPtr(), serial),
      base::BindRepeating(&AmeliaPolkitAgent::OnHelperMessage,
                          weak_factory_.GetWeakPtr(), serial),
      base::BindOnce(&AmeliaPolkitAgent::OnHelperComplete,
                     weak_factory_.GetWeakPtr(), serial));
}

void AmeliaPolkitAgent::OnHelperPrompt(uint64_t session_serial,
                                       bool echo_on,
                                       std::string prompt) {
  if (session_serial != session_serial_ || !active_request_) {
    return;
  }
  awaiting_prompt_ = true;
  if (dialog_view_) {
    dialog_view_->SetPrompt(echo_on, prompt);
  }
}

void AmeliaPolkitAgent::OnHelperMessage(uint64_t session_serial,
                                        bool is_error,
                                        std::string message) {
  if (session_serial != session_serial_ || !active_request_) {
    return;
  }
  if (dialog_view_ && !message.empty()) {
    dialog_view_->SetStatus(is_error, message);
  }
}

void AmeliaPolkitAgent::OnHelperComplete(uint64_t session_serial,
                                         PolkitHelperResult result,
                                         std::string error_detail) {
  if (session_serial != session_serial_ || !active_request_) {
    return;
  }
  helper_session_.reset();
  awaiting_prompt_ = false;

  if (result == PolkitHelperResult::kAuthenticated) {
    FinishActiveRequest(RequestOutcome::kAuthenticated, "");
    return;
  }

  if (result == PolkitHelperResult::kAuthFailed) {
    --attempts_remaining_;
    if (attempts_remaining_ > 0) {
      if (dialog_view_) {
        dialog_view_->SetStatus(
            true, error_detail.empty()
                      ? "Authentication failed. Please try again."
                      : error_detail);
        dialog_view_->ClearAndFocusPassword();
      }
      StartHelperForCurrentIdentity();
      return;
    }
  }

  FinishActiveRequest(RequestOutcome::kFailed, error_detail);
}

void AmeliaPolkitAgent::SubmitPassword(std::string password) {
  if (!active_request_ || !helper_session_) {
    SecureZeroString(&password);
    return;
  }
  if (!awaiting_prompt_) {
    SecureZeroString(&password);
    if (dialog_view_) {
      dialog_view_->SetStatus(false, "Waiting for authentication helper...");
      dialog_view_->ClearAndFocusPassword();
    }
    return;
  }
  awaiting_prompt_ = false;
  helper_session_->SubmitResponse(std::move(password));
}

void AmeliaPolkitAgent::SelectIdentity(size_t index) {
  if (!active_request_ || index >= active_request_->identities.size() ||
      index == selected_identity_index_) {
    return;
  }
  selected_identity_index_ = index;
  attempts_remaining_ = kMaxAuthAttempts;
  if (dialog_view_) {
    dialog_view_->SetStatus(false, "");
    dialog_view_->ClearAndFocusPassword();
  }
  StartHelperForCurrentIdentity();
}

void AmeliaPolkitAgent::CancelActiveRequest(const std::string& reason) {
  if (!active_request_) {
    return;
  }
  ++session_serial_;
  if (helper_session_) {
    helper_session_->Cancel();
    helper_session_.reset();
  }
  FinishActiveRequest(RequestOutcome::kCancelled, reason);
}

void AmeliaPolkitAgent::CancelActiveRequestIfCookieMatches(
    const std::string& cookie,
    const std::string& reason) {
  if (!active_request_ || active_request_->cookie != cookie) {
    return;
  }
  CancelActiveRequest(reason);
}

void AmeliaPolkitAgent::CloseActiveDialog() {
  closing_dialog_ = true;
  dialog_widget_observation_.Reset();
  dialog_view_ = nullptr;
  if (dialog_widget_) {
    if (!dialog_widget_->IsClosed()) {
      dialog_widget_->CloseNow();
    }
    dialog_widget_.reset();
  }
  dialog_delegate_.reset();
  closing_dialog_ = false;
}

void AmeliaPolkitAgent::FinishActiveRequest(RequestOutcome outcome,
                                            const std::string& reason) {
  if (!active_request_) {
    return;
  }
  auto req = std::move(active_request_);
  CloseActiveDialog();
  if (req->sender) {
    switch (outcome) {
      case RequestOutcome::kAuthenticated:
        if (req->success_reply) {
          std::move(req->sender).Run(std::move(req->success_reply));
        }
        break;
      case RequestOutcome::kCancelled:
        if (req->cancel_reply) {
          std::move(req->sender).Run(std::move(req->cancel_reply));
        }
        break;
      case RequestOutcome::kFailed:
        if (req->fail_reply) {
          std::move(req->sender).Run(std::move(req->fail_reply));
        }
        break;
    }
  }
  if (!reason.empty()) {
    LOG(INFO) << "Amelia polkit request finished: " << reason;
  }
  ProcessNextRequest();
}

}
