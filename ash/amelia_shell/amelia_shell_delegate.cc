// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_shell_delegate.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ash/accelerators/accelerator_prefs_delegate.h"
#include "ash/accessibility/accessibility_delegate.h"
#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/api/tasks/tasks_delegate.h"
#include "ash/capture_mode/capture_mode_types.h"
#include "ash/clipboard/clipboard_history_controller_delegate.h"
#include "ash/public/cpp/capture_mode/capture_mode_delegate.h"
#include "ash/public/cpp/clipboard_image_model_factory.h"
#include "ash/public/cpp/desk_template.h"
#include "ash/public/cpp/nearby_share_delegate.h"
#include "ash/public/cpp/saved_desk_delegate.h"
#include "ash/public/cpp/scanner/scanner_delegate.h"
#include "ash/public/cpp/scanner/scanner_feedback_info.h"
#include "ash/system/focus_mode/focus_mode_delegate.h"
#include "ash/system/focus_mode/sounds/youtube_music/youtube_music_client.h"
#include "ash/system/media/media_notification_provider.h"
#include "ash/system/video_conference/video_conference_common.h"
#include "ash/user_education/user_education_delegate.h"
#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/functional/callback.h"
#include "base/path_service.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/time/time.h"
#include "chromeos/ash/components/audio/system_sounds_delegate_impl.h"
#include "chromeos/ash/services/recording/public/mojom/recording_service.mojom.h"
#include "components/app_restore/app_launch_info.h"
#include "components/global_media_controls/public/constants.h"
#include "components/global_media_controls/public/views/media_item_ui_device_selector.h"
#include "components/global_media_controls/public/views/media_item_ui_footer.h"
#include "components/user_education/common/tutorial/tutorial_description.h"
#include "components/version_info/channel.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/base/interaction/element_identifier.h"
#include "ui/base/models/image_model.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/image/image.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/vector_icon_types.h"
#include "url/origin.h"

namespace ash::amelia {
namespace {

base::FilePath GetStandaloneDownloadsDir() {
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    base::FilePath downloads = home.Append("Downloads");
    if (base::CreateDirectory(downloads)) {
      return downloads;
    }
  }
  return base::FilePath("/tmp");
}

base::FilePath GetScreenshotsDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  base::FilePath pictures;
  const std::optional<std::string> pictures_dir =
      env->GetVar("XDG_PICTURES_DIR");
  if (pictures_dir && !pictures_dir->empty()) {
    pictures = base::FilePath(*pictures_dir);
  } else if (base::PathService::Get(base::DIR_HOME, &pictures)) {
    pictures = pictures.Append("Pictures");
  }
  if (!pictures.empty()) {
    base::FilePath screenshots = pictures.Append("Screenshots");
    if (base::CreateDirectory(screenshots)) {
      return screenshots;
    }
  }
  return GetStandaloneDownloadsDir();
}

void OpenCaptureFile(const base::FilePath& file_path) {
  if (file_path.empty()) {
    return;
  }
  base::LaunchOptions options;
  ApplySessionDisplayEnv(&options);
  base::Process process =
      base::LaunchProcess({"xdg-open", file_path.value()}, options);
  if (process.IsValid()) {
    base::EnsureProcessGetsReaped(std::move(process));
  }
}

class AmeliaAccessibilityDelegate final : public AccessibilityDelegate {
 public:
  void SetMagnifierEnabled(bool enabled) override {
    magnifier_enabled_ = enabled;
  }
  bool IsMagnifierEnabled() const override { return magnifier_enabled_; }
  bool ShouldShowAccessibilityMenu() const override { return false; }
  void SaveScreenMagnifierScale(double scale) override { scale_ = scale; }
  double GetSavedScreenMagnifierScale() override { return scale_; }
  std::unique_ptr<AccessibilityPrefsCustomAssociator>
  CreatePrefsCustomAssociator(PrefService* pref_service) override {
    return nullptr;
  }

 private:
  bool magnifier_enabled_ = false;
  double scale_ = 2.0;
};

class AmeliaAcceleratorPrefsDelegate final : public AcceleratorPrefsDelegate {
 public:
  bool IsUserEnterpriseManaged() const override { return false; }
};

class AmeliaClipboardHistoryControllerDelegate final
    : public ClipboardHistoryControllerDelegate {
 public:
  bool Paste() const override { return false; }
};

class AmeliaClipboardImageModelFactory final
    : public ClipboardImageModelFactory {
 public:
  void Render(const base::UnguessableToken& id,
              const std::string& html_markup,
              const gfx::Size& bounding_box_size,
              const std::optional<ui::DataTransferEndpoint>& data_src,
              ImageModelCallback callback) override {
    std::move(callback).Run(ui::ImageModel());
  }
  void CancelRequest(const base::UnguessableToken& id) override {}
  void CancelAllRequests() override {}
  void Activate() override {}
  void Deactivate() override {}
  void RenderCurrentPendingRequests() override {}
  void OnShutdown() override {}
};

class AmeliaCaptureModeDelegate final : public CaptureModeDelegate {
 public:
  base::FilePath GetUserDefaultDownloadsFolder() const override {
    return GetScreenshotsDir();
  }
  void OpenScreenCaptureItem(const base::FilePath& file_path) override {
    OpenCaptureFile(file_path);
  }
  void OpenScreenshotInImageEditor(const base::FilePath& file_path) override {
    OpenCaptureFile(file_path);
  }
  bool Uses24HourFormat() const override { return true; }
  void CheckCaptureModeInitRestrictionByDlp(
      bool shutting_down,
      OnCaptureModeDlpRestrictionChecked callback) override {
    std::move(callback).Run(/*proceed=*/true);
  }
  void CheckCaptureOperationRestrictionByDlp(
      const aura::Window* window,
      const gfx::Rect& bounds,
      OnCaptureModeDlpRestrictionChecked callback) override {
    std::move(callback).Run(/*proceed=*/true);
  }
  bool IsCaptureAllowedByPolicy() const override { return true; }
  bool IsSearchAllowedByPolicy() const override { return false; }
  void StartObservingRestrictedContent(
      const aura::Window* window,
      const gfx::Rect& bounds,
      base::OnceClosure stop_callback) override {}
  void StopObservingRestrictedContent(
      OnCaptureModeDlpRestrictionChecked callback) override {
    std::move(callback).Run(/*proceed=*/true);
  }
  void OnCaptureImageAttempted(const aura::Window* window,
                               const gfx::Rect& bounds) override {}
  mojo::Remote<recording::mojom::RecordingService> LaunchRecordingService()
      override {
    return {};
  }
  void BindAudioStreamFactory(
      mojo::PendingReceiver<media::mojom::AudioStreamFactory> receiver)
      override {}
  void OnSessionStateChanged(bool started) override {}
  void OnServiceRemoteReset() override {}
  bool GetDriveFsMountPointPath(base::FilePath* path) const override {
    return false;
  }
  base::FilePath GetAndroidFilesPath() const override { return {}; }
  base::FilePath GetLinuxFilesPath() const override { return {}; }
  base::FilePath GetOneDriveMountPointPath() const override { return {}; }
  base::FilePath GetOneDriveVirtualPath() const override { return {}; }
  PolicyCapturePath GetPolicyCapturePath() const override {
    return PolicyCapturePath();
  }
  void ConnectToVideoSourceProvider(
      mojo::PendingReceiver<video_capture::mojom::VideoSourceProvider> receiver)
      override {}
  void GetDriveFsFreeSpaceBytes(OnGotDriveFsFreeSpace callback) override {
    std::move(callback).Run(0);
  }
  bool IsCameraDisabledByPolicy() const override { return false; }
  bool IsAudioCaptureDisabledByPolicy() const override { return false; }
  void RegisterVideoConferenceManagerClient(
      VideoConferenceManagerClient* client,
      const base::UnguessableToken& client_id) override {}
  void UnregisterVideoConferenceManagerClient(
      const base::UnguessableToken& client_id) override {}
  void UpdateVideoConferenceManager(
      VideoConferenceMediaUsageStatus status) override {}
  void NotifyDeviceUsedWhileDisabled(
      VideoConferenceMediaDevice device) override {}
  void FinalizeSavedFile(
      base::OnceCallback<void(bool, const base::FilePath&)> callback,
      const base::FilePath& path,
      const gfx::Image& thumbnail,
      bool for_video) override {
    std::move(callback).Run(true, path);
  }
  base::FilePath RedirectFilePath(const base::FilePath& path) override {
    return path;
  }
  std::unique_ptr<AshWebView> CreateSearchResultsView() const override {
    return nullptr;
  }
  void DetectTextInImage(const SkBitmap& image,
                         OnTextDetectionComplete callback) override {
    std::move(callback).Run(std::nullopt);
  }
  void SendLensWebRegionSearch(
      const gfx::Image& original_image,
      bool is_standalone_session,
      const AccountId& account_id,
      OnSearchUrlFetchedCallback search_callback,
      OnTextDetectionComplete text_callback,
      OnLensErrorCallback error_callback) override {}
  bool IsNetworkConnectionOffline() const override { return false; }
  void DeleteRemoteFile(const base::FilePath& path,
                        base::OnceCallback<void(bool)> callback) override {
    std::move(callback).Run(false);
  }
  bool ActiveUserDefaultSearchProviderIsGoogle() const override {
    return false;
  }
};

class AmeliaSavedDeskDelegate final : public SavedDeskDelegate {
 public:
  void GetAppLaunchDataForSavedDesk(
      aura::Window* window,
      GetAppLaunchDataCallback callback) const override {
    std::move(callback).Run({});
  }
  desks_storage::DeskModel* GetDeskModel() override { return nullptr; }
  desks_storage::AdminTemplateService* GetAdminTemplateService() override {
    return nullptr;
  }
  bool IsWindowPersistable(aura::Window* window) const override {
    return true;
  }
  std::optional<gfx::ImageSkia> MaybeRetrieveIconForSpecialIdentifier(
      const std::string& identifier,
      const ui::ColorProvider* color_provider) const override {
    return std::nullopt;
  }
  void GetIconForAppId(
      const std::string& app_id,
      int desired_icon_size,
      base::OnceCallback<void(const gfx::ImageSkia&)> callback) const override {
    std::move(callback).Run(gfx::ImageSkia());
  }
  void LaunchAppsFromSavedDesk(
      std::unique_ptr<DeskTemplate> saved_desk) override {}
  bool IsWindowSupportedForSavedDesk(aura::Window* window) const override {
    return true;
  }
  std::string GetAppShortName(const std::string& app_id) override {
    return std::string();
  }
  bool IsAppAvailable(const std::string& app_id) const override {
    return true;
  }
};

class AmeliaFocusModeDelegate final : public FocusModeDelegate {
 public:
  std::unique_ptr<youtube_music::YouTubeMusicClient> CreateYouTubeMusicClient(
      const AccountId& account_id,
      const std::string& device_id) override {
    return nullptr;
  }
  const std::string& GetLocale() override { return locale_; }
  bool IsMinorUser() override { return false; }

 private:
  std::string locale_ = "en-US";
};

class AmeliaTasksDelegate final : public api::TasksDelegate {
 public:
  void UpdateClientForProfileSwitch(const AccountId& account_id) override {}
  void GetTaskLists(bool force_fetch,
                    api::TasksClient::GetTaskListsCallback callback) override {
    std::move(callback).Run(false, std::nullopt, nullptr);
  }
  void GetTasks(const std::string& task_list_id,
                bool force_fetch,
                api::TasksClient::GetTasksCallback callback) override {
    std::move(callback).Run(false, std::nullopt, nullptr);
  }
  void AddTask(const std::string& task_list_id,
               const std::string& title,
               api::TasksClient::OnTaskSavedCallback callback) override {
    std::move(callback).Run(google_apis::OTHER_ERROR, nullptr);
  }
  void UpdateTask(const std::string& task_list_id,
                  const std::string& task_id,
                  const std::string& title,
                  bool completed,
                  api::TasksClient::OnTaskSavedCallback callback) override {
    std::move(callback).Run(google_apis::OTHER_ERROR, nullptr);
  }
};

class AmeliaScannerDelegate final : public ScannerDelegate {
 public:
  ScannerProfileScopedDelegate* GetProfileScopedDelegate() override {
    return nullptr;
  }
  void OpenFeedbackDialog(
      const AccountId& account_id,
      ScannerFeedbackInfo feedback_info,
      SendFeedbackCallback send_feedback_callback) override {}
};

class AmeliaMediaNotificationProvider final : public MediaNotificationProvider {
 public:
  AmeliaMediaNotificationProvider() { MediaNotificationProvider::Set(this); }
  ~AmeliaMediaNotificationProvider() override {
    if (MediaNotificationProvider::Get() == this) {
      MediaNotificationProvider::Set(nullptr);
    }
  }

  void AddObserver(MediaNotificationProviderObserver* observer) override {}
  void RemoveObserver(MediaNotificationProviderObserver* observer) override {}
  bool HasActiveNotifications() override { return false; }
  bool HasFrozenNotifications() override { return false; }
  std::unique_ptr<views::View> GetMediaNotificationListView(
      int separator_thickness,
      bool should_clip_height,
      global_media_controls::GlobalMediaControlsEntryPoint entry_point,
      const std::string& show_devices_for_item_id) override {
    return std::make_unique<views::View>();
  }
  void OnBubbleClosing() override {}
  global_media_controls::MediaItemManager* GetMediaItemManager() override {
    return nullptr;
  }
  std::unique_ptr<global_media_controls::MediaItemUIDeviceSelector>
  BuildDeviceSelectorView(
      const std::string& id,
      base::WeakPtr<media_message_center::MediaNotificationItem> item,
      global_media_controls::GlobalMediaControlsEntryPoint entry_point,
      bool show_devices) override {
    return nullptr;
  }
  std::unique_ptr<global_media_controls::MediaItemUIFooter> BuildFooterView(
      const std::string& id,
      base::WeakPtr<media_message_center::MediaNotificationItem> item)
      override {
    return nullptr;
  }
  void UpdateMediaItemSourceOrigin(
      const std::string& id,
      const std::optional<url::Origin>& origin) override {}
};

class AmeliaNearbyShareDelegate final : public NearbyShareDelegate {
 public:
  bool IsEnabled() override { return false; }
  void SetEnabled(bool enabled) override {}
  bool IsPodButtonVisible() override { return false; }
  bool IsHighVisibilityOn() override { return false; }
  bool IsOnboardingComplete() override { return false; }
  bool IsEnableHighVisibilityRequestActive() const override { return false; }
  base::TimeTicks HighVisibilityShutoffTime() const override {
    return base::TimeTicks();
  }
  void EnableHighVisibility() override {}
  void DisableHighVisibility() override {}
  void ShowNearbyShareSettings() const override {}
  void ShowOnboardingPage() const override {}
  const gfx::VectorIcon& GetIcon(bool on_icon) const override {
    return gfx::VectorIcon::EmptyIcon();
  }
  std::u16string GetPlaceholderFeatureName() const override { return {}; }
  ::nearby_share::mojom::Visibility GetVisibility() const override {
    return ::nearby_share::mojom::Visibility::kNoOne;
  }
  void SetVisibility(::nearby_share::mojom::Visibility visibility) override {}
};

class AmeliaUserEducationDelegate final : public UserEducationDelegate {
 public:
  std::optional<ui::ElementIdentifier> GetElementIdentifierForAppId(
      const std::string& app_id) const override {
    return std::nullopt;
  }
  const std::optional<bool>& IsNewUser(
      const AccountId& account_id) const override {
    return is_new_user_;
  }
  bool IsTutorialRegistered(const AccountId& account_id,
                            TutorialId tutorial_id) const override {
    return false;
  }
  void RegisterTutorial(
      const AccountId& account_id,
      TutorialId tutorial_id,
      user_education::TutorialDescription tutorial_description) override {}
  void StartTutorial(const AccountId& account_id,
                     TutorialId tutorial_id,
                     ui::ElementContext element_context,
                     base::OnceClosure completed_callback,
                     base::OnceClosure aborted_callback) override {
    if (aborted_callback) {
      std::move(aborted_callback).Run();
    }
  }
  void AbortTutorial(
      const AccountId& account_id,
      std::optional<TutorialId> tutorial_id = std::nullopt) override {}
  void LaunchSystemWebAppAsync(const AccountId& account_id,
                               SystemWebAppType system_web_app_type,
                               apps::LaunchSource launch_source,
                               int64_t display_id) override {}
  bool IsRunningTutorial(
      const AccountId& account_id,
      std::optional<TutorialId> tutorial_id = std::nullopt) const override {
    return false;
  }

 private:
  std::optional<bool> is_new_user_ = false;
};

}  // namespace

AmeliaShellDelegate::AmeliaShellDelegate() = default;
AmeliaShellDelegate::~AmeliaShellDelegate() = default;

std::unique_ptr<CaptureModeDelegate>
AmeliaShellDelegate::CreateCaptureModeDelegate(PrefService* local_state) const {
  return std::make_unique<AmeliaCaptureModeDelegate>();
}

std::unique_ptr<ClipboardHistoryControllerDelegate>
AmeliaShellDelegate::CreateClipboardHistoryControllerDelegate() const {
  return std::make_unique<AmeliaClipboardHistoryControllerDelegate>();
}

std::unique_ptr<ClipboardImageModelFactory>
AmeliaShellDelegate::CreateClipboardImageModelFactory() const {
  return std::make_unique<AmeliaClipboardImageModelFactory>();
}

std::unique_ptr<CoralDelegate> AmeliaShellDelegate::CreateCoralDelegate() const {
  return nullptr;
}

std::unique_ptr<GameDashboardDelegate>
AmeliaShellDelegate::CreateGameDashboardDelegate() const {
  return nullptr;
}

std::unique_ptr<AcceleratorPrefsDelegate>
AmeliaShellDelegate::CreateAcceleratorPrefsDelegate() const {
  return std::make_unique<AmeliaAcceleratorPrefsDelegate>();
}

AccessibilityDelegate* AmeliaShellDelegate::CreateAccessibilityDelegate() {
  return new AmeliaAccessibilityDelegate();
}

std::unique_ptr<BackGestureContextualNudgeDelegate>
AmeliaShellDelegate::CreateBackGestureContextualNudgeDelegate(
    BackGestureContextualNudgeController* controller) {
  return nullptr;
}

std::unique_ptr<MediaNotificationProvider>
AmeliaShellDelegate::CreateMediaNotificationProvider() {
  return std::make_unique<AmeliaMediaNotificationProvider>();
}

std::unique_ptr<NearbyShareDelegate>
AmeliaShellDelegate::CreateNearbyShareDelegate(
    NearbyShareController* controller) const {
  return std::make_unique<AmeliaNearbyShareDelegate>();
}

std::unique_ptr<SavedDeskDelegate>
AmeliaShellDelegate::CreateSavedDeskDelegate() const {
  return std::make_unique<AmeliaSavedDeskDelegate>();
}

std::unique_ptr<api::TasksDelegate> AmeliaShellDelegate::CreateTasksDelegate()
    const {
  return std::make_unique<AmeliaTasksDelegate>();
}

std::unique_ptr<TabStripDelegate> AmeliaShellDelegate::CreateTabStripDelegate()
    const {
  return nullptr;
}

std::unique_ptr<FocusModeDelegate>
AmeliaShellDelegate::CreateFocusModeDelegate() const {
  return std::make_unique<AmeliaFocusModeDelegate>();
}

std::unique_ptr<SystemSoundsDelegate>
AmeliaShellDelegate::CreateSystemSoundsDelegate() const {
  return std::make_unique<SystemSoundsDelegateImpl>();
}

std::unique_ptr<UserEducationDelegate>
AmeliaShellDelegate::CreateUserEducationDelegate() const {
  return std::make_unique<AmeliaUserEducationDelegate>();
}

std::unique_ptr<ScannerDelegate> AmeliaShellDelegate::CreateScannerDelegate()
    const {
  return std::make_unique<AmeliaScannerDelegate>();
}

scoped_refptr<network::SharedURLLoaderFactory>
AmeliaShellDelegate::GetBrowserProcessUrlLoaderFactory() {
  return nullptr;
}

bool AmeliaShellDelegate::CanGoBack(gfx::NativeWindow window) const {
  return true;
}

void AmeliaShellDelegate::SetTabScrubberEnabled(bool enabled) {}

void AmeliaShellDelegate::BindMultiDeviceSetup(
    mojo::PendingReceiver<multidevice_setup::mojom::MultiDeviceSetup>
        receiver) {}

bool AmeliaShellDelegate::IsSessionRestoreInProgress() const {
  return false;
}

void AmeliaShellDelegate::SetUpEnvironmentForLockedFullscreen(
    const WindowState& window_state) {}

bool AmeliaShellDelegate::IsLoggingRedirectDisabled() const {
  return true;
}

base::FilePath AmeliaShellDelegate::GetPrimaryUserDownloadsFolder() const {
  return GetStandaloneDownloadsDir();
}

base::FilePath AmeliaShellDelegate::CrackFileSystemUrl(
    const GURL& file_system_url) const {
  return {};
}

void AmeliaShellDelegate::OpenFeedbackDialog(
    FeedbackSource source,
    const std::string& description_template,
    const std::string& category_tag) {}

bool AmeliaShellDelegate::SendSpecializedFeatureFeedback(
    const AccountId& account_id,
    int product_id,
    std::string description,
    std::optional<std::string> image,
    std::optional<std::string> image_mime_type) {
  return false;
}

void AmeliaShellDelegate::OpenProfileManager() {}

version_info::Channel AmeliaShellDelegate::GetChannel() {
  return version_info::Channel::DEFAULT;
}

void AmeliaShellDelegate::ForceSkipWarningUserOnClose(
    const std::vector<raw_ptr<aura::Window, DanglingUntriaged>>& windows) {}

std::string AmeliaShellDelegate::GetVersionString() {
  return "0.1.0";
}

void AmeliaShellDelegate::OpenMultitaskingSettings() {}

}  // namespace ash::amelia
