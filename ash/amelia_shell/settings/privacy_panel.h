#ifndef ASH_AMELIA_SHELL_SETTINGS_PRIVACY_PANEL_H_
#define ASH_AMELIA_SHELL_SETTINGS_PRIVACY_PANEL_H_

#include "ash/amelia_shell/amelia_settings_client.h"
#include "ash/amelia_shell/settings/settings_ui_helpers.h"
#include "ui/views/view.h"

namespace ash::amelia {

void BuildPrivacySettingsPanel(views::View* content_box,
                               const SystemSnapshot& snapshot,
                               SettingsHostDelegate* host);

}

#endif
