#ifndef ASH_AMELIA_SHELL_AMELIA_SHELF_CONTROLLER_H_
#define ASH_AMELIA_SHELL_AMELIA_SHELF_CONTROLLER_H_

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ash/public/cpp/shelf_model.h"
#include "ash/public/cpp/shelf_model_observer.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "ui/aura/env.h"
#include "ui/aura/env_observer.h"
#include "ui/aura/window.h"
#include "ui/aura/window_observer.h"
#include "ui/wm/public/activation_change_observer.h"
#include "ui/wm/public/activation_client.h"

namespace ash::amelia {

class AmeliaAppListClient;

class AmeliaShelfController final : public ash::ShelfModel::ShelfItemFactory,
                                    public ash::ShelfModelObserver,
                                    public aura::EnvObserver,
                                    public aura::WindowObserver,
                                    public wm::ActivationChangeObserver {
 public:
  AmeliaShelfController();
  AmeliaShelfController(const AmeliaShelfController&) = delete;
  AmeliaShelfController& operator=(const AmeliaShelfController&) = delete;
  ~AmeliaShelfController() override;

  void Initialize(AmeliaAppListClient* app_list_client,
                  const base::FilePath& config_dir);
  void Shutdown();
  void RefreshIcons();

  bool ActivateOrToggleApp(const std::string& app_id, bool restore_only);
  void CloseAppWindows(const std::string& app_id);
  bool HasRunningWindows(const std::string& app_id) const;

  std::unique_ptr<ash::ShelfItem> CreateShelfItemForApp(
      const ash::ShelfID& app_id,
      ash::ShelfItemStatus status,
      ash::ShelfItemType shelf_item_type,
      const std::u16string& title) override;
  std::unique_ptr<ash::ShelfItemDelegate> CreateShelfItemDelegateForAppId(
      const std::string& app_id) override;

  void ShelfItemAdded(int index) override;
  void ShelfItemRemoved(int index, const ash::ShelfItem& old_item) override;
  void ShelfItemMoved(int start_index, int target_index) override;
  void ShelfItemChanged(int index, const ash::ShelfItem& old_item) override;

  void OnWindowInitialized(aura::Window* window) override;

  void OnWindowParentChanged(aura::Window* window,
                             aura::Window* parent) override;
  void OnWindowPropertyChanged(aura::Window* window,
                               const void* key,
                               intptr_t old) override;
  void OnWindowTitleChanged(aura::Window* window) override;
  void OnWindowDestroying(aura::Window* window) override;

  void OnWindowActivated(wm::ActivationChangeObserver::ActivationReason reason,
                         aura::Window* gained_active,
                         aura::Window* lost_active) override;

 private:
  void LoadOrPopulateDefaultPins();
  void SavePins() const;
  bool PinDesktopApp(const std::string& desktop_id);
  void TrackExistingWindows();
  void TrackOrUpdateWindow(aura::Window* window);
  void UntrackWindow(aura::Window* window);
  std::string ResolveShelfAppId(aura::Window* window) const;
  void SyncShelfStatusForApp(const std::string& app_id,
                             const std::u16string& fallback_title);

  raw_ptr<AmeliaAppListClient> app_list_client_ = nullptr;
  raw_ptr<ash::ShelfModel> shelf_model_ = nullptr;
  raw_ptr<wm::ActivationClient> activation_client_ = nullptr;
  base::FilePath pins_file_;
  bool loading_pins_ = false;
  bool updating_model_ = false;
  bool syncing_window_property_ = false;
  std::unordered_map<aura::Window*, std::string> window_to_app_id_;
  std::unordered_map<std::string, std::vector<raw_ptr<aura::Window>>>
      app_id_to_windows_;
  base::ScopedObservation<aura::Env, aura::EnvObserver> env_observation_{this};
  base::ScopedMultiSourceObservation<aura::Window, aura::WindowObserver>
      window_observations_{this};
};

}

#endif
