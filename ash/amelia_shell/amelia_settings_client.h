#ifndef ASH_AMELIA_SHELL_AMELIA_SETTINGS_CLIENT_H_
#define ASH_AMELIA_SHELL_AMELIA_SETTINGS_CLIENT_H_

#include <optional>
#include <string>
#include <vector>

#include "base/values.h"

namespace ash::amelia {

struct WifiNetworkInfo {
  std::string ssid;
  std::string security;
  std::string device;
  int signal = 0;
  bool active = false;
  bool saved = false;
};

struct ActiveWifiDetails {
  std::string ssid;
  std::string device;
  std::string security;
  std::string ipv4;
  std::string gateway;
  std::string dns;
  int signal = 0;
};

struct EthernetDeviceInfo {
  std::string device;
  std::string state;
  std::string connection;
  std::string ipv4;
};

struct BluetoothDeviceInfo {
  std::string mac;
  std::string name;
  bool connected = false;
  bool paired = false;
};

struct SystemSnapshot {
  bool has_wifi_device = false;
  bool wifi_enabled = false;
  std::string wifi_device;
  ActiveWifiDetails active_wifi;
  std::vector<WifiNetworkInfo> wifi_networks;
  std::vector<std::string> saved_wifi_ssids;
  std::vector<EthernetDeviceInfo> ethernet_devices;

  bool has_bluetooth_adapter = false;
  bool bluetooth_enabled = false;
  std::vector<BluetoothDeviceInfo> bluetooth_devices;

  std::string audio_volume = "Unknown";
  bool mic_muted = false;
  std::string firewall_status = "Unavailable";
  std::string power_profile = "balanced";
  std::string timezone = "UTC";
  std::string locale = "en_US.UTF-8";
  std::string storage_summary = "Unavailable";
  std::string os_pretty_name = "Amelia Linux";
  std::string kernel_version = "Linux";
  std::string architecture = "x86_64";
  std::string cpu_model = "Unknown";
  std::string memory_total = "Unknown";
  std::string gpu_model = "Unknown";
  std::string hostname = "amelia";
  bool daemon_connected = false;

  SystemSnapshot();
  SystemSnapshot(const SystemSnapshot&);
  SystemSnapshot& operator=(const SystemSnapshot&);
  SystemSnapshot(SystemSnapshot&&);
  SystemSnapshot& operator=(SystemSnapshot&&);
  ~SystemSnapshot();
};

class AmeliaSettingsClient {
 public:
  AmeliaSettingsClient();
  ~AmeliaSettingsClient();

  bool IsDaemonAvailable() const;
  std::optional<base::Value> RpcCall(const std::string& method,
                                     base::DictValue params) const;

  SystemSnapshot CollectSystemSnapshot(bool rescan_wifi = false) const;

  bool SetWifiEnabled(bool enabled) const;
  bool ConnectSavedOrOpenWifi(const std::string& ssid, bool is_saved) const;
  bool DisconnectWifi(const std::string& device, const std::string& ssid) const;
  bool ForgetWifi(const std::string& ssid) const;

  bool SetBluetoothEnabled(bool enabled) const;
  bool ScanBluetooth() const;
  bool ConnectBluetooth(const std::string& mac) const;
  bool DisconnectBluetooth(const std::string& mac) const;
  bool PairAndConnectBluetooth(const std::string& mac) const;
  bool RemoveBluetooth(const std::string& mac) const;

  bool SetMicMuted(bool muted) const;
  bool SetPowerProfile(const std::string& profile) const;
  bool AdjustAudioVolume(const std::string& delta) const;
  bool ToggleAudioMute() const;
  bool SetDaemonSetting(const std::string& key, base::Value value) const;
};

}

#endif
