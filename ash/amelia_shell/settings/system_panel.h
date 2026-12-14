#ifndef ASH_AMELIA_SHELL_SETTINGS_SYSTEM_PANEL_H_
#define ASH_AMELIA_SHELL_SETTINGS_SYSTEM_PANEL_H_

#include "ash/amelia_shell/amelia_settings_client.h"
#include "ash/amelia_shell/settings/settings_ui_helpers.h"
#include "ui/views/view.h"

namespace ash::amelia {

void BuildLanguagesKeyboardPanel(views::View* content_box,
                                 const SystemSnapshot& snapshot,
                                 SettingsHostDelegate* host);

void BuildAccountSettingsPanel(views::View* content_box,
                               const SystemSnapshot& snapshot,
                               SettingsHostDelegate* host);

}

#endif
