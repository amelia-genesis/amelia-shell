#ifndef ASH_AMELIA_SHELL_AMELIA_WIFI_DIALOG_H_
#define ASH_AMELIA_SHELL_AMELIA_WIFI_DIALOG_H_

#include <string>

#include "base/functional/callback.h"

namespace ash::amelia {

void ShowAmeliaWifiPasswordDialog(
    const std::string& ssid,
    base::OnceCallback<void(bool connected)> on_done = {});

}

#endif
