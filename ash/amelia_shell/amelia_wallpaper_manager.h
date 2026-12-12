// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_WALLPAPER_MANAGER_H_
#define ASH_AMELIA_SHELL_AMELIA_WALLPAPER_MANAGER_H_

#include <memory>
#include <string>

#include "ash/public/cpp/wallpaper/wallpaper_controller_observer.h"
#include "ash/public/cpp/wallpaper/wallpaper_types.h"
#include "base/files/file_path.h"
#include "base/files/file_path_watcher.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "components/account_id/account_id.h"
#include "ui/gfx/image/image_skia.h"

namespace ash {
class WallpaperControllerImpl;
}

namespace ash::amelia {

class AmeliaWallpaperManager final : public ash::WallpaperControllerObserver {
 public:
  AmeliaWallpaperManager();
  AmeliaWallpaperManager(const AmeliaWallpaperManager&) = delete;
  AmeliaWallpaperManager& operator=(const AmeliaWallpaperManager&) = delete;
  ~AmeliaWallpaperManager() override;

  void Initialize(ash::WallpaperControllerImpl* controller,
                  const AccountId& account_id,
                  const base::FilePath& config_dir);
  void Shutdown();

  void ReloadFromConfig();
  void ForceReloadFromConfig();
  void OnWallpaperChanged() override;

  void SetOpenPickerCallback(base::RepeatingClosure callback);
  void OpenWallpaperPicker();

  static gfx::ImageSkia CreateFallbackWallpaperImage();

 private:
  void OnConfigDirChanged(const base::FilePath& path, bool error);
  bool ApplyWallpaperFile(const base::FilePath& image_path,
                          ash::WallpaperLayout layout);
  base::FilePath FindDefaultSystemWallpaper() const;

  raw_ptr<ash::WallpaperControllerImpl> controller_ = nullptr;
  AccountId account_id_;
  base::FilePath config_dir_;
  base::FilePath config_file_;
  base::FilePath last_applied_path_;
  ash::WallpaperLayout last_applied_layout_ =
      ash::WALLPAPER_LAYOUT_CENTER_CROPPED;
  bool applying_wallpaper_ = false;
  bool fallback_applied_ = false;
  int reapply_attempts_ = 0;
  std::unique_ptr<base::FilePathWatcher> watcher_;
  base::RepeatingClosure open_picker_callback_;
  base::WeakPtrFactory<AmeliaWallpaperManager> weak_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_WALLPAPER_MANAGER_H_
