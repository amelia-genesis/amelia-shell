#ifndef ASH_AMELIA_SHELL_AMELIA_SETTINGS_CLIENT_H_
#define ASH_AMELIA_SHELL_AMELIA_SETTINGS_CLIENT_H_

#include <optional>
#include <string>
#include <vector>

#include "base/values.h"

namespace ash::amelia {

struct SystemSnapshot {
  bool wifi_enabled = true;
  std::vector<std::string> active_connections;
  bool bluetooth_enabled = false;
  std::vector<std::string> bluetooth_devices;
  std::string audio_volume = "Unknown";
  std::string power_profile = "balanced";
  std::string timezone = "UTC";
  std::string locale = "en_US.UTF-8";
  std::string storage_summary = "Unavailable";
  std::string os_pretty_name = "Amelia Linux";
  std::string kernel_version = "Linux";
  std::string hostname = "amelia";
  bool daemon_connected = false;
};

class AmeliaSettingsClient {
 public:
  AmeliaSettingsClient();
  ~AmeliaSettingsClient();

  bool IsDaemonAvailable() const;
  std::optional<base::Value> RpcCall(const std::string& method,
                                     base::DictValue params) const;

  SystemSnapshot CollectSystemSnapshot() const;

  bool SetWifiEnabled(bool enabled) const;
  bool SetBluetoothEnabled(bool enabled) const;
  bool SetPowerProfile(const std::string& profile) const;
  bool AdjustAudioVolume(const std::string& delta) const;
  bool ToggleAudioMute() const;
  bool SetDaemonSetting(const std::string& key, base::Value value) const;
};

}

#endif
