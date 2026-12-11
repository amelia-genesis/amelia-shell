// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_THEME_SYNC_H_
#define ASH_AMELIA_SHELL_AMELIA_THEME_SYNC_H_

#include "ash/public/cpp/style/color_mode_observer.h"
#include "ash/style/color_palette_controller.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "ui/color/color_provider_source_observer.h"

namespace ash {
class DarkLightModeControllerImpl;
}

namespace ash::amelia {

// Exports Ash's live Material Design 3 (Material You) color tokens and
// Dark/Light mode state to GTK4/Libadwaita, GTK3, foot terminal, and gsettings.
class AmeliaThemeSync final : public ui::ColorProviderSourceObserver,
                              public ash::ColorPaletteController::Observer,
                              public ash::ColorModeObserver {
 public:
  AmeliaThemeSync();
  AmeliaThemeSync(const AmeliaThemeSync&) = delete;
  AmeliaThemeSync& operator=(const AmeliaThemeSync&) = delete;
  ~AmeliaThemeSync() override;

  void Initialize();
  void Shutdown();
  void ForceSync();

  // ui::ColorProviderSourceObserver:
  void OnColorProviderChanged() override;

  // ash::ColorPaletteController::Observer:
  void OnColorPaletteChanging(const ash::ColorPaletteSeed& seed) override;

  // ash::ColorModeObserver:
  void OnColorModeChanged(bool dark_mode_enabled) override;

 private:
  void ScheduleSync();
  void SyncNow();

  raw_ptr<ash::ColorPaletteController> palette_controller_ = nullptr;
  raw_ptr<ash::DarkLightModeControllerImpl> dark_light_controller_ = nullptr;
  bool sync_scheduled_ = false;
  base::WeakPtrFactory<AmeliaThemeSync> weak_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_THEME_SYNC_H_
