// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_WALLPAPER_MANAGER_H_
#define ASH_AMELIA_SHELL_AMELIA_WALLPAPER_MANAGER_H_

#include <memory>
#include <string>

#include "ash/public/cpp/wallpaper/wallpaper_types.h"
#include "base/files/file_path.h"
#include "base/files/file_path_watcher.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "components/account_id/account_id.h"
#include "ui/gfx/image/image_skia.h"

namespace ash {
class WallpaperControllerImpl;
}

namespace ash::amelia {

// Loads, decodes (in-process), applies, and live-watches desktop wallpapers for
// standalone amelia-shell via Ash's native WallpaperControllerImpl.
class AmeliaWallpaperManager final {
 public:
  AmeliaWallpaperManager();
  AmeliaWallpaperManager(const AmeliaWallpaperManager&) = delete;
  AmeliaWallpaperManager& operator=(const AmeliaWallpaperManager&) = delete;
  ~AmeliaWallpaperManager();

  void Initialize(ash::WallpaperControllerImpl* controller,
                  const AccountId& account_id,
                  const base::FilePath& config_dir);
  void Shutdown();

  // Re-reads wallpaper.conf (or system defaults) and applies the wallpaper.
  void ReloadFromConfig();

  // Launches the standalone GTK4/Libadwaita wallpaper picker (or zenity).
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
  std::unique_ptr<base::FilePathWatcher> watcher_;
  base::WeakPtrFactory<AmeliaWallpaperManager> weak_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_WALLPAPER_MANAGER_H_
