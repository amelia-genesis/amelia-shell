// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_THEME_SYNC_H_
#define ASH_AMELIA_SHELL_AMELIA_THEME_SYNC_H_

#include <array>
#include <cstdint>
#include <string>

#include "ash/public/cpp/style/color_mode_observer.h"
#include "ash/style/color_palette_controller.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/color/color_provider_source_observer.h"

namespace ash {
class DarkLightModeControllerImpl;
}

namespace ash::amelia {

struct ThemeTokensPayload {
  uint64_t generation = 0;
  int64_t updated_at_ms = 0;
  bool dark = false;
  std::string ui_font;
  int ui_font_size = 12;
  std::string mono_font;
  int mono_font_size = 10;
  std::string icon_theme;
  SkColor primary = SK_ColorTRANSPARENT;
  SkColor on_primary = SK_ColorTRANSPARENT;
  SkColor primary_container = SK_ColorTRANSPARENT;
  SkColor on_primary_container = SK_ColorTRANSPARENT;
  SkColor secondary_container = SK_ColorTRANSPARENT;
  SkColor app_base = SK_ColorTRANSPARENT;
  SkColor app_base_shaded = SK_ColorTRANSPARENT;
  SkColor base_elevated = SK_ColorTRANSPARENT;
  SkColor system_base_elevated_opaque = SK_ColorTRANSPARENT;
  SkColor system_on_base = SK_ColorTRANSPARENT;
  SkColor header = SK_ColorTRANSPARENT;
  SkColor header_unfocused = SK_ColorTRANSPARENT;
  SkColor on_surface = SK_ColorTRANSPARENT;
  SkColor on_surface_variant = SK_ColorTRANSPARENT;
  SkColor outline = SK_ColorTRANSPARENT;
  SkColor separator = SK_ColorTRANSPARENT;
  SkColor hover_on_subtle = SK_ColorTRANSPARENT;
  SkColor error = SK_ColorTRANSPARENT;
  SkColor on_error = SK_ColorTRANSPARENT;
  SkColor positive = SK_ColorTRANSPARENT;
  SkColor warning = SK_ColorTRANSPARENT;
  std::array<SkColor, 16> ansi_palette{};
};

std::array<SkColor, 16> DeriveAnsiPalette(bool dark_mode,
                                          SkColor app_base,
                                          SkColor on_surface,
                                          SkColor primary,
                                          SkColor error,
                                          SkColor positive,
                                          SkColor warning);

std::string SerializeThemeTokensJson(const ThemeTokensPayload& payload);

bool WriteThemeTokensFile(const base::FilePath& path,
                          const ThemeTokensPayload& payload);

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
  uint64_t generation_ = 0;
  bool sync_scheduled_ = false;
  base::WeakPtrFactory<AmeliaThemeSync> weak_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_THEME_SYNC_H_
