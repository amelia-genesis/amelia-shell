#ifndef ASH_AMELIA_SHELL_AMELIA_SETTINGS_WINDOW_H_
#define ASH_AMELIA_SHELL_AMELIA_SETTINGS_WINDOW_H_

#include <string>

#include "ash/amelia_shell/amelia_personalization_window.h"

namespace ash::amelia {

void ShowAmeliaSettingsWindow(const PersonalizationCallbacks& callbacks,
                              const std::string& section_id = "",
                              const std::string& subpage_id = "");

}

#endif
