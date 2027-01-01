// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ash/accessibility/accessibility_controller.h"
#include "ash/amelia_shell/amelia_app_list_client.h"
#include "ash/amelia_shell/amelia_audio_client.h"
#include "ash/amelia_shell/amelia_capture_transport.h"
#include "ash/amelia_shell/amelia_context_factory.h"
#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_file_picker.h"
#include "ash/amelia_shell/amelia_input_method_bridge.h"
#include "ash/amelia_shell/amelia_lock_authenticator.h"
#include "ash/amelia_shell/amelia_network_config.h"
#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_shell/amelia_personalization_window.h"
#include "ash/amelia_shell/amelia_polkit_agent.h"
#include "ash/amelia_shell/amelia_portal_bridge.h"
#include "ash/amelia_shell/amelia_power_client.h"
#include "ash/amelia_shell/amelia_session_lock.h"
#include "ash/amelia_shell/amelia_settings_window.h"
#include "ash/amelia_shell/amelia_shelf_controller.h"
#include "ash/amelia_shell/amelia_shell_delegate.h"
#include "ash/amelia_shell/amelia_shell_ipc.h"
#include "ash/amelia_shell/amelia_theme_sync.h"
#include "ash/amelia_shell/amelia_wallpaper_manager.h"
#include "ash/amelia_shell/amelia_wifi_dialog.h"
#include "ash/app_list/app_list_controller_impl.h"
#include "ash/constants/ash_paths.h"
#include "ash/constants/ash_pref_names.h"
#include "ash/host/ash_window_tree_host.h"
#include "ash/keyboard/ui/keyboard_ui.h"
#include "ash/keyboard/ui/keyboard_ui_factory.h"
#include "ash/login/ui/lock_screen.h"
#include "ash/public/cpp/accessibility_controller_client.h"
#include "ash/public/cpp/ambient/ambient_client.h"
#include "ash/public/cpp/ash_prefs.h"
#include "ash/public/cpp/child_accounts/parent_access_controller.h"
#include "ash/public/cpp/login_screen.h"
#include "ash/public/cpp/login_screen_client.h"
#include "ash/public/cpp/login_screen_model.h"
#include "ash/public/cpp/login_types.h"
#include "ash/public/cpp/new_window_delegate.h"
#include "ash/public/cpp/session/session_controller.h"
#include "ash/public/cpp/session/session_controller_client.h"
#include "ash/public/cpp/session/session_types.h"
#include "ash/public/cpp/shelf_prefs.h"
#include "ash/public/cpp/system_tray_client.h"
#include "ash/public/cpp/wallpaper/wallpaper_controller.h"
#include "ash/public/cpp/wallpaper/wallpaper_controller_client.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/session/session_controller_impl.h"
#include "ash/shell.h"
#include "ash/shell_init_params.h"
#include "ash/style/color_palette_controller.h"
#include "ash/style/dark_light_mode_controller_impl.h"
#include "ash/style/pill_button.h"
#include "ash/style/typography.h"
#include "ash/system/model/system_tray_model.h"
#include "ash/system/night_light/night_light_controller_impl.h"
#include "ash/wallpaper/wallpaper_controller_impl.h"
#include "chromeos/ash/components/login/auth/auth_events_recorder.h"
#include "base/at_exit.h"
#include "base/base_paths.h"
#include "base/command_line.h"
#include "base/debug/stack_trace.h"
#include "base/environment.h"
#include "base/feature_list.h"
#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/i18n/icu_util.h"
#include "base/i18n/language_tag.h"
#include "base/logging.h"
#include "base/logging/logging_settings.h"
#include "base/memory/discardable_memory.h"
#include "base/memory/discardable_memory_allocator.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "base/memory_coordinator/dummy_memory_consumer_registry.h"
#include "base/memory_coordinator/memory_consumer_registry.h"
#include "base/message_loop/message_pump_type.h"
#include "base/observer_list.h"
#include "base/path_service.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/system/system_monitor.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/threading/thread.h"
#include "base/time/time.h"
#include "base/trace_event/memory_allocator_dump.h"
#include "base/trace_event/process_memory_dump.h"
#include "chromeos/ash/components/audio/audio_devices_pref_handler_stub.h"
#include "chromeos/ash/components/audio/cras_audio_handler.h"
#include "chromeos/ash/components/dbus/audio/cras_audio_client.h"
#include "chromeos/ash/components/dbus/dlcservice/fake_dlcservice_client.h"
#include "chromeos/ash/components/dbus/rgbkbd/rgbkbd_client.h"
#include "chromeos/ash/components/dbus/typecd/typecd_client.h"
#include "chromeos/ash/components/geolocation/location_fetcher.h"
#include "chromeos/ash/components/geolocation/location_provider.h"
#include "chromeos/ash/components/geolocation/system_location_provider.h"
#include "chromeos/ash/components/login/login_state/login_state.h"
#include "chromeos/ash/components/signin/identity_manager_provider.h"
#include "chromeos/ash/components/sync/sync_service_provider.h"
#include "chromeos/ash/components/system/fake_statistics_provider.h"
#include "chromeos/ash/services/bluetooth_config/in_process_instance.h"
#include "chromeos/ash/services/network_config/in_process_instance.h"
#include "chromeos/dbus/constants/dbus_paths.h"
#include "chromeos/dbus/power/power_manager_client.h"
#include "chromeos/dbus/power/power_policy_controller.h"
#include "components/account_id/account_id.h"
#include "components/exo/data_exchange_delegate.h"
#include "components/exo/display.h"
#include "components/exo/security_delegate.h"
#include "components/exo/wayland/server.h"
#include "components/exo/wm_helper.h"
#include "components/prefs/in_memory_pref_store.h"
#include "components/prefs/json_pref_store.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/pref_service_factory.h"
#include "components/session_manager/core/session_manager.h"
#include "components/viz/common/frame_sinks/copy_output_request.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/session_manager/core/session_manager_delegate.h"
#include "components/user_manager/user_manager_impl.h"
#include "dbus/bus.h"
#include "dbus/message.h"
#include "dbus/object_proxy.h"
#include "device/bluetooth/dbus/bluez_dbus_manager.h"
#include "device/bluetooth/floss/floss_dbus_manager.h"
#include "device/bluetooth/floss/floss_features.h"
#include "mojo/core/embedder/embedder.h"
#include "mojo/core/embedder/scoped_ipc_support.h"
#include "services/audio/public/cpp/sounds/global_sounds_manager.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkData.h"
#include "ui/accessibility/platform/ax_platform.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/aura/client/focus_change_observer.h"
#include "ui/aura/client/focus_client.h"
#include "ui/aura/env.h"
#include "ui/aura/window.h"
#include "ui/aura/window_delegate.h"
#include "ui/aura/window_tree_host.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/data_transfer_policy/data_transfer_endpoint.h"
#include "ui/base/hit_test.h"
#include "ui/base/ime/ash/component_extension_ime_manager.h"
#include "ui/base/ime/ash/fake_input_method_delegate.h"
#include "ui/base/ime/ash/ime_keyboard_impl.h"
#include "ui/base/ime/ash/input_method_descriptor.h"
#include "ui/base/ime/ash/input_method_manager.h"
#include "ui/base/ime/ash/input_method_util.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_paths.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/message_center/message_center.h"
#include "ui/ozone/public/ozone_platform.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/layout_provider.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget_delegate.h"
#include "ui/views/views_delegate.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"
#include "ui/views/window/frame_view.h"
#include "ui/wm/core/wm_state.h"
#include "url/gurl.h"

namespace exo::wayland {

void SetInputMethodEngineObserver(
    base::RepeatingCallback<void(bool)> on_engine_connected,
    base::RepeatingCallback<void(bool)> on_preedit_changed);
void ResetInputMethodEngineObserver();

}

namespace {

struct LinuxUserIdentity {
  std::string display_name;
  std::string email;
  std::string user_hash;
};

LinuxUserIdentity ResolveLinuxUserIdentity() {
  LinuxUserIdentity id;
  std::string username;
  std::string gecos_name;
  if (struct passwd* pw = getpwuid(getuid())) {
    if (pw->pw_name && *pw->pw_name) {
      username = pw->pw_name;
    }
    if (pw->pw_gecos && *pw->pw_gecos) {
      std::string gecos(pw->pw_gecos);
      size_t comma = gecos.find(',');
      if (comma != std::string::npos) {
        gecos = gecos.substr(0, comma);
      }
      gecos_name =
          std::string(base::TrimWhitespaceASCII(gecos, base::TRIM_ALL));
    }
  }
  if (username.empty()) {
    if (const char* env_user = std::getenv("USER"); env_user && *env_user) {
      username = env_user;
    } else {
      username = "user";
    }
  }
  char host_buf[256] = {};
  std::string hostname = "amelia";
  if (gethostname(host_buf, sizeof(host_buf) - 1) == 0 && host_buf[0] != '\0') {
    hostname = host_buf;
  }
  id.display_name = gecos_name.empty() ? username : gecos_name;
  id.email = username + "@" + hostname;
  id.user_hash = username + "-user-hash";
  return id;
}

std::unique_ptr<PrefService> CreateInMemoryPrefService(
    scoped_refptr<PrefRegistrySimple> registry) {
  PrefServiceFactory factory;
  factory.set_user_prefs(base::MakeRefCounted<InMemoryPrefStore>());
  return factory.Create(std::move(registry));
}

std::unique_ptr<PrefService> CreatePersistentPrefService(
    scoped_refptr<PrefRegistrySimple> registry,
    const base::FilePath& file_path) {
  auto store = base::MakeRefCounted<JsonPrefStore>(file_path);
  store->ReadPrefs();
  PrefServiceFactory factory;
  factory.set_user_prefs(store);
  return factory.Create(std::move(registry));
}

void RestorePersistedSettings(ash::Shell* shell,
                              PrefService* user_prefs,
                              const AccountId& account_id) {
  base::DictValue state = ash::amelia::LoadAmeliaSettingsState();
  if (std::optional<bool> dark =
          state.FindBool("ash.personalization.dark_mode")) {
    if (auto* dlm = ash::DarkLightModeControllerImpl::Get()) {
      dlm->SetAutoScheduleEnabled(false);
    }
    if (user_prefs) {
      user_prefs->SetBoolean(ash::prefs::kDarkModeEnabled, *dark);
    }
  }
  if (auto* palette = shell->color_palette_controller()) {
    const std::string* scheme_str =
        state.FindString("ash.personalization.color_scheme");
    const std::string* static_hex =
        state.FindString("ash.personalization.static_color");
    if (scheme_str && *scheme_str == "static" && static_hex &&
        static_hex->size() == 6) {
      uint32_t rgb = 0;
      if (base::HexStringToUInt(*static_hex, &rgb)) {
        palette->SetStaticColor(SkColorSetRGB((rgb >> 16) & 0xFF,
                                              (rgb >> 8) & 0xFF, rgb & 0xFF),
                                account_id, base::DoNothing());
      }
    } else if (scheme_str) {
      if (*scheme_str == "vibrant") {
        palette->SetColorScheme(ash::style::mojom::ColorScheme::kVibrant,
                                account_id, base::DoNothing());
      } else if (*scheme_str == "expressive") {
        palette->SetColorScheme(ash::style::mojom::ColorScheme::kExpressive,
                                account_id, base::DoNothing());
      } else if (*scheme_str == "neutral") {
        palette->SetColorScheme(ash::style::mojom::ColorScheme::kNeutral,
                                account_id, base::DoNothing());
      } else if (*scheme_str == "tonal_spot") {
        palette->SetColorScheme(ash::style::mojom::ColorScheme::kTonalSpot,
                                account_id, base::DoNothing());
      }
    }
  }
  if (std::optional<bool> nl = state.FindBool("ash.display.night_light")) {
    if (auto* ctrl = shell->night_light_controller()) {
      ctrl->SetEnabled(*nl);
    }
  }
  if (std::optional<bool> lc =
          state.FindBool("ash.accessibility.large_cursor")) {
    if (auto* a11y = shell->accessibility_controller()) {
      a11y->large_cursor().SetEnabled(*lc);
    }
  }
  if (std::optional<bool> hc =
          state.FindBool("ash.accessibility.high_contrast")) {
    if (auto* a11y = shell->accessibility_controller()) {
      a11y->high_contrast().SetEnabled(*hc);
    }
  }
  if (std::optional<bool> dnd = state.FindBool("ash.notifications.dnd")) {
    if (auto* mc = message_center::MessageCenter::Get()) {
      mc->SetQuietMode(*dnd);
    }
  }
}

void LaunchDetachedArgv(const std::vector<std::string>& argv) {
  if (argv.empty()) {
    return;
  }
  base::LaunchOptions opts;
  opts.allow_new_privs = true;
  opts.new_process_group = true;
  ash::amelia::ApplySessionDisplayEnv(&opts);
  base::Process proc = base::LaunchProcess(argv, opts);
  if (proc.IsValid()) {
    base::EnsureProcessGetsReaped(std::move(proc));
  }
}

bool LaunchFirstAvailable(const std::vector<std::vector<std::string>>& cmds) {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::string path_env =
      env->GetVar("PATH").value_or("/usr/local/bin:/usr/bin:/bin");
  for (const auto& cmd : cmds) {
    if (!cmd.empty() && ash::amelia::IsExecutableAvailable(cmd[0], path_env)) {
      LaunchDetachedArgv(cmd);
      return true;
    }
  }
  return false;
}

void LaunchExternalUriOrCommand(const std::string& target) {
  if (target.empty()) {
    return;
  }
  LaunchDetachedArgv({"xdg-open", target});
}

class AmeliaViewsDelegate final : public views::ViewsDelegate {
 public:
  AmeliaViewsDelegate() = default;
  ~AmeliaViewsDelegate() override = default;

  void OnBeforeWidgetInit(
      views::Widget::InitParams* params,
      views::internal::NativeWidgetDelegate* delegate) override {
    if (!params->parent && !params->context && ash::Shell::HasInstance()) {
      params->context = ash::Shell::GetRootWindowForNewWindows();
    }
  }

  std::unique_ptr<views::FrameView> CreateDefaultFrameView(
      views::Widget* widget) override {
    if (ash::Shell::HasInstance()) {
      return ash::Shell::Get()->CreateDefaultFrameView(widget);
    }
    return views::ViewsDelegate::CreateDefaultFrameView(widget);
  }
};

class AmeliaIdentityManagerProvider final
    : public ash::IdentityManagerProvider {
 public:
  signin::IdentityManager* Find(const AccountId& account_id) override {
    return nullptr;
  }
};

class AmeliaAccessibilityControllerClient final
    : public ash::AccessibilityControllerClient {
 public:
  void TriggerAccessibilityAlert(ash::AccessibilityAlert alert) override {}
  void TriggerAccessibilityAlertWithMessage(
      const std::string& message) override {}
  void PlayEarcon(ash::Sound sound_key) override {}
  base::TimeDelta PlayShutdownSound() override { return base::TimeDelta(); }
  void HandleAccessibilityGesture(ax::mojom::Gesture gesture,
                                  gfx::PointF location) override {}
  bool ToggleDictation() override { return false; }
  void SilenceSpokenFeedback() override {}
  void OnTwoFingerTouchStart() override {}
  void OnTwoFingerTouchStop() override {}
  bool ShouldToggleSpokenFeedbackViaTouch() const override { return false; }
  void PlaySpokenFeedbackToggleCountdown(int tick_count) override {}
  void RequestSelectToSpeakStateChange() override {}
  void RequestAutoclickScrollableBoundsForPoint(
      const gfx::Point& point_in_screen) override {}
  void MagnifierBoundsChanged(const gfx::Rect& bounds_in_screen) override {}
  void OnSwitchAccessDisabled() override {}
  void OnSelectToSpeakPanelAction(ash::SelectToSpeakPanelAction action,
                                  double value) override {}
  void SetA11yOverrideWindow(aura::Window* a11y_override_window) override {}
  base::i18n::LanguageTag GetDictationDefaultLocale(bool new_user) override {
    return base::i18n::GetKnownLanguageTag("en-US");
  }
  void SendFaceGazeDisableDialogResultToSettings(bool accepted) override {}
  void OnHoverTextPointUpdated(const gfx::Point& point_in_screen,
                               ash::HoverTextPointerType pointer_type) override {
  }
  void OnHoverTextKeyEvent(bool is_active, bool stop_speech) override {}
};

class AmeliaAXPlatformDelegate final : public ui::AXPlatform::Delegate {
 public:
  ui::AXMode GetAccessibilityMode() override { return ui::AXMode(); }
};

class AmeliaLocationProvider final : public ash::LocationProvider {
 public:
  AmeliaLocationProvider() : ash::LocationProvider(nullptr) {}
  ~AmeliaLocationProvider() override = default;
  void RequestLocation(base::TimeDelta timeout,
                       bool use_wifi,
                       bool use_cell_towers,
                       ResponseCallback callback) override {
    std::move(callback).Run(ash::Geoposition(), /*server_error=*/false,
                            base::TimeDelta());
  }
};

class AmeliaSessionManagerDelegate final
    : public session_manager::SessionManagerDelegate {
 public:
  explicit AmeliaSessionManagerDelegate(base::OnceClosure quit_closure)
      : quit_closure_(std::move(quit_closure)) {}
  ~AmeliaSessionManagerDelegate() override = default;

  void RequestSignOut() override {
    if (quit_closure_) {
      std::move(quit_closure_).Run();
    }
  }
  void RequestRestart() override { RequestSignOut(); }

 private:
  base::OnceClosure quit_closure_;
};

class AmeliaUserManagerDelegate final : public user_manager::UserManagerImpl::Delegate {
 public:
  const std::string& GetApplicationLocale() override { return locale_; }
  void OverrideDirHome(const user_manager::User& primary_user) override {}
  void CheckProfileOnLogin(const user_manager::User& user) override {}
  void RemoveProfileByAccountId(const AccountId& account_id) override {}
  void RemoveCryptohomeAsync(const AccountId& account_id) override {}

 private:
  std::string locale_ = "en-US";
};

class AmeliaInputMethodState final
    : public ash::input_method::InputMethodManager::State {
 public:
  AmeliaInputMethodState() {
    default_descriptor_ = ash::input_method::InputMethodDescriptor(
        "xkb:us::eng", "US", "US", "us", {"en-US"}, /*is_login_keyboard=*/true,
        GURL(), GURL(), std::nullopt);
    enabled_ids_.push_back(default_descriptor_.id());
    current_id_ = default_descriptor_.id();
  }

  scoped_refptr<State> Clone() const override {
    return base::MakeRefCounted<AmeliaInputMethodState>();
  }
  void AddInputMethodExtension(
      const std::string& extension_id,
      const ash::input_method::InputMethodDescriptors& descriptors,
      ash::TextInputMethod* instance) override {}
  void RemoveInputMethodExtension(const std::string& extension_id) override {}
  void ChangeInputMethod(const std::string& input_method_id,
                         bool show_message) override {
    std::string target = IsEnabledId(input_method_id)
                             ? input_method_id
                             : (enabled_ids_.empty() ? std::string()
                                                     : enabled_ids_.front());
    if (target.empty() || target == current_id_) {
      return;
    }
    last_used_id_ = current_id_;
    current_id_ = target;
  }
  void ChangeInputMethodToJpKeyboard() override {}
  void ChangeInputMethodToJpIme() override {}
  void ToggleInputMethodForJpIme() override {}
  bool EnableInputMethod(
      const std::string& new_enabled_input_method_id) override {
    if (new_enabled_input_method_id.empty()) {
      return false;
    }
    if (!IsEnabledId(new_enabled_input_method_id)) {
      enabled_ids_.push_back(new_enabled_input_method_id);
    }
    return true;
  }
  void EnableLoginLayouts(
      const base::i18n::LanguageTag& language_code,
      const std::vector<std::string>& initial_layouts) override {}
  void EnableOobeInputMethods(
      const base::i18n::LanguageTag& language_code,
      const std::vector<std::string>& initial_input_methods) override {}
  void DisableNonLockScreenLayouts() override {}
  void GetInputMethodExtensions(
      ash::input_method::InputMethodDescriptors* result) override {}
  ash::input_method::InputMethodDescriptors
  GetEnabledInputMethodsSortedByLocalizedDisplayNames() const override {
    return {default_descriptor_};
  }
  ash::input_method::InputMethodDescriptors GetEnabledInputMethods()
      const override {
    return {default_descriptor_};
  }
  const std::vector<std::string>& GetEnabledInputMethodIds() const override {
    return enabled_ids_;
  }
  size_t GetNumEnabledInputMethods() const override {
    return enabled_ids_.size();
  }
  const ash::input_method::InputMethodDescriptor* GetInputMethodFromId(
      const std::string& input_method_id) const override {
    return input_method_id == default_descriptor_.id() ? &default_descriptor_
                                                       : nullptr;
  }
  void SetEnabledExtensionImes(base::span<const std::string> ids) override {}
  void SetInputMethodLoginDefault(bool is_in_oobe_context) override {}
  void SetInputMethodLoginDefaultFromVPD(
      const std::string& locale,
      const std::string& layout) override {}
  void SwitchToNextInputMethod() override {
    if (enabled_ids_.size() < 2) {
      return;
    }
    auto it = std::find(enabled_ids_.begin(), enabled_ids_.end(), current_id_);
    size_t index = it == enabled_ids_.end()
                       ? 0
                       : (static_cast<size_t>(it - enabled_ids_.begin()) + 1) %
                             enabled_ids_.size();
    ChangeInputMethod(enabled_ids_[index], false);
  }
  void SwitchToLastUsedInputMethod() override {
    if (last_used_id_.empty() || !IsEnabledId(last_used_id_)) {
      return;
    }
    ChangeInputMethod(last_used_id_, false);
  }
  ash::input_method::InputMethodDescriptor GetCurrentInputMethod()
      const override {
    const ash::input_method::InputMethodDescriptor* descriptor =
        DescriptorForId(current_id_);
    return descriptor ? *descriptor : default_descriptor_;
  }
  bool ReplaceEnabledInputMethods(
      const std::vector<std::string>& new_enabled_input_method_ids) override {
    const std::string previous_current = current_id_;
    std::vector<std::string> accepted;
    for (const std::string& id : new_enabled_input_method_ids) {
      if (id.empty()) {
        continue;
      }
      if (!allowed_ids_.empty() &&
          std::find(allowed_ids_.begin(), allowed_ids_.end(), id) ==
              allowed_ids_.end()) {
        continue;
      }
      if (std::find(accepted.begin(), accepted.end(), id) == accepted.end()) {
        accepted.push_back(id);
      }
    }
    if (accepted.empty()) {
      accepted.push_back(default_descriptor_.id());
    }
    enabled_ids_ = std::move(accepted);
    if (!IsEnabledId(current_id_)) {
      last_used_id_ = previous_current;
      current_id_ = enabled_ids_.front();
    }
    return true;
  }
  bool SetAllowedInputMethods(
      const std::vector<std::string>& allowed_input_method_ids) override {
    return true;
  }
  const std::vector<std::string>& GetAllowedInputMethodIds() const override {
    return allowed_ids_;
  }
  std::string GetAllowedFallBackKeyboardLayout() const override { return "us"; }
  void EnableInputView() override {}
  void DisableInputView() override {}
  const GURL& GetInputViewUrl() const override { return GURL::EmptyGURL(); }
  ash::input_method::InputMethodManager::UIStyle GetUIStyle() const override {
    return ui_style_;
  }
  void SetUIStyle(
      ash::input_method::InputMethodManager::UIStyle ui_style) override {
    ui_style_ = ui_style;
  }

 protected:
  ~AmeliaInputMethodState() override = default;

 private:
  bool IsEnabledId(const std::string& input_method_id) const {
    return std::find(enabled_ids_.begin(), enabled_ids_.end(),
                     input_method_id) != enabled_ids_.end();
  }

  const ash::input_method::InputMethodDescriptor* DescriptorForId(
      const std::string& input_method_id) const {
    return input_method_id == default_descriptor_.id() ? &default_descriptor_
                                                       : nullptr;
  }

  ash::input_method::InputMethodDescriptor default_descriptor_;
  std::string current_id_;
  std::string last_used_id_;
  std::vector<std::string> enabled_ids_;
  std::vector<std::string> allowed_ids_;
  ash::input_method::InputMethodManager::UIStyle ui_style_ =
      ash::input_method::InputMethodManager::UIStyle::kNormal;
};

class AmeliaInputMethodManager final
    : public ash::input_method::InputMethodManager {
 public:
  explicit AmeliaInputMethodManager(ui::InputController* input_controller)
      : ime_keyboard_(
            std::make_unique<ash::input_method::ImeKeyboardImpl>(
                input_controller)),
        util_(&delegate_),
        state_(base::MakeRefCounted<AmeliaInputMethodState>()) {}
  ~AmeliaInputMethodManager() override = default;

  void AddObserver(Observer* observer) override {
    observers_.AddObserver(observer);
  }
  void AddCandidateWindowObserver(CandidateWindowObserver* observer) override {}
  void AddImeMenuObserver(ImeMenuObserver* observer) override {}
  void RemoveObserver(Observer* observer) override {
    observers_.RemoveObserver(observer);
  }
  void RemoveCandidateWindowObserver(
      CandidateWindowObserver* observer) override {}
  void RemoveImeMenuObserver(ImeMenuObserver* observer) override {}
  void ActivateInputMethodMenuItem(const std::string& key) override {}
  void ConnectInputEngineManager(
      mojo::PendingReceiver<ash::ime::mojom::InputEngineManager> receiver)
      override {}
  void BindInputMethodUserDataService(
      mojo::PendingReceiver<ash::ime::mojom::InputMethodUserDataService>
          receiver) override {}
  bool IsISOLevel5ShiftUsedByCurrentInputMethod() const override {
    return false;
  }
  bool IsAltGrUsedByCurrentInputMethod() const override { return false; }
  bool ArePositionalShortcutsUsedByCurrentInputMethod() const override {
    return true;
  }
  ash::input_method::ImeKeyboard* GetImeKeyboard() override {
    return ime_keyboard_.get();
  }
  ash::input_method::InputMethodUtil* GetInputMethodUtil() override {
    return &util_;
  }
  ash::ComponentExtensionIMEManager* GetComponentExtensionIMEManager()
      override {
    return nullptr;
  }
  bool IsLoginKeyboard(const std::string& layout) const override {
    return true;
  }
  std::string GetMigratedInputMethodID(
      const std::string& input_method_id) override {
    return input_method_id;
  }
  bool GetMigratedInputMethodIDs(
      std::vector<std::string>* input_method_ids) override {
    return false;
  }
  scoped_refptr<State> CreateNewState(Profile* profile) override {
    return base::MakeRefCounted<AmeliaInputMethodState>();
  }
  scoped_refptr<State> GetActiveIMEState() override { return state_; }
  void SetState(scoped_refptr<State> state) override {
    if (state) {
      state_ = std::move(state);
    }
  }
  void ImeMenuActivationChanged(bool is_active) override {}
  void NotifyImeMenuItemsChanged(
      const std::string& engine_id,
      const std::vector<MenuItem>& items) override {}
  void MaybeNotifyImeMenuActivationChanged() override {}
  void OverrideKeyboardKeyset(ash::input_method::ImeKeyset keyset) override {}
  void SetImeMenuFeatureEnabled(ImeMenuFeature feature, bool enabled) override {
  }
  bool GetImeMenuFeatureEnabled(ImeMenuFeature feature) const override {
    return false;
  }
  void NotifyObserversImeExtraInputStateChange() override {}
  void NotifyInputMethodExtensionAdded(
      const std::string& extension_id) override {}
  void NotifyInputMethodExtensionRemoved(
      const std::string& extension_id) override {}

 private:
  std::unique_ptr<ash::input_method::ImeKeyboardImpl> ime_keyboard_;
  ash::input_method::FakeInputMethodDelegate delegate_;
  ash::input_method::InputMethodUtil util_;
  scoped_refptr<State> state_;
  base::ObserverList<Observer>::Unchecked observers_;
};

class AmeliaFocusChangeObserver final
    : public aura::client::FocusChangeObserver {
 public:
  void OnWindowFocused(aura::Window* gained_focus,
                       aura::Window* lost_focus) override {
    if (ash::amelia::AmeliaInputMethodBridge* bridge =
            ash::amelia::AmeliaInputMethodBridge::GetActiveInstance()) {
      bridge->OnFocusChanged(gained_focus, lost_focus);
    }
  }
};

class AmeliaKeyboardWindowDelegate final : public aura::WindowDelegate {
 public:
  gfx::Size GetMinimumSize() const override { return gfx::Size(); }
  std::optional<gfx::Size> GetMaximumSize() const override {
    return std::nullopt;
  }
  void OnBoundsChanged(const gfx::Rect& old_bounds,
                       const gfx::Rect& new_bounds) override {}
  gfx::NativeCursor GetCursor(const gfx::Point& point) override {
    return gfx::NativeCursor();
  }
  int GetNonClientComponent(const gfx::Point& point) const override {
    return HTCAPTION;
  }
  bool ShouldDescendIntoChildForEventHandling(
      aura::Window* child,
      const gfx::Point& location) override {
    return true;
  }
  bool CanFocus() override { return false; }
  void OnCaptureLost() override {}
  void OnPaint(const ui::PaintContext& context) override {}
  void OnDeviceScaleFactorChanged(float old_device_scale_factor,
                                  float new_device_scale_factor) override {}
  void OnWindowDestroying(aura::Window* window) override {}
  void OnWindowDestroyed(aura::Window* window) override {}
  void OnWindowTargetVisibilityChanged(bool visible) override {}
  bool HasHitTestMask() const override { return false; }
  void GetHitTestMask(SkPath* mask) const override {}
};

class AmeliaKeyboardUI final : public keyboard::KeyboardUI {
 public:
  AmeliaKeyboardUI() = default;
  ~AmeliaKeyboardUI() override = default;

  aura::Window* LoadKeyboardWindow(LoadCallback callback) override {
    if (!keyboard_window_) {
      keyboard_window_ = std::make_unique<aura::Window>(&window_delegate_);
      keyboard_window_->Init(ui::LAYER_NOT_DRAWN);
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(callback));
    return keyboard_window_.get();
  }
  aura::Window* GetKeyboardWindow() const override {
    return keyboard_window_.get();
  }
  ui::GestureConsumer* GetGestureConsumer() const override {
    return GetKeyboardWindow();
  }
  ui::InputMethod* GetInputMethod() override {
    aura::Window* root = ash::Shell::GetPrimaryRootWindow();
    return root ? root->GetHost()->GetInputMethod() : nullptr;
  }
  void ReloadKeyboardIfNeeded() override {}

 private:
  AmeliaKeyboardWindowDelegate window_delegate_;
  std::unique_ptr<aura::Window> keyboard_window_;
};

class AmeliaKeyboardUIFactory final : public keyboard::KeyboardUIFactory {
 public:
  std::unique_ptr<keyboard::KeyboardUI> CreateKeyboardUI() override {
    return std::make_unique<AmeliaKeyboardUI>();
  }
};

class AmeliaNewWindowDelegate final : public ash::NewWindowDelegate {
 public:
  void SetWallpaperManager(ash::amelia::AmeliaWallpaperManager* manager) {
    wallpaper_manager_ = manager;
  }

  void NewTab() override {
    LaunchFirstAvailable({
        {"x-www-browser"},
        {"chromium"},
        {"firefox-esr"},
        {"firefox"},
        {"google-chrome"},
    });
  }
  void NewWindow(bool incognito, bool should_trigger_session_restore) override {
    if (incognito) {
      if (LaunchFirstAvailable({
              {"chromium", "--incognito"},
              {"google-chrome", "--incognito"},
              {"firefox-esr", "--private-window"},
              {"firefox", "--private-window"},
          })) {
        return;
      }
    }
    NewTab();
  }
  void NewWindowForDetachingTab(
      aura::Window* source_window,
      const ui::OSExchangeData& drop_data,
      NewWindowForDetachingTabCallback closure) override {
    std::move(closure).Run(nullptr);
  }
  void OpenUrl(const GURL& url,
               OpenUrlFrom from,
               Disposition disposition) override {
    LaunchExternalUriOrCommand(url.spec());
  }
  void OpenCalculator() override {
    LaunchFirstAvailable({
        {"gnome-calculator"},
        {"galculator"},
        {"qalculate-gtk"},
    });
  }
  void OpenFileManager() override {
    base::FilePath home;
    std::string dir =
        base::PathService::Get(base::DIR_HOME, &home) ? home.value() : ".";
    if (!LaunchFirstAvailable({
            {"nautilus", dir},
            {"thunar", dir},
            {"pcmanfm", dir},
            {"nemo", dir},
        })) {
      LaunchExternalUriOrCommand(dir);
    }
  }
  void OpenDownloadsFolder(const AccountId& account_id) override {
    base::FilePath home;
    if (base::PathService::Get(base::DIR_HOME, &home)) {
      std::string dl = home.Append("Downloads").value();
      if (!LaunchFirstAvailable({
              {"nautilus", dl},
              {"thunar", dl},
              {"pcmanfm", dl},
          })) {
        LaunchExternalUriOrCommand(dl);
      }
    }
  }
  void OpenCrosh() override {
    LaunchFirstAvailable({
        {"ptyxis"},
        {"foot"},
        {"kgx"},
        {"xfce4-terminal"},
        {"x-terminal-emulator"},
        {"alacritty"},
        {"xterm"},
    });
  }
  void OpenDiagnostics() override { ShowTaskManager(false); }
  void OpenGetHelp() override {}
  void RestoreTab(const AccountId& account_id) override {}
  void ShowShortcutCustomizationApp() override {}
  void ShowTaskManager(bool from_context_menu) override {
    LaunchFirstAvailable({
        {"gnome-system-monitor"},
        {"xfce4-taskmanager"},
        {"lxtask"},
        {"foot", "-e", "htop"},
        {"ptyxis", "--", "top"},
    });
  }
  void OpenFeedbackPage(FeedbackSource source,
                        const std::string& description_template) override {}
  void OpenPersonalizationHub() override {
    if (wallpaper_manager_) {
      wallpaper_manager_->OpenWallpaperPicker();
    }
  }
  void OpenCaptivePortalSignin(const GURL& url) override {
    LaunchExternalUriOrCommand(url.spec());
  }
  void OpenFile(const base::FilePath& file_path) override {
    LaunchExternalUriOrCommand(file_path.value());
  }
  void ToggleGeminiApp() override {}

 private:
  raw_ptr<ash::amelia::AmeliaWallpaperManager> wallpaper_manager_ = nullptr;
};

class AmeliaWallpaperControllerClient final
    : public ash::WallpaperControllerClient {
 public:
  void SetWallpaperManager(ash::amelia::AmeliaWallpaperManager* manager) {
    wallpaper_manager_ = manager;
  }

  void OpenWallpaperPicker() override {
    if (wallpaper_manager_) {
      wallpaper_manager_->OpenWallpaperPicker();
    }
  }
  void FetchDailyRefreshWallpaper(
      const std::string& collection_id,
      DailyWallpaperUrlFetchedCallback callback) override {
    std::move(callback).Run(/*success=*/false, backdrop::Image());
  }
  void GetFilesId(
      const AccountId& account_id,
      base::OnceCallback<void(const std::string&)> files_id_callback)
      const override {
    std::move(files_id_callback).Run("amelia-files");
  }
  void FetchImagesForCollection(
      const std::string& collection_id,
      FetchImagesForCollectionCallback callback) override {
    std::move(callback).Run(/*success=*/false, {});
  }
  void FetchGooglePhotosPhoto(const AccountId& account_id,
                              const std::string& id,
                              FetchGooglePhotosPhotoCallback callback) override {
    std::move(callback).Run(nullptr, /*success=*/false);
  }
  void FetchDailyGooglePhotosPhoto(
      const AccountId& account_id,
      const std::string& album_id,
      FetchGooglePhotosPhotoCallback callback) override {
    std::move(callback).Run(nullptr, /*success=*/false);
  }
  void FetchGooglePhotosAccessToken(
      const AccountId& account_id,
      FetchGooglePhotosAccessTokenCallback callback) override {
    std::move(callback).Run(std::nullopt);
  }

 private:
  raw_ptr<ash::amelia::AmeliaWallpaperManager> wallpaper_manager_ = nullptr;
};

class AmeliaSystemTrayClient final : public ash::SystemTrayClient {
 public:
  void SetWallpaperManager(ash::amelia::AmeliaWallpaperManager* manager) {
    wallpaper_manager_ = manager;
  }

  void SetOpenSettingsCallback(
      base::RepeatingCallback<void(const std::string&)> callback) {
    open_settings_callback_ = std::move(callback);
  }

  void OpenNativeSection(const std::string& section) {
    if (open_settings_callback_) {
      open_settings_callback_.Run(section);
    }
  }

  void ShowSettings(int64_t display_id) override { OpenNativeSection(""); }
  void ShowAccountSettings() override { OpenNativeSection("privacy"); }
  void ShowBluetoothSettings() override { OpenNativeSection("bluetooth"); }
  void ShowBluetoothSettings(const std::string& device_id) override {
    OpenNativeSection("bluetooth");
  }
  void ShowBluetoothPairingDialog(
      std::optional<std::string_view> device_address) override {
    OpenNativeSection("bluetooth");
  }
  void ShowDateSettings() override { OpenNativeSection("system"); }
  void ShowSetTimeDialog() override { OpenNativeSection("system"); }
  void ShowDisplaySettings() override { OpenNativeSection("device"); }
  void ShowDarkModeSettings() override {
    if (wallpaper_manager_) {
      wallpaper_manager_->OpenWallpaperPicker();
    } else {
      OpenNativeSection("personalization");
    }
  }
  void ShowStorageSettings() override { OpenNativeSection("system"); }
  void ShowPowerSettings() override { OpenNativeSection("device"); }
  void ShowPrivacyAndSecuritySettings() override {
    OpenNativeSection("privacy");
  }
  void ShowPrivacyHubSettings() override { OpenNativeSection("privacy"); }
  void ShowSpeakOnMuteDetectionSettings() override {}
  void ShowSmartPrivacySettings() override { OpenNativeSection("privacy"); }
  void ShowChromeSlow() override {}
  void ShowIMESettings() override { OpenNativeSection("system"); }
  void ShowConnectedDevicesSettings() override {
    OpenNativeSection("bluetooth");
  }
  void ShowTetherNetworkSettings() override { OpenNativeSection("network"); }
  void ShowWifiSyncSettings() override { OpenNativeSection("network"); }
  void ShowAboutChromeOS() override { OpenNativeSection("about"); }
  void ShowAboutChromeOSDetails() override { OpenNativeSection("about"); }
  void ShowAccessibilityHelp() override { OpenNativeSection("accessibility"); }
  void ShowAccessibilitySettings() override {
    OpenNativeSection("accessibility");
  }
  void ShowColorCorrectionSettings() override {
    OpenNativeSection("accessibility");
  }
  void ShowGestureEducationHelp() override {}
  void ShowPaletteHelp() override {}
  void ShowPaletteSettings() override { OpenNativeSection("personalization"); }
  void ShowEnterpriseInfo() override { OpenNativeSection("about"); }
  void ShowNetworkConfigure(const std::string& network_id) override {
    if (network_id.starts_with("wifi:")) {
      ash::amelia::ShowAmeliaWifiPasswordDialog(
          network_id.substr(5),
          base::BindOnce([](bool connected) {
            if (connected) {
              if (auto* cfg = ash::amelia::AmeliaCrosNetworkConfig::Get()) {
                cfg->RefreshNow(false);
              }
            }
          }));
      return;
    }
    OpenNativeSection("network");
  }
  void ShowNetworkCreate(const std::string& type) override {
    OpenNativeSection("network");
  }
  void ShowSettingsCellularSetup(bool show_psim_flow) override {}
  void ShowMobileDataSubpage() override { OpenNativeSection("network"); }
  void ShowSettingsSimUnlock() override {}
  void ShowApnSubpage(const std::string& network_id) override {}
  void ShowThirdPartyVpnCreate(const std::string& extension_id) override {
    OpenNativeSection("network");
  }
  void ShowArcVpnCreate(const std::string& app_id) override {
    OpenNativeSection("network");
  }
  void ShowNetworkSettings(const std::string& network_id) override {
    OpenNativeSection("network");
  }
  void ShowHotspotSubpage() override { OpenNativeSection("network"); }
  void ShowMultiDeviceSetup() override {}
  void ShowFirmwareUpdate() override { OpenNativeSection("about"); }
  void SetLocaleAndExit(const std::string& locale_iso_code) override {}
  void ShowAccessCodeCastingDialog(
      AccessCodeCastDialogOpenLocation open_location) override {}
  void ShowCalendarEvent(const std::optional<GURL>& event_url,
                         const base::Time& date,
                         bool& opened_pwa,
                         GURL& finalized_event_url) override {
    opened_pwa = false;
  }
  void ShowVideoConference(const GURL& video_conference_url) override {}
  void ShowChannelInfoAdditionalDetails() override {
    OpenNativeSection("about");
  }
  void ShowChannelInfoGiveFeedback() override {}
  void ShowAudioSettings() override { OpenNativeSection("device"); }
  void ShowEolInfoPage() override { OpenNativeSection("about"); }
  bool IsUserFeedbackEnabled() override { return false; }
  void ShowGraphicsTabletSettings() override { OpenNativeSection("device"); }
  void ShowMouseSettings() override { OpenNativeSection("device"); }
  void ShowTouchpadSettings() override { OpenNativeSection("device"); }
  void ShowRemapKeysSubpage(int device_id) override {
    OpenNativeSection("device");
  }
  void ShowYouTubeMusicPremiumPage() override {}
  void ShowChromebookPerksYouTubePage() override {}
  void ShowKeyboardSettings() override { OpenNativeSection("device"); }
  void ShowPointingStickSettings() override { OpenNativeSection("device"); }
  void ShowNearbyShareSettings() override {}

 private:
  raw_ptr<ash::amelia::AmeliaWallpaperManager> wallpaper_manager_ = nullptr;
  base::RepeatingCallback<void(const std::string&)> open_settings_callback_;
};

class AmeliaSessionControllerClient final
    : public ash::SessionControllerClient {
 public:
  AmeliaSessionControllerClient(ash::SessionControllerImpl* controller,
                                PrefService* signin_prefs,
                                PrefService* user_prefs,
                                session_manager::SessionManager* manager,
                                base::OnceClosure quit_closure)
      : controller_(controller),
        signin_prefs_(signin_prefs),
        user_prefs_(user_prefs),
        manager_(manager),
        quit_closure_(std::move(quit_closure)) {}
  ~AmeliaSessionControllerClient() override {
    if (controller_) {
      controller_->SetClient(nullptr);
    }
  }

  void UpdateSessionInfo(const ash::SessionInfo& info) {
    session_info_ = info;
    controller_->SetSessionInfo(session_info_);
  }

  void SetSessionState(session_manager::SessionState state) {
    manager_->SetSessionState(state);
    session_info_.state = state;
    controller_->SetSessionInfo(session_info_);
  }

  void RequestLockScreen() override {
    if (session_lock_) {
      session_lock_->RequestLock();
      return;
    }
    if (ash::LockScreen::HasInstance()) {
      return;
    }
    SetSessionState(session_manager::SessionState::LOCKED);
    if (ash::LoginScreen* login_screen = ash::LoginScreen::Get()) {
      login_screen->ShowLockScreen();
    }
  }
  void SetSessionLock(ash::amelia::AmeliaSessionLock* session_lock) {
    session_lock_ = session_lock;
  }
  base::WeakPtr<AmeliaSessionControllerClient> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }
  void RequestSignOut() override {
    if (quit_closure_) {
      std::move(quit_closure_).Run();
    }
  }
  void RequestRestartForUpdate() override { RequestSignOut(); }
  void AttemptRestartChrome() override { RequestSignOut(); }
  void SwitchActiveUser(const AccountId& account_id) override {}
  void CycleActiveUser(ash::CycleUserDirection direction) override {}
  void ShowMultiProfileLogin() override {}
  PrefService* GetSigninScreenPrefService() override { return signin_prefs_; }
  PrefService* GetUserPrefService(const AccountId& account_id) override {
    return user_prefs_;
  }
  base::FilePath GetProfilePath(const AccountId& account_id) override {
    base::FilePath home;
    if (base::PathService::Get(base::DIR_HOME, &home)) {
      return home.Append(".config/amelia-shell");
    }
    return base::FilePath("/tmp/amelia-shell");
  }
  std::tuple<bool, bool> IsEligibleForSeaPen(
      const AccountId& account_id) override {
    return {false, false};
  }
  std::optional<int> GetExistingUsersCount() const override { return 1; }

 private:
  raw_ptr<ash::SessionControllerImpl> controller_;
  raw_ptr<PrefService> signin_prefs_;
  raw_ptr<PrefService> user_prefs_;
  raw_ptr<session_manager::SessionManager> manager_;
  raw_ptr<ash::amelia::AmeliaSessionLock> session_lock_ = nullptr;
  ash::SessionInfo session_info_;
  base::OnceClosure quit_closure_;
  base::WeakPtrFactory<AmeliaSessionControllerClient> weak_factory_{this};
};

class AmeliaLoginScreenClient final : public ash::LoginScreenClient {
 public:
  AmeliaLoginScreenClient(AmeliaSessionControllerClient* session_client,
                          std::string username)
      : session_client_(session_client), username_(std::move(username)) {}

  ~AmeliaLoginScreenClient() override {
    if (ash::LoginScreen* login_screen = ash::LoginScreen::Get()) {
      login_screen->SetClient(nullptr);
    }
  }

  void AuthenticateUserWithPasswordOrPin(
      const AccountId& account_id, const std::string& password,
      bool authenticated_by_pin,
      base::OnceCallback<void(bool)> callback) override {
    if (authenticated_by_pin) {
      std::move(callback).Run(false);
      return;
    }
    if (session_lock_) {
      session_lock_->AuthenticatePassword(username_, password,
                                          std::move(callback));
      return;
    }
    authenticator_.AuthenticatePassword(
        username_, password,
        base::BindOnce(
            [](base::WeakPtr<AmeliaSessionControllerClient> session_client,
               base::OnceCallback<void(bool)> callback, bool success) {
              std::move(callback).Run(success);
              if (success && session_client) {
                session_client->SetSessionState(
                    session_manager::SessionState::ACTIVE);
              }
            },
            session_client_->GetWeakPtr(), std::move(callback)));
  }

  void AuthenticateUserWithEasyUnlock(const AccountId& account_id) override {}
  void AuthenticateUserWithChallengeResponse(
      const AccountId& account_id,
      base::OnceCallback<void(bool)> callback) override {
    std::move(callback).Run(false);
  }
  ash::ParentCodeValidationResult ValidateParentAccessCode(
      const AccountId& account_id, const std::string& access_code,
      base::Time validation_time) override {
    return ash::ParentCodeValidationResult::kInvalid;
  }
  void OnFocusPod(const AccountId& account_id) override {}
  void CancelAddUser() override {}
  void ShowGuestTosScreen() override {}
  void OnMaxIncorrectPasswordAttempted(const AccountId& account_id) override {}
  void FocusOobeDialog() override {}
  void ShowGaiaSignin(const AccountId& prefilled_account) override {}
  void StartUserRecovery(const AccountId& account_to_recover) override {}
  void ShowOsInstallScreen() override {}
  void OnRemoveUserWarningShown() override {}
  void RemoveUser(const AccountId& account_id) override {}
  void LaunchPublicSession(const AccountId& account_id,
                           const std::string& locale,
                           const std::string& input_method) override {}
  void RequestPublicSessionKeyboardLayouts(const AccountId& account_id,
                                           const std::string& locale) override {
  }
  void HandleAccelerator(ash::LoginAcceleratorAction action) override {}
  void ShowAccountAccessHelpApp(gfx::NativeWindow parent_window) override {}
  void ShowParentAccessHelpApp() override {}
  void OnFocusLeavingSystemTray(bool reverse) override {}
  void OnSystemTrayBubbleShown() override {}
  void OnLoginScreenShown() override {
    if (session_lock_) {
      session_lock_->OnLockPresented();
    }
  }
  ash::amelia::AmeliaLockAuthenticator* authenticator() {
    return &authenticator_;
  }
  void SetSessionLock(ash::amelia::AmeliaSessionLock* session_lock) {
    session_lock_ = session_lock;
  }
  views::Widget* GetLoginWindowWidget() override { return nullptr; }

 private:
  raw_ptr<AmeliaSessionControllerClient> session_client_;
  raw_ptr<ash::amelia::AmeliaSessionLock> session_lock_ = nullptr;
  std::string username_;
  ash::amelia::AmeliaLockAuthenticator authenticator_;
};

namespace {

views::Widget* g_capture_consent_widget = nullptr;
uint64_t g_capture_consent_serial = 0;

class CaptureConsentWidgetObserver final : public views::WidgetObserver {
 public:
  void OnWidgetDestroyed(views::Widget* widget) override {
    if (g_capture_consent_widget == widget) {
      g_capture_consent_widget = nullptr;
    }
  }
};

CaptureConsentWidgetObserver g_capture_consent_widget_observer;

class AmeliaCaptureConsentView final : public views::WidgetDelegate,
                                      public views::View {
  METADATA_HEADER(AmeliaCaptureConsentView, views::View)

 public:
  AmeliaCaptureConsentView(
      base::OnceCallback<void(bool)> on_done,
      ash::amelia::AmeliaCaptureTransport::CaptureKind kind)
      : on_done_(std::move(on_done)) {
    const bool stream =
        kind == ash::amelia::AmeliaCaptureTransport::CaptureKind::kStream;
    SetTitle(stream ? u"Allow screen sharing?" : u"Allow screen capture?");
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
    auto* title = AddChildView(std::make_unique<views::Label>(
        stream ? u"A portal requested to share your screen continuously while "
                 u"the requesting application is connected."
               : u"A portal requested a screenshot of your screen."));
    title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    title->SetMultiLine(true);
    title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    auto* detail = AddChildView(std::make_unique<views::Label>(
        stream ? u"Frames will be shared with the requesting application until "
                 u"it stops sharing, disconnects, the session locks, or you "
                 u"cancel."
               : u"The image will be shared only with the requesting "
                 u"application."));
    detail->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    detail->SetMultiLine(true);
    detail->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    auto* buttons = AddChildView(std::make_unique<views::View>());
    auto* button_layout =
        buttons->SetLayoutManager(std::make_unique<views::BoxLayout>(
            views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 8));
    button_layout->set_main_axis_alignment(
        views::BoxLayout::MainAxisAlignment::kEnd);
    buttons->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaCaptureConsentView::Cancel,
                            base::Unretained(this)),
        u"Cancel", ash::PillButton::Type::kSecondaryWithoutIcon));
    buttons->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaCaptureConsentView::Accept,
                            base::Unretained(this)),
        u"Allow", ash::PillButton::Type::kPrimaryWithoutIcon));
  }

  views::Widget* GetWidget() override { return views::View::GetWidget(); }
  const views::Widget* GetWidget() const override {
    return views::View::GetWidget();
  }
  views::View* GetContentsView() override { return this; }

  void WindowClosing() override { Resolve(false); }

 private:
  void Accept() {
    base::OnceCallback<void(bool)> done = std::move(on_done_);
    if (GetWidget()) {
      GetWidget()->Close();
    }
    if (done) {
      std::move(done).Run(true);
    }
  }

  void Cancel() {
    Resolve(false);
    if (GetWidget()) {
      GetWidget()->Close();
    }
  }

  void Resolve(bool allowed) {
    if (on_done_) {
      std::move(on_done_).Run(allowed);
    }
  }

  base::OnceCallback<void(bool)> on_done_;
};

BEGIN_METADATA(AmeliaCaptureConsentView)
END_METADATA

void CancelAmeliaCaptureConsentDialog() {
  views::Widget* widget = g_capture_consent_widget;
  g_capture_consent_widget = nullptr;
  ++g_capture_consent_serial;
  if (widget) {
    widget->RemoveObserver(&g_capture_consent_widget_observer);
    if (!widget->IsClosed()) {
      widget->CloseNow();
    }
  }
}

uint64_t ShowAmeliaCaptureConsentDialog(
    base::OnceCallback<void(bool)> on_done,
    ash::amelia::AmeliaCaptureTransport::CaptureKind kind) {
  if (!ash::Shell::HasInstance() || g_capture_consent_widget) {
    std::move(on_done).Run(false);
    return 0;
  }
  LOG(INFO) << "Amelia capture consent requested.";
  gfx::Rect work_area(0, 0, 1280, 720);
  if (auto* screen = display::Screen::Get()) {
    work_area = screen->GetPrimaryDisplay().work_area();
  }
  const int width = 460;
  const bool stream_capture =
      kind == ash::amelia::AmeliaCaptureTransport::CaptureKind::kStream;
  const int height = stream_capture ? 300 : 220;
  gfx::Rect bounds(work_area.x() + (work_area.width() - width) / 2,
                   work_area.y() + (work_area.height() - height) / 2, width,
                   height);
  auto* view = new AmeliaCaptureConsentView(std::move(on_done), kind);
  views::Widget* widget = views::Widget::CreateWindowWithContext(
      view, ash::Shell::GetRootWindowForNewWindows(), bounds);
  g_capture_consent_widget = widget;
  const uint64_t serial = ++g_capture_consent_serial;
  widget->AddObserver(&g_capture_consent_widget_observer);
  if (aura::Window* win = widget->GetNativeWindow()) {
    win->SetProperty(ash::kHideInShelfKey, true);
  }
  widget->Show();
  widget->Activate();
  return serial;
}

void StartAmeliaCaptureRequest(
    viz::mojom::FrameSinkManager* manager,
    std::shared_ptr<ash::amelia::AmeliaCaptureTransport::ImageCallback> shared,
    std::shared_ptr<std::atomic<bool>> cancelled = nullptr) {
  using CaptureResult = ash::amelia::AmeliaCaptureTransport::CaptureResult;
  if (cancelled && cancelled->load(std::memory_order_acquire)) {
    std::move(*shared).Run(CaptureResult::kCancelled, {}, gfx::Size());
    return;
  }
  if (!manager || !ash::Shell::HasInstance()) {
    std::move(*shared).Run(CaptureResult::kFailed, {}, gfx::Size());
    return;
  }
  aura::Window* root = ash::Shell::GetPrimaryRootWindow();
  if (!root) {
    std::move(*shared).Run(CaptureResult::kFailed, {}, gfx::Size());
    return;
  }
  auto request = std::make_unique<viz::CopyOutputRequest>(
      viz::CopyOutputRequest::ResultFormat::RGBA,
      viz::CopyOutputRequest::ResultDestination::kSystemMemory,
      base::BindOnce(
          [](std::shared_ptr<
                 ash::amelia::AmeliaCaptureTransport::ImageCallback>
                 shared,
             std::unique_ptr<viz::CopyOutputResult> result) {
            using CaptureResult =
                ash::amelia::AmeliaCaptureTransport::CaptureResult;
            if (!result || result->IsEmpty()) {
              std::move(*shared).Run(CaptureResult::kFailed, {},
                                     gfx::Size());
              return;
            }
            SkBitmap bitmap =
                result->ScopedAccessSkBitmap().GetOutScopedBitmap();
            if (bitmap.empty()) {
              std::move(*shared).Run(CaptureResult::kFailed, {},
                                     gfx::Size());
              return;
            }
            std::optional<std::vector<uint8_t>> image =
                gfx::PNGCodec::EncodeBGRASkBitmap(bitmap, false);
            if (!image || image->empty()) {
              std::move(*shared).Run(CaptureResult::kFailed, {},
                                     gfx::Size());
              return;
            }
            std::move(*shared).Run(
                CaptureResult::kSuccess, std::move(*image),
                gfx::Size(bitmap.width(), bitmap.height()));
          },
          shared));
  request->set_result_task_runner(
      base::SequencedTaskRunner::GetCurrentDefault());
  manager->RequestCopyOfOutput(root->GetSurfaceId(), std::move(request),
                               false, base::Seconds(5));
}

}

class AmeliaSessionLockUi final : public ash::amelia::AmeliaSessionLock::LockUi {
 public:
  explicit AmeliaSessionLockUi(AmeliaSessionControllerClient* session_client)
      : session_client_(session_client) {}

  AmeliaSessionLockUi(const AmeliaSessionLockUi&) = delete;
  AmeliaSessionLockUi& operator=(const AmeliaSessionLockUi&) = delete;
  ~AmeliaSessionLockUi() override = default;

  void SetCaptureTransport(ash::amelia::AmeliaCaptureTransport* transport) {
    capture_transport_ = transport;
  }

  void SetShellIpc(ash::amelia::AmeliaShellIpc* ipc) { shell_ipc_ = ipc; }

  void SetPortalBridge(ash::amelia::AmeliaPortalBridge* bridge) {
    portal_bridge_ = bridge;
  }

  void SetPolkitAgent(ash::amelia::AmeliaPolkitAgent* agent) {
    polkit_agent_ = agent;
  }

  void SetSessionLocked(bool locked) override {
    session_client_->SetSessionState(
        locked ? session_manager::SessionState::LOCKED
               : session_manager::SessionState::ACTIVE);
    if (ash::amelia::AmeliaInputMethodBridge* bridge =
            ash::amelia::AmeliaInputMethodBridge::GetActiveInstance()) {
      bridge->SetLocked(locked);
    }
    if (capture_transport_) {
      capture_transport_->SetLocked(locked);
    }
    if (portal_bridge_) {
      portal_bridge_->SetLocked(locked);
    }
    if (polkit_agent_) {
      polkit_agent_->SetLocked(locked);
    }
    if (shell_ipc_) {
      shell_ipc_->SetLocked(locked);
    }
    if (locked) {
      CancelAmeliaCaptureConsentDialog();
    }
    if (!locked || ash::LockScreen::HasInstance()) {
      return;
    }
    if (ash::LoginScreen* login_screen = ash::LoginScreen::Get()) {
      login_screen->ShowLockScreen();
    }
  }

  bool IsLockPresented() const override {
    return ash::LockScreen::HasInstance() && ash::LockScreen::Get()->is_shown();
  }

 private:
  raw_ptr<AmeliaSessionControllerClient> session_client_;
  raw_ptr<ash::amelia::AmeliaCaptureTransport> capture_transport_ = nullptr;
  raw_ptr<ash::amelia::AmeliaPortalBridge> portal_bridge_ = nullptr;
  raw_ptr<ash::amelia::AmeliaPolkitAgent> polkit_agent_ = nullptr;
  raw_ptr<ash::amelia::AmeliaShellIpc> shell_ipc_ = nullptr;
};

class AmeliaLogindClient final
    : public ash::amelia::AmeliaSessionLock::LogindClient {
 public:
  explicit AmeliaLogindClient(scoped_refptr<dbus::Bus> bus)
      : bus_(std::move(bus)) {}

  AmeliaLogindClient(const AmeliaLogindClient&) = delete;
  AmeliaLogindClient& operator=(const AmeliaLogindClient&) = delete;
  ~AmeliaLogindClient() override = default;

  void SetSessionLock(ash::amelia::AmeliaSessionLock* session_lock) {
    session_lock_ = session_lock;
  }

  void Start(const std::string& session_id) {
    if (!bus_) {
      return;
    }
    manager_proxy_ = bus_->GetObjectProxy(
        "org.freedesktop.login1", dbus::ObjectPath("/org/freedesktop/login1"));
    manager_proxy_->ConnectToSignal(
        "org.freedesktop.login1.Manager", "PrepareForSleep",
        base::BindRepeating(&AmeliaLogindClient::OnPrepareForSleep,
                            weak_factory_.GetWeakPtr()),
        base::BindOnce(&AmeliaLogindClient::OnSignalConnected,
                       weak_factory_.GetWeakPtr()));
    dbus::ObjectProxy* dbus_proxy = bus_->GetObjectProxy(
        "org.freedesktop.DBus", dbus::ObjectPath("/org/freedesktop/DBus"));
    dbus_proxy->ConnectToSignal(
        "org.freedesktop.DBus", "NameOwnerChanged",
        base::BindRepeating(&AmeliaLogindClient::OnNameOwnerChanged,
                            weak_factory_.GetWeakPtr()),
        base::BindOnce(&AmeliaLogindClient::OnSignalConnected,
                       weak_factory_.GetWeakPtr()));
    if (!session_id.empty()) {
      dbus::MethodCall call("org.freedesktop.login1.Manager", "GetSession");
      dbus::MessageWriter writer(&call);
      writer.AppendString(session_id);
      manager_proxy_->CallMethod(
          &call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
          base::BindOnce(&AmeliaLogindClient::OnSessionResolved,
                         weak_factory_.GetWeakPtr()));
    } else {
      dbus::MethodCall call("org.freedesktop.login1.Manager",
                            "GetSessionByPID");
      dbus::MessageWriter writer(&call);
      writer.AppendUint32(static_cast<uint32_t>(getpid()));
      manager_proxy_->CallMethod(
          &call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
          base::BindOnce(&AmeliaLogindClient::OnSessionResolved,
                         weak_factory_.GetWeakPtr()));
    }
  }

  void SetLockedHint(bool locked) override {
    if (!session_proxy_) {
      return;
    }
    dbus::MethodCall call("org.freedesktop.login1.Session", "SetLockedHint");
    dbus::MessageWriter writer(&call);
    writer.AppendBool(locked);
    session_proxy_->CallMethod(&call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
                               base::DoNothing());
  }

  void AcquireSleepDelay(
      base::OnceCallback<void(base::ScopedFD)> callback) override {
    if (!manager_proxy_) {
      std::move(callback).Run(base::ScopedFD());
      return;
    }
    dbus::MethodCall call("org.freedesktop.login1.Manager", "Inhibit");
    dbus::MessageWriter writer(&call);
    writer.AppendString("sleep");
    writer.AppendString("amelia-shell");
    writer.AppendString("Amelia session lock before sleep");
    writer.AppendString("delay");
    manager_proxy_->CallMethod(
        &call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
        base::BindOnce(&AmeliaLogindClient::OnSleepDelayAcquired,
                       weak_factory_.GetWeakPtr(), std::move(callback)));
  }

  void RequestSuspend() override {
    if (!manager_proxy_) {
      return;
    }
    dbus::MethodCall call("org.freedesktop.login1.Manager", "Suspend");
    dbus::MessageWriter writer(&call);
    writer.AppendBool(false);
    manager_proxy_->CallMethod(&call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
                               base::DoNothing());
  }

 private:
  void OnSessionResolved(dbus::Response* response) {
    if (!response) {
      return;
    }
    dbus::MessageReader reader(response);
    dbus::ObjectPath session_path;
    if (!reader.PopObjectPath(&session_path)) {
      return;
    }
    session_proxy_ =
        bus_->GetObjectProxy("org.freedesktop.login1", session_path);
    session_proxy_->ConnectToSignal(
        "org.freedesktop.login1.Session", "Lock",
        base::BindRepeating(&AmeliaLogindClient::OnLock,
                            weak_factory_.GetWeakPtr()),
        base::BindOnce(&AmeliaLogindClient::OnSignalConnected,
                       weak_factory_.GetWeakPtr()));
    session_proxy_->ConnectToSignal(
        "org.freedesktop.login1.Session", "Unlock",
        base::BindRepeating(&AmeliaLogindClient::OnUnlock,
                            weak_factory_.GetWeakPtr()),
        base::BindOnce(&AmeliaLogindClient::OnSignalConnected,
                       weak_factory_.GetWeakPtr()));
  }

  void OnSleepDelayAcquired(base::OnceCallback<void(base::ScopedFD)> callback,
                            dbus::Response* response) {
    base::ScopedFD fd;
    if (response) {
      dbus::MessageReader reader(response);
      reader.PopFileDescriptor(&fd);
    }
    std::move(callback).Run(std::move(fd));
  }

  void OnPrepareForSleep(dbus::Signal* signal) {
    dbus::MessageReader reader(signal);
    bool start = false;
    if (reader.PopBool(&start) && session_lock_) {
      session_lock_->OnPrepareForSleep(start);
    }
  }

  void OnLock(dbus::Signal* signal) {
    if (session_lock_) {
      session_lock_->RequestLock();
    }
  }

  void OnUnlock(dbus::Signal* signal) {
    if (session_lock_) {
      session_lock_->OnLogindUnlock();
    }
  }

  void OnNameOwnerChanged(dbus::Signal* signal) {
    dbus::MessageReader reader(signal);
    std::string name;
    std::string old_owner;
    std::string new_owner;
    if (reader.PopString(&name) && reader.PopString(&old_owner) &&
        reader.PopString(&new_owner) && name == "org.freedesktop.login1" &&
        new_owner.empty() && session_lock_) {
      session_lock_->OnLogindDisconnected();
    }
  }

  void OnSignalConnected(const std::string& interface_name,
                         const std::string& signal_name, bool success) {
    if (!success) {
      LOG(WARNING) << "Unable to subscribe to logind " << signal_name;
    }
  }

  scoped_refptr<dbus::Bus> bus_;
  raw_ptr<dbus::ObjectProxy> manager_proxy_ = nullptr;
  raw_ptr<dbus::ObjectProxy> session_proxy_ = nullptr;
  raw_ptr<ash::amelia::AmeliaSessionLock> session_lock_ = nullptr;
  base::WeakPtrFactory<AmeliaLogindClient> weak_factory_{this};
};

class AmeliaSecurityDelegate final : public exo::SecurityDelegate {
 public:
  bool CanSelfActivate(aura::Window* window) const override { return true; }
  bool CanLockPointer(aura::Window* window) const override { return true; }
  SetBoundsPolicy CanSetBounds(aura::Window* window) const override {
    return SetBoundsPolicy::ADJUST_IF_DECORATED;
  }
  bool CanAccessRemoteShell() const override { return false; }
  bool CanSetRestoreInfo() const override { return true; }
  bool CanSetSystemModal() const override { return true; }
  std::vector<ui::FileInfo> GetFilenames(
      ui::EndpointType source,
      const std::vector<uint8_t>& data) const override {
    return {};
  }
  void SendFileInfo(ui::EndpointType target,
                    const std::vector<ui::FileInfo>& files,
                    SendDataCallback callback) const override {
    std::move(callback).Run(nullptr);
  }
  void SendPickle(ui::EndpointType target,
                  const base::Pickle& pickle,
                  SendDataCallback callback) override {
    std::move(callback).Run(nullptr);
  }
};

class AmeliaDataExchangeDelegate final : public exo::DataExchangeDelegate {
 public:
  ui::EndpointType GetDataTransferEndpointType(
      aura::Window* window) const override {
    return ui::EndpointType::kDefault;
  }
  std::string GetMimeTypeForUriList(ui::EndpointType target) const override {
    return "text/uri-list";
  }
  bool HasUrlsInPickle(const base::Pickle& pickle) const override {
    return false;
  }
  std::vector<ui::FileInfo> ParseFileSystemSources(
      const ui::DataTransferEndpoint* source,
      const base::Pickle& pickle) const override {
    return {};
  }
};

class AmeliaAmbientClient final : public ash::AmbientClient {
 public:
  bool IsAmbientModeAllowed() override { return false; }
  void SetAmbientModeAllowedForTesting(bool allowed) override {}
  void RequestAccessToken(GetAccessTokenCallback callback) override {}
  void DownloadImage(
      const std::string& url,
      ash::ImageDownloader::DownloadCallback callback) override {
    std::move(callback).Run(gfx::ImageSkia());
  }
  scoped_refptr<network::SharedURLLoaderFactory> GetURLLoaderFactory()
      override {
    return nullptr;
  }
  scoped_refptr<network::SharedURLLoaderFactory> GetSigninURLLoaderFactory()
      override {
    return nullptr;
  }
  void RequestWakeLockProvider(
      mojo::PendingReceiver<device::mojom::WakeLockProvider> receiver)
      override {}
  bool ShouldUseProdServer() override { return false; }
};

class AmeliaSyncServiceProvider final : public ash::SyncServiceProvider {
 public:
  syncer::SyncService* Find(const AccountId& account_id) override {
    return nullptr;
  }
};

// In-process discardable memory allocator is shared via
// ScopedAmeliaDiscardableMemoryAllocator in amelia_context_factory.h.

int g_signal_pipe_write_fd = -1;

void HandleTerminationSignal(int sig) {
  if (g_signal_pipe_write_fd >= 0) {
    char byte = static_cast<char>(sig);
    ssize_t ignored = write(g_signal_pipe_write_fd, &byte, 1);
    (void)ignored;
  }
}

std::string StripUnquotedCommentAndQuotes(std::string_view value) {
  char quote = 0;
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    char c = value[i];
    if (quote == 0) {
      if (c == '#') {
        break;
      }
      if (c == '"' || c == '\'') {
        quote = c;
        continue;
      }
    } else if (c == quote) {
      quote = 0;
      continue;
    }
    out.push_back(c);
  }
  return std::string(base::TrimWhitespaceASCII(out, base::TRIM_ALL));
}

bool IsValidXkbToken(std::string_view token) {
  if (token.empty()) {
    return false;
  }
  for (char c : token) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

std::string ReadInitialKeyboardLayout() {
  std::string contents;
  if (!base::ReadFileToString(base::FilePath("/etc/default/keyboard"),
                              &contents)) {
    return "us";
  }
  std::string layout_raw;
  std::string variant_raw;
  for (std::string_view raw_line :
       base::SplitStringPiece(contents, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (raw_line.starts_with('#')) {
      continue;
    }
    if (raw_line.starts_with("XKBLAYOUT=")) {
      layout_raw = StripUnquotedCommentAndQuotes(raw_line.substr(10));
    } else if (raw_line.starts_with("XKBVARIANT=")) {
      variant_raw = StripUnquotedCommentAndQuotes(raw_line.substr(11));
    }
  }
  std::vector<std::string_view> layouts = base::SplitStringPiece(
      layout_raw, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
  std::vector<std::string_view> variants = base::SplitStringPiece(
      variant_raw, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_ALL);
  for (size_t i = 0; i < layouts.size(); ++i) {
    if (!IsValidXkbToken(layouts[i])) {
      continue;
    }
    std::string chosen(layouts[i]);
    if (i < variants.size() && IsValidXkbToken(variants[i])) {
      return chosen + "(" + std::string(variants[i]) + ")";
    }
    return chosen;
  }
  return "us";
}

}  // namespace

int main(int argc, char** argv) {
  signal(SIGPIPE, SIG_IGN);
  base::ScopedMemoryConsumerRegistry<base::DummyMemoryConsumerRegistry>
      memory_consumer_registry;
  base::AtExitManager exit_manager;
  base::CommandLine::Init(argc, argv);
  base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();

  logging::LoggingSettings log_settings;
  log_settings.logging_dest =
      logging::LOG_TO_SYSTEM_DEBUG_LOG | logging::LOG_TO_STDERR;
  logging::InitLogging(log_settings);
  base::debug::EnableInProcessStackDumping();

  ash::amelia::ScopedAmeliaDiscardableMemoryAllocator discardable_allocator;

  std::string enable_features = cmd->GetSwitchValueASCII("enable-features");
  std::string disable_features = cmd->GetSwitchValueASCII("disable-features");
  if (enable_features.find("Floss") == std::string::npos &&
      disable_features.find("Floss") == std::string::npos) {
    if (!disable_features.empty()) {
      disable_features.push_back(',');
    }
    disable_features += "Floss";
  }
  base::FeatureList::InitInstance(enable_features, disable_features);
  memory_consumer_registry.Get().OnFeatureListInitialized();

  mojo::core::InitFeatures();
  mojo::core::Init();

  base::SingleThreadTaskExecutor main_task_executor(base::MessagePumpType::UI);
  base::Thread io_thread("AmeliaIOThread");
  CHECK(io_thread.StartWithOptions(
      base::Thread::Options(base::MessagePumpType::IO, 0)));
  base::FileDescriptorWatcher file_descriptor_watcher(io_thread.task_runner());
  mojo::core::ScopedIPCSupport ipc_support(
      main_task_executor.task_runner(),
      mojo::core::ScopedIPCSupport::ShutdownPolicy::CLEAN);
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("amelia-shell");

  CHECK(base::i18n::InitializeICU());
  ash::RegisterPathProvider();
  chromeos::dbus_paths::RegisterPathProvider();
  ui::RegisterPathProvider();

  base::FilePath user_data_dir;
  if (base::PathService::Get(base::DIR_HOME, &user_data_dir)) {
    user_data_dir = user_data_dir.Append(".config/amelia-shell");
  } else {
    user_data_dir = base::FilePath("/tmp/amelia-shell");
  }
  base::CreateDirectory(user_data_dir);
  base::PathService::Override(ash::DIR_USER_DATA, user_data_dir);

  base::FilePath exe_dir;
  CHECK(base::PathService::Get(base::DIR_EXE, &exe_dir));
  base::FilePath pak_path = exe_dir.Append("amelia_shell_100_percent.pak");
  ui::ResourceBundle::InitSharedInstanceWithPakPath(pak_path);

  if (!cmd->HasSwitch("form-factor")) {
    cmd->AppendSwitchASCII("form-factor", "CHROMEBOOK");
  }

  if (!cmd->HasSwitch("ozone-platform")) {
    const char* wayland_env = std::getenv("WAYLAND_DISPLAY");
    const char* x11_env = std::getenv("DISPLAY");
    if (x11_env && *x11_env) {
      cmd->AppendSwitchASCII("ozone-platform", "x11");
    } else if (!wayland_env) {
      cmd->AppendSwitchASCII("ozone-platform", "drm");
    }
  }
  if (cmd->GetSwitchValueASCII("ozone-platform") == "x11" &&
      !cmd->HasSwitch("ash-host-window-bounds")) {
    cmd->AppendSwitchASCII("ash-host-window-bounds", "1280x720");
  }

  ui::OzonePlatform::InitParams ozone_params;
  ozone_params.single_process = true;
  ui::OzonePlatform::InitializeForUI(ozone_params);

  auto env = aura::Env::CreateInstance();
  auto context_factory = std::make_unique<ash::amelia::AmeliaContextFactory>();
  context_factory->Initialize();
  env->set_context_factory(context_factory.get());

  auto local_registry = base::MakeRefCounted<PrefRegistrySimple>();
  ash::RegisterLocalStatePrefs(local_registry.get(), true);
  ash::bluetooth_config::RegisterLocalStatePrefs(local_registry.get());
  auto local_state = CreatePersistentPrefService(
      std::move(local_registry), user_data_dir.Append("local_state.json"));

  auto signin_registry = base::MakeRefCounted<PrefRegistrySimple>();
  ash::RegisterSigninProfilePrefs(signin_registry.get(), "US", true);
  ash::bluetooth_config::RegisterProfilePrefs(signin_registry.get());
  auto signin_prefs = CreateInMemoryPrefService(std::move(signin_registry));

  auto user_registry = base::MakeRefCounted<PrefRegistrySimple>();
  ash::RegisterUserProfilePrefs(user_registry.get(), "US", true);
  ash::bluetooth_config::RegisterProfilePrefs(user_registry.get());
  user_manager::UserManager::RegisterProfilePrefs(user_registry.get());
  auto user_prefs = CreatePersistentPrefService(
      std::move(user_registry), user_data_dir.Append("user_prefs.json"));
  ash::SetShowDeskButtonInShelfPref(user_prefs.get(), true);

  base::RunLoop run_loop;
  ui::OzonePlatform::GetInstance()->PostCreateMainMessageLoop(
      run_loop.QuitWhenIdleClosure(), main_task_executor.task_runner());

  auto session_manager = std::make_unique<session_manager::SessionManager>(
      std::make_unique<AmeliaSessionManagerDelegate>(run_loop.QuitClosure()));
  auto user_manager = std::make_unique<user_manager::UserManagerImpl>(
      std::make_unique<AmeliaUserManagerDelegate>(), local_state.get());
  user_manager->Initialize();
  session_manager->OnUserManagerCreated(user_manager.get());
  auto auth_events_recorder = ash::AuthEventsRecorder::CreateForTesting();

  const bool use_fake_dbus = cmd->HasSwitch("amelia-fake-dbus");

  ash::SystemLocationProvider::Initialize(
      std::make_unique<AmeliaLocationProvider>());
  if (use_fake_dbus) {
    ash::CrasAudioClient::InitializeFake();
  } else {
    new ash::amelia::AmeliaCrasAudioClient();
  }
  ash::CrasAudioHandler::Initialize(
      mojo::NullRemote(), base::MakeRefCounted<ash::AudioDevicesPrefHandlerStub>());
  ash::input_method::InputMethodManager::Initialize(
      new AmeliaInputMethodManager(
          ui::OzonePlatform::GetInstance()->GetInputController()));
  if (ui::OzonePlatform::GetInstance()->GetInputController()) {
    std::string initial_layout = ReadInitialKeyboardLayout();
    ash::input_method::InputMethodManager::Get()
        ->GetImeKeyboard()
        ->SetCurrentKeyboardLayoutByName(
            initial_layout,
            base::BindOnce(
                [](std::string tried_layout, bool success) {
                  if (!success && tried_layout != "us") {
                    if (auto* imm =
                            ash::input_method::InputMethodManager::Get()) {
                      if (auto* kb = imm->GetImeKeyboard()) {
                        kb->SetCurrentKeyboardLayoutByName("us",
                                                           base::DoNothing());
                      }
                    }
                  }
                },
                initial_layout));
  }

  scoped_refptr<dbus::Bus> system_bus;
  if (!use_fake_dbus && !floss::features::IsFlossEnabled() &&
      base::PathExists(base::FilePath("/run/dbus/system_bus_socket"))) {
    dbus::Bus::Options bus_options;
    bus_options.bus_type = dbus::Bus::SYSTEM;
    bus_options.connection_type = dbus::Bus::PRIVATE;
    bus_options.dbus_task_runner = io_thread.task_runner();
    bus_options.disconnected_callback = base::DoNothing();
    system_bus = base::MakeRefCounted<dbus::Bus>(std::move(bus_options));
  }
  if (floss::features::IsFlossEnabled()) {
    floss::FlossDBusManager::InitializeFake();
  } else if (system_bus) {
    bluez::BluezDBusManager::Initialize(system_bus.get());
  } else {
    bluez::BluezDBusManager::InitializeFake();
  }
  ash::bluetooth_config::SetPrefs(user_prefs.get(), local_state.get());
  auto network_config = std::make_unique<ash::amelia::AmeliaCrosNetworkConfig>();
  network_config->SetPasswordPromptCallback(
      base::BindRepeating([](const std::string& ssid) {
        ash::amelia::ShowAmeliaWifiPasswordDialog(
            ssid, base::BindOnce([](bool connected) {
              if (connected) {
                if (auto* cfg = ash::amelia::AmeliaCrosNetworkConfig::Get()) {
                  cfg->RefreshNow(false);
                }
              }
            }));
      }));
  ash::network_config::OverrideInProcessInstanceForTesting(network_config.get());
  ash::RgbkbdClient::InitializeFake();
  if (use_fake_dbus) {
    chromeos::PowerManagerClient::InitializeFake();
  } else {
    new ash::amelia::AmeliaPowerManagerClient();
  }
  chromeos::PowerPolicyController::Initialize(
      chromeos::PowerManagerClient::Get());
  ash::TypecdClient::InitializeFake();
  auto dlc_client = std::make_unique<ash::FakeDlcserviceClient>();
  auto ambient_client = std::make_unique<AmeliaAmbientClient>();
  auto identity_manager_provider =
      std::make_unique<AmeliaIdentityManagerProvider>();
  auto sync_service_provider = std::make_unique<AmeliaSyncServiceProvider>();
  auto new_window_delegate = std::make_unique<AmeliaNewWindowDelegate>();
  auto views_delegate = std::make_unique<AmeliaViewsDelegate>();
  auto layout_provider = std::make_unique<views::LayoutProvider>();
  AmeliaAXPlatformDelegate ax_platform_delegate;
  auto ax_platform = std::make_unique<ui::AXPlatform>(ax_platform_delegate);
  auto wm_state = std::make_unique<wm::WMState>();
  auto system_monitor = std::make_unique<base::SystemMonitor>();
  auto statistics_provider =
      std::make_unique<ash::system::ScopedFakeStatisticsProvider>();
  statistics_provider->SetLoadingState(
      ash::system::StatisticsProvider::LoadingState::kFinished);
  audio::GlobalSoundsManager::Create(base::DoNothing());
  ash::LoginState::Initialize();
  ash::TypographyProvider::SetUiFont(
      ash::amelia::GetAmeliaStringSetting("ash.personalization.ui_font",
                                          "Roboto"),
      ash::amelia::GetAmeliaIntSetting("ash.personalization.ui_font_size", 12));

  ash::ShellInitParams init_params;
  init_params.delegate = std::make_unique<ash::amelia::AmeliaShellDelegate>();
  init_params.context_factory = context_factory.get();
  init_params.local_state = local_state.get();
  init_params.keyboard_ui_factory = std::make_unique<AmeliaKeyboardUIFactory>();
  ash::Shell::CreateInstance(std::move(init_params));

  ash::Shell* shell = ash::Shell::Get();
  auto a11y_client = std::make_unique<AmeliaAccessibilityControllerClient>();
  shell->accessibility_controller()->SetClient(a11y_client.get());
  auto wallpaper_manager =
      std::make_unique<ash::amelia::AmeliaWallpaperManager>();
  new_window_delegate->SetWallpaperManager(wallpaper_manager.get());
  auto wallpaper_client = std::make_unique<AmeliaWallpaperControllerClient>();
  wallpaper_client->SetWallpaperManager(wallpaper_manager.get());
  shell->wallpaper_controller()->SetClient(wallpaper_client.get());
  auto tray_client = std::make_unique<AmeliaSystemTrayClient>();
  tray_client->SetWallpaperManager(wallpaper_manager.get());
  shell->system_tray_model()->SetClient(tray_client.get());
  auto app_list_client = std::make_unique<ash::amelia::AmeliaAppListClient>();
  shell->app_list_controller()->SetClient(app_list_client.get());
  auto shelf_controller =
      std::make_unique<ash::amelia::AmeliaShelfController>();
  auto theme_sync = std::make_unique<ash::amelia::AmeliaThemeSync>();

  auto session_client = std::make_unique<AmeliaSessionControllerClient>(
      shell->session_controller(), signin_prefs.get(), user_prefs.get(),
      session_manager.get(), run_loop.QuitClosure());
  shell->session_controller()->SetClient(session_client.get());

  const LinuxUserIdentity linux_user = ResolveLinuxUserIdentity();
  const AccountId account_id = AccountId::FromUserEmail(linux_user.email);
  auto login_client = std::make_unique<AmeliaLoginScreenClient>(
      session_client.get(),
      linux_user.email.substr(0, linux_user.email.find('@')));
  if (ash::LoginScreen* login_screen = ash::LoginScreen::Get()) {
    login_screen->SetClient(login_client.get());
  }
  user_manager->EnsureUser(account_id, user_manager::UserType::kRegular, true);
  session_manager->CreateSession(account_id, linux_user.user_hash, false,
                                 false);

  ash::UserSession user_session;
  user_session.session_id = 1;
  user_session.user_info.type = user_manager::UserType::kRegular;
  user_session.user_info.account_id = account_id;
  user_session.user_info.display_name = linux_user.display_name;
  user_session.user_info.display_email = linux_user.email;
  ash::LoginUserInfo login_user;
  login_user.basic_user_info = user_session.user_info;
  login_user.is_signed_in = true;
  login_user.can_remove = false;
  shell->session_controller()->UpdateUserSession(std::move(user_session));
  shell->session_controller()->SetUserSessionOrder({1});
  if (ash::LoginScreen* login_screen = ash::LoginScreen::Get()) {
    if (ash::LoginScreenModel* model = login_screen->GetModel()) {
      model->SetUserList({login_user});
    }
  }

  ash::SessionInfo session_info;
  session_info.can_lock_screen = true;
  session_info.state = session_manager::SessionState::ACTIVE;
  session_client->UpdateSessionInfo(session_info);
  session_manager->SetSessionState(session_manager::SessionState::ACTIVE);
  shell->session_controller()->NotifyFirstSessionReady();
  const bool nested_x11 = cmd->GetSwitchValueASCII("ozone-platform") == "x11";
  const bool host_session =
      system_bus && !use_fake_dbus &&
      (!nested_x11 || cmd->HasSwitch("amelia-allow-nested-lock"));
  auto capture_source = base::BindRepeating(
      [](viz::mojom::FrameSinkManager* manager,
         ash::amelia::AmeliaCaptureTransport::ImageCallback callback,
         bool consent_granted,
         ash::amelia::AmeliaCaptureTransport::CaptureKind kind)
          -> ash::amelia::AmeliaCaptureTransport::CancelCallback {
        auto shared = std::make_shared<
            ash::amelia::AmeliaCaptureTransport::ImageCallback>(
            std::move(callback));
        if (consent_granted) {
          StartAmeliaCaptureRequest(manager, std::move(shared));
          return ash::amelia::AmeliaCaptureTransport::CancelCallback();
        }
        auto cancelled = std::make_shared<std::atomic<bool>>(false);
        uint64_t serial = ShowAmeliaCaptureConsentDialog(
            base::BindOnce(
                [](viz::mojom::FrameSinkManager* manager,
                   std::shared_ptr<
                       ash::amelia::AmeliaCaptureTransport::ImageCallback>
                       shared,
                   std::shared_ptr<std::atomic<bool>> cancelled,
                   bool allowed) {
                  using CaptureResult =
                      ash::amelia::AmeliaCaptureTransport::CaptureResult;
                  if (!allowed || cancelled->load(std::memory_order_acquire)) {
                    std::move(*shared).Run(CaptureResult::kCancelled, {},
                                           gfx::Size());
                    return;
                  }
                  base::SingleThreadTaskRunner::GetCurrentDefault()
                      ->PostDelayedTask(
                          FROM_HERE,
                          base::BindOnce(&StartAmeliaCaptureRequest, manager,
                                         std::move(shared), cancelled),
                          base::Milliseconds(60));
                },
                manager, shared, cancelled),
            kind);
        return base::BindOnce(
            [](uint64_t serial, std::shared_ptr<std::atomic<bool>> cancelled) {
              cancelled->store(true, std::memory_order_release);
              if (serial != 0 && serial == g_capture_consent_serial) {
                CancelAmeliaCaptureConsentDialog();
              }
            },
            serial, cancelled);
      },
      static_cast<viz::mojom::FrameSinkManager*>(context_factory.get()));
  ash::amelia::AmeliaCaptureTransport capture_transport(capture_source);
  auto session_lock_ui =
      std::make_unique<AmeliaSessionLockUi>(session_client.get());
  session_lock_ui->SetCaptureTransport(&capture_transport);
  std::unique_ptr<AmeliaLogindClient> logind_client;
  if (host_session) {
    logind_client = std::make_unique<AmeliaLogindClient>(system_bus);
  }
  auto polkit_agent = std::make_unique<ash::amelia::AmeliaPolkitAgent>();
  session_lock_ui->SetPolkitAgent(polkit_agent.get());
  if (host_session && system_bus && !use_fake_dbus) {
    polkit_agent->Start(system_bus);
  }
  scoped_refptr<dbus::Bus> session_bus;
  if (!use_fake_dbus) {
    const char* session_bus_addr = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    if (session_bus_addr && *session_bus_addr) {
      dbus::Bus::Options session_bus_options;
      session_bus_options.bus_type = dbus::Bus::SESSION;
      session_bus_options.connection_type = dbus::Bus::PRIVATE;
      session_bus_options.dbus_task_runner = io_thread.task_runner();
      session_bus_options.disconnected_callback = base::DoNothing();
      session_bus =
          base::MakeRefCounted<dbus::Bus>(std::move(session_bus_options));
    }
  }
  auto portal_bridge = std::make_unique<ash::amelia::AmeliaPortalBridge>();
  session_lock_ui->SetPortalBridge(portal_bridge.get());
  auto session_lock = std::make_unique<ash::amelia::AmeliaSessionLock>(
      session_lock_ui.get(), logind_client.get(),
      login_client->authenticator());
  session_lock->SetHostSession(host_session);
  session_client->SetSessionLock(session_lock.get());
  login_client->SetSessionLock(session_lock.get());
  if (logind_client) {
    logind_client->SetSessionLock(session_lock.get());
    const char* session_id = std::getenv("XDG_SESSION_ID");
    logind_client->Start(session_id ? session_id : "");
  }
  ash::amelia::AmeliaSessionLock::SetActiveInstance(session_lock.get());

  RestorePersistedSettings(shell, user_prefs.get(), account_id);
  app_list_client->Initialize(shell->app_list_controller(), user_data_dir);
  shelf_controller->Initialize(app_list_client.get(), user_data_dir);
  app_list_client->SetWindowActivator(base::BindRepeating(
      [](ash::amelia::AmeliaShelfController* shelf, const std::string& id) {
        return shelf ? shelf->ActivateOrToggleApp(id, true) : false;
      },
      base::Unretained(shelf_controller.get())));
  wallpaper_manager->Initialize(shell->wallpaper_controller(), account_id,
                                ash::amelia::GetAmeliaConfigDir());
  theme_sync->Initialize();
  theme_sync->SetAppearanceChangedCallback(base::BindRepeating(
      &ash::amelia::AmeliaPortalBridge::NotifyAppearanceChanged,
      base::Unretained(portal_bridge.get())));
  if (session_bus && !use_fake_dbus) {
    portal_bridge->Start(
        session_bus,
        static_cast<viz::mojom::FrameSinkManager*>(context_factory.get()),
        theme_sync.get(), wallpaper_manager.get());
  }
  network_config->Start();
  ash::amelia::ApplyLauncherLogoFromSettings();

  ash::amelia::PersonalizationCallbacks pers_callbacks;
  pers_callbacks.account_id = account_id;
  pers_callbacks.on_wallpaper_changed = base::BindRepeating(
      &ash::amelia::AmeliaWallpaperManager::ReloadFromConfig,
      base::Unretained(wallpaper_manager.get()));
  pers_callbacks.on_icons_changed = base::BindRepeating(
      [](ash::amelia::AmeliaAppListClient* app_list,
         ash::amelia::AmeliaShelfController* shelf) {
        if (app_list) {
          app_list->ReloadAppsAndIcons();
        }
        if (shelf) {
          shelf->RefreshIcons();
        }
      },
      base::Unretained(app_list_client.get()),
      base::Unretained(shelf_controller.get()));
  pers_callbacks.on_theme_or_font_changed = base::BindRepeating(
      &ash::amelia::AmeliaThemeSync::ForceSync,
      base::Unretained(theme_sync.get()));

  wallpaper_manager->SetOpenPickerCallback(base::BindRepeating(
      &ash::amelia::ShowAmeliaPersonalizationWindow, pers_callbacks));
  tray_client->SetOpenSettingsCallback(base::BindRepeating(
      [](ash::amelia::PersonalizationCallbacks cb, const std::string& section) {
        ash::amelia::ShowAmeliaSettingsWindow(cb, section);
      },
      pers_callbacks));
  app_list_client->SetNativeAppLauncher(base::BindRepeating(
      [](ash::amelia::PersonalizationCallbacks cb, const std::string& id,
         const std::string& arg) {
        if (id == "amelia-settings.desktop") {
          ash::amelia::ShowAmeliaSettingsWindow(cb, arg);
          return true;
        }
        if (id == "amelia-wallpaper.desktop") {
          ash::amelia::ShowAmeliaPersonalizationWindow(cb);
          return true;
        }
        if (id == "amelia-store.desktop") {
          ash::amelia::ShowAmeliaStoreWindow(arg);
          return true;
        }
        return false;
      },
      pers_callbacks));

  int exit_code = 0;
  ash::amelia::AmeliaShellIpc shell_ipc;
  if (!shell_ipc.Start(base::BindRepeating(
      [](ash::amelia::PersonalizationCallbacks cb,
         const std::string& cmd) -> std::string {
        if (cmd == "open:wallpaper") {
          ash::amelia::ShowAmeliaPersonalizationWindow(cb);
        } else if (cmd == "open:settings") {
          ash::amelia::ShowAmeliaSettingsWindow(cb);
        } else if (cmd.starts_with("open:settings:")) {
          ash::amelia::ShowAmeliaSettingsWindow(cb, cmd.substr(14));
        } else if (cmd == "open:store") {
          ash::amelia::ShowAmeliaStoreWindow();
        } else if (cmd.starts_with("open:store:")) {
          ash::amelia::ShowAmeliaStoreWindow(cmd.substr(11));
        } else {
          return "ERR unknown";
        }
        return "OK";
      },
      pers_callbacks))) {
    LOG(ERROR) << "Cannot start session control socket.";
    exit_code = 1;
  }

  std::unique_ptr<exo::WMHelper> wm_helper;
  std::unique_ptr<exo::Display> exo_display;
  std::unique_ptr<exo::wayland::Server> wayland_server;
  std::unique_ptr<ash::amelia::AmeliaInputMethodBridge> input_method_bridge;
  AmeliaFocusChangeObserver focus_change_observer;
  aura::client::FocusClient* focus_client = nullptr;
  int sig_pipe[2] = {-1, -1};
  std::unique_ptr<base::FileDescriptorWatcher::Controller> sig_watcher;

  if (exit_code == 0) {
    session_lock_ui->SetShellIpc(&shell_ipc);
    const char* session_dir = std::getenv("AMELIA_SESSION_DIR");
    if (session_dir && *session_dir &&
        !capture_transport.Start(base::FilePath(session_dir))) {
      LOG(ERROR) << "Cannot start capture transport.";
    }

    if (aura::Window* root = ash::Shell::GetPrimaryRootWindow()) {
      root->Show();
      if (aura::WindowTreeHost* host = root->GetHost()) {
        host->Show();
      }
    }
    if (auto* cursor_manager = shell->cursor_manager()) {
      cursor_manager->SetCursor(ui::mojom::CursorType::kPointer);
      cursor_manager->ShowCursor();
    }

    if (!cmd->HasSwitch("wayland-server-socket")) {
      const char* xdg_dir = std::getenv("XDG_RUNTIME_DIR");
      if (xdg_dir &&
          base::PathExists(base::FilePath(xdg_dir).Append("wayland-0"))) {
        cmd->AppendSwitchASCII("wayland-server-socket", "amelia-0");
      }
    }

    wm_helper = std::make_unique<exo::WMHelper>();
    exo_display = std::make_unique<exo::Display>(
        std::make_unique<AmeliaDataExchangeDelegate>());
    wayland_server = exo::wayland::Server::Create(
        exo_display.get(), std::make_unique<AmeliaSecurityDelegate>());
    if (wayland_server) {
      wayland_server->StartWithDefaultPath(base::BindOnce(
          [](ash::amelia::AmeliaShellIpc* ipc, bool success) {
            ipc->SetInitialized(success);
            if (success) {
              LOG(INFO) << "Exo Wayland server listening.";
            } else {
              LOG(WARNING) << "Exo Wayland server failed to start.";
            }
          },
          &shell_ipc));
    }

    input_method_bridge = ash::amelia::AmeliaInputMethodBridge::CreateDefault(
        exo_display ? exo_display->seat() : nullptr);
    ash::amelia::AmeliaInputMethodBridge::SetActiveInstance(
        input_method_bridge.get());
    exo::wayland::SetInputMethodEngineObserver(
        base::BindRepeating([](bool connected) {
          if (ash::amelia::AmeliaInputMethodBridge* bridge =
                  ash::amelia::AmeliaInputMethodBridge::GetActiveInstance()) {
            bridge->SetEngineConnected(connected);
          }
        }),
        base::BindRepeating([](bool has_preedit) {
          if (ash::amelia::AmeliaInputMethodBridge* bridge =
                  ash::amelia::AmeliaInputMethodBridge::GetActiveInstance()) {
            bridge->OnPreeditChanged(has_preedit);
          }
        }));
    input_method_bridge->Start();

    focus_client =
        aura::client::GetFocusClient(ash::Shell::GetPrimaryRootWindow());
    if (focus_client) {
      focus_client->AddObserver(&focus_change_observer);
    }

    if (pipe2(sig_pipe, O_NONBLOCK | O_CLOEXEC) == 0) {
      g_signal_pipe_write_fd = sig_pipe[1];
      struct sigaction sa{};
      sa.sa_handler = &HandleTerminationSignal;
      sigemptyset(&sa.sa_mask);
      sa.sa_flags = SA_RESTART;
      sigaction(SIGTERM, &sa, nullptr);
      sigaction(SIGINT, &sa, nullptr);
      sig_watcher = base::FileDescriptorWatcher::WatchReadable(
          sig_pipe[0],
          base::BindRepeating(
              [](int read_fd, base::RepeatingClosure quit) {
                char buf[16];
                while (read(read_fd, buf, sizeof(buf)) > 0) {
                }
                quit.Run();
              },
              sig_pipe[0], run_loop.QuitWhenIdleClosure()));
    }

    run_loop.Run();
  }

  sig_watcher.reset();
  CancelAmeliaCaptureConsentDialog();
  session_lock_ui->SetShellIpc(nullptr);
  session_lock_ui->SetPolkitAgent(nullptr);
  session_lock_ui->SetPortalBridge(nullptr);
  session_lock_ui->SetCaptureTransport(nullptr);
  portal_bridge->Stop();
  theme_sync->SetAppearanceChangedCallback(base::NullCallback());
  capture_transport.Stop();
  shell_ipc.Stop();
  g_signal_pipe_write_fd = -1;
  if (sig_pipe[0] >= 0) {
    close(sig_pipe[0]);
  }
  if (sig_pipe[1] >= 0) {
    close(sig_pipe[1]);
  }

  ash::amelia::AmeliaSessionLock::SetActiveInstance(nullptr);
  session_lock.reset();
  polkit_agent->Stop();
  polkit_agent.reset();
  portal_bridge.reset();
  if (session_bus) {
    session_bus->ShutdownOnDBusThreadAndBlock();
    session_bus.reset();
  }
  logind_client.reset();
  session_lock_ui.reset();
  if (ash::LockScreen::HasInstance()) {
    ash::LockScreen::Get()->Destroy();
  }
  user_prefs->CommitPendingWrite();
  local_state->CommitPendingWrite();
  if (focus_client) {
    focus_client->RemoveObserver(&focus_change_observer);
  }
  exo::wayland::ResetInputMethodEngineObserver();
  if (input_method_bridge) {
    input_method_bridge->Stop();
    ash::amelia::AmeliaInputMethodBridge::SetActiveInstance(nullptr);
    input_method_bridge.reset();
  }
  wayland_server.reset();
  exo_display.reset();
  wm_helper.reset();
  theme_sync->Shutdown();
  theme_sync.reset();
  wallpaper_manager->Shutdown();
  app_list_client->SetWindowActivator(base::NullCallback());
  shelf_controller->Shutdown();
  shelf_controller.reset();
  new_window_delegate->SetWallpaperManager(nullptr);
  wallpaper_client->SetWallpaperManager(nullptr);
  tray_client->SetWallpaperManager(nullptr);
  wallpaper_manager.reset();
  shell->wallpaper_controller()->SetClient(nullptr);
  shell->app_list_controller()->ClearActiveModel();
  shell->app_list_controller()->SetClient(nullptr);
  shell->system_tray_model()->SetClient(nullptr);
  shell->accessibility_controller()->SetClient(nullptr);
  login_client.reset();
  session_client.reset();
  app_list_client.reset();
  tray_client.reset();
  wallpaper_client.reset();
  a11y_client.reset();
  shell->ShutdownEventDispatch();
  ash::Shell::DeleteInstance();
  base::RunLoop().RunUntilIdle();

  network_config->Stop();
  ash::network_config::OverrideInProcessInstanceForTesting(nullptr);
  network_config.reset();
  ash::bluetooth_config::Shutdown();
  dlc_client.reset();
  layout_provider.reset();
  views_delegate.reset();
  new_window_delegate.reset();
  sync_service_provider.reset();
  identity_manager_provider.reset();
  ambient_client.reset();
  ash::LoginState::Shutdown();
  ash::TypecdClient::Shutdown();
  chromeos::PowerPolicyController::Shutdown();
  chromeos::PowerManagerClient::Shutdown();
  ash::RgbkbdClient::Shutdown();
  if (floss::features::IsFlossEnabled()) {
    floss::FlossDBusManager::Shutdown();
  } else {
    bluez::BluezDBusManager::Shutdown();
  }
  if (system_bus) {
    system_bus->ShutdownOnDBusThreadAndBlock();
    system_bus.reset();
  }
  user_prefs->CommitPendingWrite();
  local_state->CommitPendingWrite();
  ash::input_method::InputMethodManager::Shutdown();
  audio::GlobalSoundsManager::Shutdown();
  ash::CrasAudioHandler::Shutdown();
  ash::CrasAudioClient::Shutdown();
  statistics_provider.reset();
  system_monitor.reset();
  wm_state.reset();
  ax_platform.reset();
  auth_events_recorder.reset();
  session_manager.reset();
  user_manager->Destroy();
  user_manager.reset();
  ui::OzonePlatform::GetInstance()->PostMainMessageLoopRun();

  return exit_code;
}
