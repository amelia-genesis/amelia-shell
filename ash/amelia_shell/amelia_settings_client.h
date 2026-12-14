#ifndef ASH_AMELIA_SHELL_AMELIA_SETTINGS_CLIENT_H_
#define ASH_AMELIA_SHELL_AMELIA_SETTINGS_CLIENT_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ash/amelia_shell/amelia_settings_parsers.h"
#include "base/values.h"
#include "third_party/skia/include/core/SkBitmap.h"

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

struct StartupAppInfo {
  std::string filename;
  std::string name;
  std::string comment;
  bool enabled = true;
  bool is_system = false;
};

struct BatterySnapshotInfo {
  bool present = false;
  int capacity_percent = 0;
  std::string status;
  int health_percent = 0;
};

struct DefaultAppCandidate {
  std::string desktop_id;
  std::string name;
};

struct DefaultAppSlotInfo {
  DefaultAppSlotInfo();
  DefaultAppSlotInfo(const DefaultAppSlotInfo&);
  DefaultAppSlotInfo& operator=(const DefaultAppSlotInfo&);
  DefaultAppSlotInfo(DefaultAppSlotInfo&&);
  DefaultAppSlotInfo& operator=(DefaultAppSlotInfo&&);
  ~DefaultAppSlotInfo();

  std::string mime_type;
  std::string label;
  std::string current_desktop_id;
  std::vector<DefaultAppCandidate> candidates;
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
  int audio_volume_percent = 50;
  bool audio_muted = false;
  bool mic_muted = false;
  std::vector<AudioNodeInfo> audio_sinks;
  std::vector<AudioNodeInfo> audio_sources;

  std::string firewall_status = "Inactive";
  std::string firewall_engine;
  bool firewall_active = false;
  bool location_enabled = false;
  bool remember_recent_files = true;
  bool auto_delete_trash = false;
  bool auto_delete_temp = false;
  int old_files_age_days = 30;
  uint64_t trash_bytes = 0;
  uint64_t cache_thumbnails_bytes = 0;

  std::string power_profile = "balanced";
  BatterySnapshotInfo battery;

  std::string timezone = "UTC";
  bool ntp_enabled = true;
  std::string locale = "en_US.UTF-8";
  std::string keyboard_layout = "us";
  std::vector<std::string> available_timezones;
  std::vector<std::string> available_locales;
  std::vector<std::string> available_keymaps;

  std::string user_username;
  std::string user_full_name;
  std::string user_account_type = "Standard";
  int user_uid = 1000;
  std::string user_shell;
  std::string user_home;

  std::string storage_summary = "Unavailable";
  std::vector<StorageVolumeInfo> storage_volumes;
  std::vector<StartupAppInfo> startup_apps;
  std::vector<DefaultAppSlotInfo> default_apps;

  std::string os_pretty_name = "Linux";
  std::string os_name = "Linux";
  std::string os_id = "linux";
  std::string os_version_id;
  std::string os_home_url;
  std::string os_home_domain;
  std::string os_type = "64-bit";
  std::string distro_logo_path;
  SkBitmap distro_logo_bitmap;
  std::string hardware_model = "Unknown";
  std::string disk_capacity = "Unknown";
  std::string kernel_version = "Linux";
  std::string architecture = "x86_64";
  std::string windowing_system = "Wayland (Exo)";
  std::string cpu_model = "Unknown";
  std::string memory_total = "Unknown";
  std::string gpu_model = "Unknown";
  std::string hostname = "localhost";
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
  bool SetAudioVolumePercent(int percent) const;
  bool ToggleAudioMute() const;
  bool SetDefaultAudioSink(const std::string& id) const;
  bool SetDefaultAudioSource(const std::string& id) const;

  bool SetHostname(const std::string& hostname) const;
  bool SetFirewallEnabled(bool enabled, const std::string& engine) const;
  bool SetLocationEnabled(bool enabled) const;
  bool SetRememberRecentFiles(bool enabled) const;
  bool SetRemoveOldTrash(bool enabled) const;
  bool SetRemoveOldTemp(bool enabled) const;
  bool SetOldFilesAgeDays(int days) const;
  bool EmptyTrash() const;
  bool ClearThumbnailCache() const;

  bool SetNtpEnabled(bool enabled) const;
  bool SetTimezone(const std::string& timezone) const;
  bool SetLocale(const std::string& locale) const;
  bool SetKeyboardLayout(const std::string& layout) const;
  bool SetStartupAppEnabled(const std::string& filename, bool enabled) const;
  bool SetDefaultAppForMime(const std::string& mime_type,
                            const std::string& desktop_id) const;

  bool SetDaemonSetting(const std::string& key, base::Value value) const;
};

}

#endif
