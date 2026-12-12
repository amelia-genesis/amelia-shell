#include "ash/amelia_shell/amelia_settings_client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <utility>

#include "ash/amelia_shell/amelia_network_config.h"
#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"

namespace ash::amelia {
namespace {

base::FilePath GetSettingsDaemonSocketPath() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto cache = env->GetVar("XDG_CACHE_HOME"); cache && !cache->empty()) {
    return base::FilePath(*cache).Append("amelia-shell").Append("settings.sock");
  }
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    return home.Append(".cache").Append("amelia-shell").Append("settings.sock");
  }
  return base::FilePath("/tmp/amelia-settings.sock");
}

bool RunCommandTrimmed(const std::vector<std::string>& argv, std::string* out) {
  std::string raw;
  if (!base::GetAppOutput(argv, &raw)) {
    return false;
  }
  if (out) {
    *out = std::string(base::TrimWhitespaceASCII(raw, base::TRIM_ALL));
  }
  return true;
}

bool IsDeviceStateConnected(const std::string& state) {
  return state == "connected" || state.starts_with("connected ");
}

bool IsValidBluetoothMac(std::string_view mac) {
  if (mac.size() != 17) {
    return false;
  }
  for (size_t i = 0; i < 17; ++i) {
    if (i % 3 == 2) {
      if (mac[i] != ':') {
        return false;
      }
    } else if (!base::IsHexDigit(mac[i])) {
      return false;
    }
  }
  return true;
}

std::string ReadOsPrettyName() {
  std::string raw;
  if (!base::ReadFileToString(base::FilePath("/etc/os-release"), &raw)) {
    return "Amelia Linux";
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("PRETTY_NAME=")) {
      std::string_view val = line.substr(12);
      if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
        val = val.substr(1, val.size() - 2);
      }
      if (!val.empty()) {
        return std::string(val);
      }
    }
  }
  return "Amelia Linux";
}

std::string ReadCpuModel() {
  std::string raw;
  if (!base::ReadFileToString(base::FilePath("/proc/cpuinfo"), &raw)) {
    return "Unknown";
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("model name")) {
      size_t colon = line.find(':');
      if (colon != std::string_view::npos) {
        std::string_view val =
            base::TrimWhitespaceASCII(line.substr(colon + 1), base::TRIM_ALL);
        if (!val.empty()) {
          return std::string(val);
        }
      }
    }
  }
  return "Unknown";
}

std::string ReadMemoryTotal() {
  std::string raw;
  if (!base::ReadFileToString(base::FilePath("/proc/meminfo"), &raw)) {
    return "Unknown";
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("MemTotal:")) {
      std::string rest(
          base::TrimWhitespaceASCII(line.substr(9), base::TRIM_ALL));
      size_t sp = rest.find(' ');
      if (sp != std::string::npos) {
        rest = rest.substr(0, sp);
      }
      uint64_t kb = 0;
      if (base::StringToUint64(rest, &kb) && kb > 0) {
        double gib = static_cast<double>(kb) / (1024.0 * 1024.0);
        return base::StringPrintf("%.1f GiB", gib);
      }
    }
  }
  return "Unknown";
}

std::string ReadGpuModel() {
  std::string out;
  if (RunCommandTrimmed({"lspci"}, &out)) {
    for (std::string_view line :
         base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (line.find("VGA compatible controller:") != std::string_view::npos ||
          line.find("3D controller:") != std::string_view::npos ||
          line.find("Display controller:") != std::string_view::npos) {
        size_t pos = line.find("controller:");
        if (pos != std::string_view::npos) {
          std::string_view gpu = base::TrimWhitespaceASCII(
              line.substr(pos + 11), base::TRIM_ALL);
          if (!gpu.empty()) {
            return std::string(gpu);
          }
        }
      }
    }
  }
  return "Integrated / DRM";
}

struct StaticHostInfo {
  std::string os_pretty_name;
  std::string cpu_model;
  std::string memory_total;
  std::string gpu_model;
  std::string kernel_version;
  std::string architecture;
  std::string hostname;
};

const StaticHostInfo& GetStaticHostInfo() {
  static base::NoDestructor<StaticHostInfo> cached([] {
    StaticHostInfo info;
    info.os_pretty_name = ReadOsPrettyName();
    info.cpu_model = ReadCpuModel();
    info.memory_total = ReadMemoryTotal();
    info.gpu_model = ReadGpuModel();
    struct utsname uts{};
    if (uname(&uts) == 0) {
      info.kernel_version = std::string(uts.sysname) + " " + uts.release;
      info.architecture = uts.machine;
      info.hostname = uts.nodename;
    }
    return info;
  }());
  return *cached;
}

void PopulateIpDetails(const std::string& device,
                       std::string* ipv4_out,
                       std::string* gateway_out,
                       std::string* dns_out) {
  if (device.empty()) {
    return;
  }
  std::string out;
  if (!RunNmcli({"-t", "-f", "IP4.ADDRESS,IP4.GATEWAY,IP4.DNS", "dev", "show",
                 "--", device},
                &out, 5)) {
    return;
  }
  for (const std::string& line :
       base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                         base::SPLIT_WANT_NONEMPTY)) {
    size_t colon = line.find(':');
    if (colon == std::string::npos) {
      continue;
    }
    std::string key = line.substr(0, colon);
    std::string val = line.substr(colon + 1);
    if (key.starts_with("IP4.ADDRESS") && ipv4_out && ipv4_out->empty()) {
      *ipv4_out = val;
    } else if (key == "IP4.GATEWAY" && gateway_out && gateway_out->empty() &&
               val != "--") {
      *gateway_out = val;
    } else if (key.starts_with("IP4.DNS") && dns_out && dns_out->empty()) {
      *dns_out = val;
    }
  }
}

void ParseBluetoothDevices(const std::string& raw,
                           bool mark_connected,
                           bool mark_paired,
                           std::map<std::string, BluetoothDeviceInfo>* out) {
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (!line.starts_with("Device ")) {
      continue;
    }
    std::string_view rest = line.substr(7);
    size_t sp = rest.find(' ');
    if (sp == std::string_view::npos) {
      continue;
    }
    std::string mac(rest.substr(0, sp));
    if (!IsValidBluetoothMac(mac)) {
      continue;
    }
    std::string name(
        base::TrimWhitespaceASCII(rest.substr(sp + 1), base::TRIM_ALL));
    auto& entry = (*out)[mac];
    entry.mac = mac;
    if (!name.empty()) {
      entry.name = name;
    } else if (entry.name.empty()) {
      entry.name = mac;
    }
    if (mark_connected) {
      entry.connected = true;
    }
    if (mark_paired) {
      entry.paired = true;
    }
  }
}

}

SystemSnapshot::SystemSnapshot() = default;
SystemSnapshot::SystemSnapshot(const SystemSnapshot&) = default;
SystemSnapshot& SystemSnapshot::operator=(const SystemSnapshot&) = default;
SystemSnapshot::SystemSnapshot(SystemSnapshot&&) = default;
SystemSnapshot& SystemSnapshot::operator=(SystemSnapshot&&) = default;
SystemSnapshot::~SystemSnapshot() = default;

AmeliaSettingsClient::AmeliaSettingsClient() = default;
AmeliaSettingsClient::~AmeliaSettingsClient() = default;

bool AmeliaSettingsClient::IsDaemonAvailable() const {
  return base::PathExists(GetSettingsDaemonSocketPath());
}

std::optional<base::Value> AmeliaSettingsClient::RpcCall(
    const std::string& method,
    base::DictValue params) const {
  base::FilePath sock_path = GetSettingsDaemonSocketPath();
  if (!base::PathExists(sock_path) || sock_path.value().size() >= 107) {
    return std::nullopt;
  }
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return std::nullopt;
  }
  struct timeval tv{};
  tv.tv_sec = 1;
  tv.tv_usec = 0;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::strncpy(addr.sun_path, sock_path.value().c_str(),
               sizeof(addr.sun_path) - 1);
  if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) !=
      0) {
    close(fd);
    return std::nullopt;
  }

  base::DictValue req;
  req.Set("jsonrpc", "2.0");
  req.Set("id", 1);
  req.Set("method", method);
  req.Set("params", std::move(params));
  std::optional<std::string> payload = base::WriteJson(req);
  if (!payload) {
    close(fd);
    return std::nullopt;
  }
  payload->push_back('\n');
  size_t total_written = 0;
  while (total_written < payload->size()) {
    ssize_t written = HANDLE_EINTR(send(
        fd, payload->data() + total_written, payload->size() - total_written,
        MSG_NOSIGNAL));
    if (written <= 0) {
      close(fd);
      return std::nullopt;
    }
    total_written += static_cast<size_t>(written);
  }

  constexpr size_t kMaxResponseBytes = 4 * 1024 * 1024;
  std::string response;
  char buf[4096];
  while (true) {
    ssize_t n = HANDLE_EINTR(read(fd, buf, sizeof(buf)));
    if (n <= 0) {
      break;
    }
    if (response.size() + static_cast<size_t>(n) > kMaxResponseBytes) {
      close(fd);
      return std::nullopt;
    }
    response.append(buf, static_cast<size_t>(n));
    if (response.find('\n') != std::string::npos) {
      break;
    }
  }
  close(fd);

  size_t nl = response.find('\n');
  std::string_view json_slice =
      nl == std::string::npos ? std::string_view(response)
                              : std::string_view(response).substr(0, nl);
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(json_slice, base::JSON_PARSE_RFC);
  if (!parsed) {
    return std::nullopt;
  }
  if (base::Value* res = parsed->Find("result")) {
    return res->Clone();
  }
  return std::nullopt;
}

SystemSnapshot AmeliaSettingsClient::CollectSystemSnapshot(
    bool rescan_wifi) const {
  SystemSnapshot snap;
  snap.daemon_connected = IsDaemonAvailable();
  const StaticHostInfo& host = GetStaticHostInfo();
  snap.os_pretty_name = host.os_pretty_name;
  snap.cpu_model = host.cpu_model;
  snap.memory_total = host.memory_total;
  snap.gpu_model = host.gpu_model;
  snap.kernel_version = host.kernel_version;
  snap.architecture = host.architecture;
  snap.hostname = host.hostname;

  std::string out;
  if (RunNmcli({"radio", "wifi"}, &out, 5)) {
    std::string radio(base::TrimWhitespaceASCII(out, base::TRIM_ALL));
    snap.wifi_enabled = (base::ToLowerASCII(radio) == "enabled");
  }

  if (RunNmcli({"-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "dev", "status"},
               &out, 5)) {
    for (const std::string& line :
         base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      auto fields = SplitNmcliTerseLine(line);
      if (fields.size() < 4) {
        continue;
      }
      const std::string& dev = fields[0];
      const std::string& type = fields[1];
      const std::string& state = fields[2];
      const std::string& conn = fields[3];

      if (type == "wifi") {
        snap.has_wifi_device = true;
        if (snap.wifi_device.empty() || IsDeviceStateConnected(state)) {
          snap.wifi_device = dev;
        }
      } else if (type == "ethernet") {
        if (state == "unmanaged") {
          continue;
        }
        EthernetDeviceInfo eth;
        eth.device = dev;
        eth.state = state;
        eth.connection = conn;
        if (IsDeviceStateConnected(state)) {
          PopulateIpDetails(dev, &eth.ipv4, nullptr, nullptr);
        }
        snap.ethernet_devices.push_back(std::move(eth));
      }
    }
  }

  std::set<std::string> saved_set;
  if (RunNmcli({"-t", "-f", "NAME,TYPE", "con", "show"}, &out, 5)) {
    for (const std::string& line :
         base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      auto fields = SplitNmcliTerseLine(line);
      if (fields.size() >= 2 && fields[1] == "802-11-wireless" &&
          !fields[0].empty()) {
        if (saved_set.insert(fields[0]).second) {
          snap.saved_wifi_ssids.push_back(fields[0]);
        }
      }
    }
  }

  if (snap.has_wifi_device && snap.wifi_enabled) {
    if (RunNmcli({"-t", "-f", "ACTIVE,SSID,SIGNAL,SECURITY,DEVICE", "dev",
                  "wifi", "list", "--rescan", rescan_wifi ? "yes" : "no"},
                 &out, rescan_wifi ? 15 : 5)) {
      std::map<std::string, WifiNetworkInfo> by_ssid;
      for (const std::string& line :
           base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                             base::SPLIT_WANT_NONEMPTY)) {
        auto fields = SplitNmcliTerseLine(line);
        if (fields.size() < 5) {
          continue;
        }
        const std::string& ssid = fields[1];
        if (ssid.empty()) {
          continue;
        }
        WifiNetworkInfo info;
        info.active = (fields[0] == "yes");
        info.ssid = ssid;
        base::StringToInt(fields[2], &info.signal);
        info.signal = std::clamp(info.signal, 0, 100);
        info.security = (fields[3].empty() || fields[3] == "--") ? "Open"
                                                                  : fields[3];
        info.device = fields[4];
        info.saved = saved_set.count(ssid) > 0;

        auto it = by_ssid.find(ssid);
        if (it == by_ssid.end() || (info.active && !it->second.active) ||
            (info.active == it->second.active &&
             info.signal > it->second.signal)) {
          by_ssid[ssid] = std::move(info);
        }
      }

      for (auto& kv : by_ssid) {
        if (kv.second.active && snap.active_wifi.ssid.empty()) {
          snap.active_wifi.ssid = kv.second.ssid;
          snap.active_wifi.device = kv.second.device;
          snap.active_wifi.signal = kv.second.signal;
          snap.active_wifi.security = kv.second.security;
          PopulateIpDetails(kv.second.device, &snap.active_wifi.ipv4,
                            &snap.active_wifi.gateway, &snap.active_wifi.dns);
        }
        snap.wifi_networks.push_back(std::move(kv.second));
      }

      std::sort(snap.wifi_networks.begin(), snap.wifi_networks.end(),
                [](const WifiNetworkInfo& a, const WifiNetworkInfo& b) {
                  if (a.active != b.active) {
                    return a.active;
                  }
                  if (a.signal != b.signal) {
                    return a.signal > b.signal;
                  }
                  return a.ssid < b.ssid;
                });
    }
  }

  if (RunCommandTrimmed({"bluetoothctl", "show"}, &out) &&
      out.find("Controller ") != std::string::npos) {
    snap.has_bluetooth_adapter = true;
    snap.bluetooth_enabled = (out.find("Powered: yes") != std::string::npos);

    std::map<std::string, BluetoothDeviceInfo> bt_map;
    if (RunCommandTrimmed({"bluetoothctl", "devices"}, &out)) {
      ParseBluetoothDevices(out, false, false, &bt_map);
    }
    if (RunCommandTrimmed({"bluetoothctl", "devices", "Paired"}, &out)) {
      ParseBluetoothDevices(out, false, true, &bt_map);
    }
    if (RunCommandTrimmed({"bluetoothctl", "devices", "Connected"}, &out)) {
      ParseBluetoothDevices(out, true, true, &bt_map);
    }
    for (auto& kv : bt_map) {
      snap.bluetooth_devices.push_back(std::move(kv.second));
    }
    std::sort(snap.bluetooth_devices.begin(), snap.bluetooth_devices.end(),
              [](const BluetoothDeviceInfo& a, const BluetoothDeviceInfo& b) {
                if (a.connected != b.connected) {
                  return a.connected;
                }
                if (a.paired != b.paired) {
                  return a.paired;
                }
                return a.name < b.name;
              });
  }

  if (RunCommandTrimmed({"pactl", "get-sink-volume", "@DEFAULT_SINK@"}, &out)) {
    size_t pct = out.find('%');
    if (pct != std::string::npos) {
      size_t start = pct;
      while (start > 0 && base::IsAsciiDigit(out[start - 1])) {
        --start;
      }
      snap.audio_volume = out.substr(start, pct - start + 1);
    }
  }

  if (RunCommandTrimmed({"pactl", "get-source-mute", "@DEFAULT_SOURCE@"},
                        &out)) {
    snap.mic_muted = (out.find("yes") != std::string::npos);
  }

  if (RunCommandTrimmed({"systemctl", "is-active", "ufw"}, &out) &&
      out == "active") {
    snap.firewall_status = "Active (UFW)";
  } else if (RunCommandTrimmed({"systemctl", "is-active", "nftables"}, &out) &&
             out == "active") {
    snap.firewall_status = "Active (nftables)";
  } else if (RunCommandTrimmed({"systemctl", "is-active", "firewalld"}, &out) &&
             out == "active") {
    snap.firewall_status = "Active (firewalld)";
  } else {
    snap.firewall_status = "Inactive";
  }

  if (RunCommandTrimmed({"powerprofilesctl", "get"}, &out) && !out.empty()) {
    snap.power_profile = out;
  }

  if (RunCommandTrimmed(
          {"timedatectl", "show", "-p", "Timezone", "--value"}, &out) &&
      !out.empty()) {
    snap.timezone = out;
  }

  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto lang = env->GetVar("LANG"); lang && !lang->empty()) {
    snap.locale = *lang;
  }

  if (RunCommandTrimmed({"df", "-h", "/"}, &out)) {
    std::vector<std::string_view> lines = base::SplitStringPiece(
        out, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
    if (lines.size() >= 2) {
      snap.storage_summary = std::string(lines[1]);
    }
  }

  return snap;
}

bool AmeliaSettingsClient::SetWifiEnabled(bool enabled) const {
  SetDaemonSetting("network.wifi.enabled", base::Value(enabled));
  return RunNmcli({"radio", "wifi", enabled ? "on" : "off"}, nullptr, 10);
}

bool AmeliaSettingsClient::ConnectSavedOrOpenWifi(const std::string& ssid,
                                                  bool is_saved) const {
  return ConnectWifiBlocking(ssid, std::string(), is_saved, nullptr);
}

bool AmeliaSettingsClient::DisconnectWifi(const std::string& device,
                                          const std::string& ssid) const {
  return DisconnectWifiBlocking(device, ssid);
}

bool AmeliaSettingsClient::ForgetWifi(const std::string& ssid) const {
  return ForgetWifiBlocking(ssid);
}

bool AmeliaSettingsClient::SetBluetoothEnabled(bool enabled) const {
  SetDaemonSetting("bluetooth.enabled", base::Value(enabled));
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "5", "power", enabled ? "on" : "off"},
      &out);
}

bool AmeliaSettingsClient::ScanBluetooth() const {
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "4", "scan", "on"}, &out);
}

bool AmeliaSettingsClient::ConnectBluetooth(const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "connect", mac}, &out);
}

bool AmeliaSettingsClient::DisconnectBluetooth(const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "disconnect", mac}, &out);
}

bool AmeliaSettingsClient::PairAndConnectBluetooth(
    const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  if (!RunCommandTrimmed(
          {"bluetoothctl", "--timeout", "15", "pair", mac}, &out)) {
    return false;
  }
  RunCommandTrimmed({"bluetoothctl", "--timeout", "10", "trust", mac}, &out);
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "connect", mac}, &out);
}

bool AmeliaSettingsClient::RemoveBluetooth(const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "remove", mac}, &out);
}

bool AmeliaSettingsClient::SetMicMuted(bool muted) const {
  std::string out;
  return RunCommandTrimmed(
      {"pactl", "set-source-mute", "@DEFAULT_SOURCE@", muted ? "1" : "0"},
      &out);
}

bool AmeliaSettingsClient::SetPowerProfile(const std::string& profile) const {
  SetDaemonSetting("power.profile", base::Value(profile));
  std::string out;
  return RunCommandTrimmed({"powerprofilesctl", "set", profile}, &out);
}

bool AmeliaSettingsClient::AdjustAudioVolume(const std::string& delta) const {
  std::string out;
  return RunCommandTrimmed(
      {"pactl", "set-sink-volume", "@DEFAULT_SINK@", delta}, &out);
}

bool AmeliaSettingsClient::ToggleAudioMute() const {
  std::string out;
  return RunCommandTrimmed(
      {"pactl", "set-sink-mute", "@DEFAULT_SINK@", "toggle"}, &out);
}

bool AmeliaSettingsClient::SetDaemonSetting(const std::string& key,
                                            base::Value value) const {
  if (!IsDaemonAvailable()) {
    return false;
  }
  base::DictValue params;
  params.Set("key", key);
  params.Set("value", std::move(value));
  return RpcCall("setting.set", std::move(params)).has_value();
}

}
