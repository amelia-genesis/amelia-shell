#ifndef ASH_AMELIA_SHELL_SETTINGS_DEVICE_APPS_PANELS_H_
#define ASH_AMELIA_SHELL_SETTINGS_DEVICE_APPS_PANELS_H_

#include "ash/amelia_shell/amelia_settings_client.h"
#include "ash/amelia_shell/settings/settings_ui_helpers.h"
#include "ui/views/view.h"

namespace ash::amelia {

void BuildDisplaySettingsPanel(views::View* content_box,
                               const SystemSnapshot& snapshot,
                               SettingsHostDelegate* host);

void BuildSoundPeripheralsPanel(views::View* content_box,
                                const SystemSnapshot& snapshot,
                                SettingsHostDelegate* host);

void BuildPowerSettingsPanel(views::View* content_box,
                             const SystemSnapshot& snapshot,
                             SettingsHostDelegate* host);

void BuildAppsSettingsPanel(views::View* content_box,
                            const SystemSnapshot& snapshot,
                            SettingsHostDelegate* host);

}

#endif
