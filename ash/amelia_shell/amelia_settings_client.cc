#include "ash/amelia_shell/amelia_settings_client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cstring>
#include <utility>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"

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

}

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
  ssize_t written = write(fd, payload->data(), payload->size());
  if (written <= 0) {
    close(fd);
    return std::nullopt;
  }

  std::string response;
  char buf[4096];
  while (true) {
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    response.append(buf, static_cast<size_t>(n));
    if (response.find('\n') != std::string::npos) {
      break;
    }
  }
  close(fd);

  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(response, base::JSON_PARSE_RFC);
  if (!parsed) {
    return std::nullopt;
  }
  if (base::Value* res = parsed->Find("result")) {
    return res->Clone();
  }
  return std::nullopt;
}

SystemSnapshot AmeliaSettingsClient::CollectSystemSnapshot() const {
  SystemSnapshot snap;
  snap.daemon_connected = IsDaemonAvailable();
  snap.os_pretty_name = ReadOsPrettyName();

  struct utsname uts{};
  if (uname(&uts) == 0) {
    snap.kernel_version = std::string(uts.sysname) + " " + uts.release;
    snap.hostname = uts.nodename;
  }

  std::string out;
  if (RunCommandTrimmed({"nmcli", "radio", "wifi"}, &out)) {
    snap.wifi_enabled = (base::ToLowerASCII(out) == "enabled");
  }
  if (RunCommandTrimmed(
          {"nmcli", "-t", "-f", "NAME,TYPE,DEVICE", "connection", "show",
           "--active"},
          &out)) {
    for (std::string_view line :
         base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      snap.active_connections.emplace_back(line);
    }
  }

  if (RunCommandTrimmed({"bluetoothctl", "show"}, &out)) {
    snap.bluetooth_enabled = (out.find("Powered: yes") != std::string::npos);
  }
  if (RunCommandTrimmed({"bluetoothctl", "devices"}, &out)) {
    for (std::string_view line :
         base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      snap.bluetooth_devices.emplace_back(line);
    }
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
  std::string out;
  return RunCommandTrimmed(
      {"nmcli", "radio", "wifi", enabled ? "on" : "off"}, &out);
}

bool AmeliaSettingsClient::SetBluetoothEnabled(bool enabled) const {
  SetDaemonSetting("bluetooth.enabled", base::Value(enabled));
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "power", enabled ? "on" : "off"}, &out);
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
