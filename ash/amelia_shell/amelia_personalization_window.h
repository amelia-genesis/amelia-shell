#ifndef ASH_AMELIA_SHELL_AMELIA_PERSONALIZATION_WINDOW_H_
#define ASH_AMELIA_SHELL_AMELIA_PERSONALIZATION_WINDOW_H_

#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "components/account_id/account_id.h"

namespace views {
class View;
}

namespace ash::amelia {

struct PersonalizationCallbacks {
  PersonalizationCallbacks();
  PersonalizationCallbacks(const PersonalizationCallbacks&);
  PersonalizationCallbacks& operator=(const PersonalizationCallbacks&);
  ~PersonalizationCallbacks();

  AccountId account_id;
  base::RepeatingClosure on_wallpaper_changed;
  base::RepeatingClosure on_icons_changed;
  base::RepeatingClosure on_theme_or_font_changed;
};

std::unique_ptr<views::View> CreateAmeliaPersonalizationPanel(
    const PersonalizationCallbacks& callbacks);

void ShowAmeliaPersonalizationWindow(const PersonalizationCallbacks& callbacks);

void ShowAmeliaStoreWindow(const std::string& initial_app_id = "");

}

#endif
