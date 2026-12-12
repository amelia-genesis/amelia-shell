#include "ash/amelia_shell/amelia_network_config.h"

#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "net/base/ip_address.h"

namespace ash::amelia {

struct NetworkSnapshot {
  struct WifiAp {
    std::string ssid;
    std::string bssid;
    std::string security;
    std::string device;
    int signal = 0;
    int frequency = 0;
    bool active = false;
    bool saved = false;
  };

  struct EthDev {
    std::string device;
    std::string state;
    std::string connection;
    std::string ipv4;
    std::string mac;
  };

  bool has_wifi_device = false;
  bool wifi_enabled = false;
  std::string wifi_device;
  std::string wifi_ipv4;
  std::string wifi_mac;
  std::vector<WifiAp> wifi_aps;
  std::vector<EthDev> eth_devs;
  std::string signature;
};

namespace {

namespace mojom = ::chromeos::network_config::mojom;

AmeliaCrosNetworkConfig* g_network_config_instance = nullptr;

bool HasNmcliError(const std::string& output) {
  return output.find("Error:") != std::string::npos ||
         output.find("error:") != std::string::npos;
}

bool WriteAllFd(int fd, const std::string& data) {
  size_t off = 0;
  while (off < data.size()) {
    ssize_t n = HANDLE_EINTR(write(fd, data.data() + off, data.size() - off));
    if (n <= 0) {
      return false;
    }
    off += static_cast<size_t>(n);
  }
  return true;
}

std::string CreatePasswdTempFile(const std::string& password) {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  base::FilePath dir("/tmp");
  if (auto runtime_dir = env->GetVar("XDG_RUNTIME_DIR");
      runtime_dir && !runtime_dir->empty()) {
    base::FilePath candidate(*runtime_dir);
    if (base::DirectoryExists(candidate)) {
      dir = candidate;
    }
  }
  std::string tmpl = dir.Append("amelia-nm-psk-XXXXXX").value();
  std::vector<char> buf(tmpl.begin(), tmpl.end());
  buf.push_back('\0');
  int fd = mkstemp(buf.data());
  if (fd < 0) {
    return {};
  }
  base::ScopedFD scoped_fd(fd);
  if (fchmod(fd, 0600) != 0) {
    unlink(buf.data());
    return {};
  }
  std::string content = "802-11-wireless-security.psk:" + password + "\n";
  if (!WriteAllFd(fd, content)) {
    unlink(buf.data());
    return {};
  }
  return std::string(buf.data());
}

bool IsDeviceStateConnected(const std::string& state) {
  return state == "connected" || state.starts_with("connected ");
}

std::string StripCidr(const std::string& addr) {
  size_t slash = addr.find('/');
  return slash == std::string::npos ? addr : addr.substr(0, slash);
}

void QueryDeviceIpAndMac(const std::string& device,
                         std::string* ipv4_out,
                         std::string* mac_out) {
  if (device.empty()) {
    return;
  }
  std::string out;
  if (!RunNmcli({"-t", "-f", "IP4.ADDRESS,GENERAL.HWADDR", "dev", "show", "--",
                 device},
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
    if (key.starts_with("IP4.ADDRESS") && ipv4_out->empty()) {
      *ipv4_out = StripCidr(val);
    } else if (key == "GENERAL.HWADDR" && mac_out->empty()) {
      std::string unescaped;
      for (size_t i = 0; i < val.size(); ++i) {
        if (val[i] == '\\' && i + 1 < val.size()) {
          ++i;
        }
        unescaped.push_back(val[i]);
      }
      *mac_out = unescaped;
    }
  }
}

mojom::SecurityType ParseSecurityType(const std::string& sec) {
  std::string upper = base::ToUpperASCII(sec);
  if (upper.empty() || upper == "--") {
    return mojom::SecurityType::kNone;
  }
  if (upper.find("802.1X") != std::string::npos ||
      upper.find("EAP") != std::string::npos) {
    return mojom::SecurityType::kWpaEap;
  }
  if (upper.find("WEP") != std::string::npos) {
    return mojom::SecurityType::kWepPsk;
  }
  return mojom::SecurityType::kWpaPsk;
}

bool MatchesNetworkType(mojom::NetworkType network_type,
                        mojom::NetworkType filter_type) {
  if (filter_type == mojom::NetworkType::kAll) {
    return true;
  }
  if (filter_type == mojom::NetworkType::kWireless) {
    return network_type == mojom::NetworkType::kWiFi ||
           network_type == mojom::NetworkType::kCellular ||
           network_type == mojom::NetworkType::kTether;
  }
  if (filter_type == mojom::NetworkType::kMobile) {
    return network_type == mojom::NetworkType::kCellular ||
           network_type == mojom::NetworkType::kTether;
  }
  return network_type == filter_type;
}

NetworkSnapshot PollNetworkManagerBlocking(bool rescan_wifi) {
  NetworkSnapshot snap;

  std::string radio_raw;
  RunNmcli({"radio", "wifi"}, &radio_raw, 5);
  std::string radio(base::TrimWhitespaceASCII(radio_raw, base::TRIM_ALL));
  snap.wifi_enabled = (radio == "enabled");

  std::string dev_out;
  RunNmcli({"-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "dev", "status"},
           &dev_out, 5);
  for (const std::string& line :
       base::SplitString(dev_out, "\n", base::TRIM_WHITESPACE,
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
      if (snap.wifi_device.empty()) {
        snap.wifi_device = dev;
      }
      if (IsDeviceStateConnected(state) && snap.wifi_ipv4.empty()) {
        snap.wifi_device = dev;
        QueryDeviceIpAndMac(dev, &snap.wifi_ipv4, &snap.wifi_mac);
      }
    } else if (type == "ethernet") {
      NetworkSnapshot::EthDev eth;
      eth.device = dev;
      eth.state = state;
      eth.connection = conn;
      if (IsDeviceStateConnected(state)) {
        QueryDeviceIpAndMac(dev, &eth.ipv4, &eth.mac);
      }
      snap.eth_devs.push_back(std::move(eth));
    }
  }

  std::set<std::string> saved_wifi;
  std::string con_out;
  RunNmcli({"-t", "-f", "NAME,TYPE", "con", "show"}, &con_out, 5);
  for (const std::string& line :
       base::SplitString(con_out, "\n", base::TRIM_WHITESPACE,
                         base::SPLIT_WANT_NONEMPTY)) {
    auto fields = SplitNmcliTerseLine(line);
    if (fields.size() >= 2 && fields[1] == "802-11-wireless" &&
        !fields[0].empty()) {
      saved_wifi.insert(fields[0]);
    }
  }

  if (snap.has_wifi_device && snap.wifi_enabled) {
    std::string wifi_out;
    RunNmcli({"-t", "-f", "ACTIVE,SSID,SIGNAL,SECURITY,BSSID,FREQ,DEVICE",
              "dev", "wifi", "list", "--rescan", rescan_wifi ? "yes" : "no"},
             &wifi_out, rescan_wifi ? 15 : 5);
    std::map<std::string, NetworkSnapshot::WifiAp> by_ssid;

    for (const std::string& line :
         base::SplitString(wifi_out, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      auto fields = SplitNmcliTerseLine(line);
      if (fields.size() < 7) {
        continue;
      }
      const std::string& ssid = fields[1];
      if (ssid.empty()) {
        continue;
      }
      NetworkSnapshot::WifiAp ap;
      ap.active = (fields[0] == "yes");
      ap.ssid = ssid;
      base::StringToInt(fields[2], &ap.signal);
      ap.signal = std::clamp(ap.signal, 0, 100);
      ap.security = fields[3];
      ap.bssid = fields[4];
      std::string freq_str = fields[5];
      size_t space = freq_str.find(' ');
      if (space != std::string::npos) {
        freq_str = freq_str.substr(0, space);
      }
      base::StringToInt(freq_str, &ap.frequency);
      ap.device = fields[6];
      ap.saved = saved_wifi.count(ssid) > 0;

      auto it = by_ssid.find(ssid);
      if (it == by_ssid.end() || (ap.active && !it->second.active) ||
          (ap.active == it->second.active && ap.signal > it->second.signal)) {
        by_ssid[ssid] = std::move(ap);
      }
    }

    for (auto& kv : by_ssid) {
      snap.wifi_aps.push_back(std::move(kv.second));
    }
    std::sort(snap.wifi_aps.begin(), snap.wifi_aps.end(),
              [](const NetworkSnapshot::WifiAp& a,
                 const NetworkSnapshot::WifiAp& b) {
                if (a.active != b.active) {
                  return a.active;
                }
                if (a.signal != b.signal) {
                  return a.signal > b.signal;
                }
                return a.ssid < b.ssid;
              });
  }

  std::string sig;
  sig += snap.has_wifi_device ? "W1" : "W0";
  sig += snap.wifi_enabled ? "E1" : "E0";
  sig += snap.wifi_ipv4 + "|";
  for (const auto& eth : snap.eth_devs) {
    sig += eth.device + ":" + eth.state + ":" + eth.ipv4 + ";";
  }
  for (const auto& ap : snap.wifi_aps) {
    sig += ap.ssid + ":" + (ap.active ? "1" : "0") + ":" +
           base::NumberToString(ap.signal / 10) + ":" +
           (ap.saved ? "1" : "0") + ";";
  }
  snap.signature = std::move(sig);
  return snap;
}

}

std::vector<std::string> SplitNmcliTerseLine(const std::string& line) {
  std::vector<std::string> fields;
  std::string current;
  bool escaped = false;
  for (char c : line) {
    if (escaped) {
      current.push_back(c);
      escaped = false;
    } else if (c == '\\') {
      escaped = true;
    } else if (c == ':') {
      fields.push_back(current);
      current.clear();
    } else {
      current.push_back(c);
    }
  }
  fields.push_back(current);
  return fields;
}

bool RunNmcli(const std::vector<std::string>& args,
              std::string* output,
              int timeout_sec,
              bool include_stderr) {
  std::vector<std::string> argv = {"env", "LC_ALL=C", "nmcli"};
  if (timeout_sec > 0) {
    argv.push_back("-w");
    argv.push_back(base::NumberToString(timeout_sec));
  }
  argv.insert(argv.end(), args.begin(), args.end());
  std::string local_output;
  bool ok = include_stderr
                ? base::GetAppOutputAndError(argv, &local_output)
                : base::GetAppOutput(argv, &local_output);
  if (output) {
    *output = std::move(local_output);
  }
  return ok;
}

bool ConnectWifiBlocking(const std::string& ssid,
                         const std::string& password,
                         bool is_saved,
                         std::string* error_out) {
  if (ssid.empty()) {
    if (error_out) {
      *error_out = "Missing network SSID.";
    }
    return false;
  }

  std::string output;
  if (password.empty()) {
    bool ok = false;
    if (is_saved) {
      ok = RunNmcli({"con", "up", "id", "--", ssid}, &output, 15, true) &&
           !HasNmcliError(output);
    }
    if (!ok) {
      ok = RunNmcli({"--", "device", "wifi", "connect", ssid}, &output, 15,
                    true) &&
           !HasNmcliError(output);
    }
    if (error_out) {
      *error_out =
          std::string(base::TrimWhitespaceASCII(output, base::TRIM_ALL));
    }
    return ok;
  }

  if (password.find('\n') != std::string::npos ||
      password.find('\r') != std::string::npos) {
    if (error_out) {
      *error_out = "Password contains invalid newline characters.";
    }
    return false;
  }

  std::string passwd_file = CreatePasswdTempFile(password);
  if (passwd_file.empty()) {
    if (error_out) {
      *error_out = "Failed to prepare credentials.";
    }
    return false;
  }
  base::ScopedClosureRunner cleanup_file(base::BindOnce(
      [](std::string path) { unlink(path.c_str()); }, passwd_file));

  std::string existing_type;
  bool exists = RunNmcli({"-t", "-f", "TYPE", "con", "show", "id", "--", ssid},
                         &existing_type, 5, false) &&
                existing_type.find("802-11-wireless") != std::string::npos;
  bool created = false;
  if (!exists) {
    bool added = RunNmcli({"con", "add", "type", "wifi", "ifname", "*", "--",
                           "connection.id", ssid, "802-11-wireless.ssid", ssid,
                           "802-11-wireless-security.key-mgmt", "wpa-psk"},
                          &output, 15, true) &&
                 !HasNmcliError(output);
    if (!added) {
      if (error_out) {
        *error_out =
            std::string(base::TrimWhitespaceASCII(output, base::TRIM_ALL));
      }
      return false;
    }
    created = true;
  }

  bool ok = RunNmcli({"con", "up", "id", "--", ssid, "passwd-file", passwd_file},
                     &output, 15, true) &&
            !HasNmcliError(output);
  if (!ok && created) {
    RunNmcli({"con", "delete", "id", "--", ssid}, nullptr, 10, false);
  }
  if (error_out) {
    *error_out =
        std::string(base::TrimWhitespaceASCII(output, base::TRIM_ALL));
  }
  return ok;
}

bool DisconnectWifiBlocking(const std::string& device,
                            const std::string& ssid) {
  if (!device.empty() &&
      RunNmcli({"device", "disconnect", "--", device}, nullptr, 15, false)) {
    return true;
  }
  return !ssid.empty() &&
         RunNmcli({"con", "down", "id", "--", ssid}, nullptr, 15, false);
}

bool ForgetWifiBlocking(const std::string& ssid) {
  return !ssid.empty() &&
         RunNmcli({"con", "delete", "id", "--", ssid}, nullptr, 15, false);
}

AmeliaCrosNetworkConfig::AmeliaCrosNetworkConfig()
    : snapshot_(std::make_unique<NetworkSnapshot>()) {
  g_network_config_instance = this;
}

AmeliaCrosNetworkConfig::~AmeliaCrosNetworkConfig() {
  Stop();
  if (g_network_config_instance == this) {
    g_network_config_instance = nullptr;
  }
}

AmeliaCrosNetworkConfig* AmeliaCrosNetworkConfig::Get() {
  return g_network_config_instance;
}

void AmeliaCrosNetworkConfig::Start() {
  Poll(false, true);
  poll_timer_.Start(FROM_HERE, base::Seconds(5),
                    base::BindRepeating(&AmeliaCrosNetworkConfig::Poll,
                                        base::Unretained(this), false, false));
}

void AmeliaCrosNetworkConfig::Stop() {
  poll_timer_.Stop();
}

void AmeliaCrosNetworkConfig::RefreshNow(bool rescan_wifi) {
  Poll(rescan_wifi, true);
}

void AmeliaCrosNetworkConfig::SetPasswordPromptCallback(
    PasswordPromptCallback callback) {
  password_prompt_callback_ = std::move(callback);
}

void AmeliaCrosNetworkConfig::Poll(bool rescan_wifi, bool force_notify) {
  if (poll_in_flight_) {
    pending_poll_ = true;
    pending_rescan_ = pending_rescan_ || rescan_wifi;
    pending_force_notify_ = pending_force_notify_ || force_notify;
    return;
  }
  poll_in_flight_ = true;
  if (rescan_wifi && !scanning_wifi_) {
    scanning_wifi_ = true;
    for (auto& observer : observers_) {
      observer->OnDeviceStateListChanged();
    }
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&PollNetworkManagerBlocking, rescan_wifi),
      base::BindOnce(&AmeliaCrosNetworkConfig::OnSnapshotReady,
                     weak_factory_.GetWeakPtr(), force_notify));
}

void AmeliaCrosNetworkConfig::OnSnapshotReady(bool force_notify,
                                              NetworkSnapshot snapshot) {
  poll_in_flight_ = false;
  scanning_wifi_ = false;
  const bool changed = (snapshot.signature != snapshot_->signature);
  *snapshot_ = std::move(snapshot);
  if (changed || force_notify) {
    NotifyObservers();
  }
  if (pending_poll_) {
    const bool next_rescan = pending_rescan_;
    const bool next_force = pending_force_notify_;
    pending_poll_ = false;
    pending_rescan_ = false;
    pending_force_notify_ = false;
    Poll(next_rescan, next_force);
  }
}

void AmeliaCrosNetworkConfig::NotifyObservers() {
  for (auto& observer : observers_) {
    observer->OnDeviceStateListChanged();
    observer->OnNetworkStateListChanged();
    observer->OnActiveNetworksChanged(
        BuildNetworkStates(mojom::FilterType::kActive, mojom::NetworkType::kAll,
                           mojom::kNoLimit));
  }
}

std::vector<mojom::NetworkStatePropertiesPtr>
AmeliaCrosNetworkConfig::BuildNetworkStates(
    mojom::FilterType filter_type,
    mojom::NetworkType network_type,
    int32_t limit) const {
  std::vector<mojom::NetworkStatePropertiesPtr> result;

  if (MatchesNetworkType(mojom::NetworkType::kEthernet, network_type)) {
    for (const auto& eth : snapshot_->eth_devs) {
      const bool connected = IsDeviceStateConnected(eth.state);
      const bool connecting = eth.state.starts_with("connecting");
      const bool active = connected || connecting;
      if (filter_type == mojom::FilterType::kActive && !active) {
        continue;
      }
      if (!active &&
          (eth.state == "unavailable" || eth.state == "unmanaged")) {
        continue;
      }
      auto state = mojom::NetworkStateProperties::New();
      state->guid = "eth:" + eth.device;
      state->name = eth.connection.empty() ? ("Ethernet (" + eth.device + ")")
                                           : eth.connection;
      state->connection_state = connected
                                    ? mojom::ConnectionStateType::kOnline
                                    : (connecting
                                           ? mojom::ConnectionStateType::kConnecting
                                           : mojom::ConnectionStateType::kNotConnected);
      state->connectable = true;
      state->source = mojom::OncSource::kDevice;
      state->type = mojom::NetworkType::kEthernet;
      auto eth_props = mojom::EthernetStateProperties::New();
      eth_props->authentication = mojom::AuthenticationType::kNone;
      state->type_state =
          mojom::NetworkTypeStateProperties::NewEthernet(std::move(eth_props));
      result.push_back(std::move(state));
    }
  }

  if (MatchesNetworkType(mojom::NetworkType::kWiFi, network_type) &&
      snapshot_->wifi_enabled) {
    for (const auto& ap : snapshot_->wifi_aps) {
      if (filter_type == mojom::FilterType::kActive && !ap.active) {
        continue;
      }
      if (filter_type == mojom::FilterType::kConfigured && !ap.saved) {
        continue;
      }
      auto state = mojom::NetworkStateProperties::New();
      state->guid = "wifi:" + ap.ssid;
      state->name = ap.ssid;
      state->connection_state = ap.active
                                    ? mojom::ConnectionStateType::kOnline
                                    : mojom::ConnectionStateType::kNotConnected;
      mojom::SecurityType sec = ParseSecurityType(ap.security);
      state->connectable = ap.saved || sec == mojom::SecurityType::kNone;
      state->source =
          ap.saved ? mojom::OncSource::kUser : mojom::OncSource::kNone;
      state->type = mojom::NetworkType::kWiFi;

      auto wifi = mojom::WiFiStateProperties::New();
      wifi->bssid = ap.bssid;
      wifi->frequency = ap.frequency;
      wifi->hex_ssid = base::HexEncode(ap.ssid);
      wifi->security = sec;
      wifi->signal_strength = ap.signal;
      wifi->ssid = ap.ssid;
      wifi->visible = true;
      wifi->hidden_ssid = false;
      state->type_state =
          mojom::NetworkTypeStateProperties::NewWifi(std::move(wifi));
      result.push_back(std::move(state));
    }
  }

  if (limit > 0 && static_cast<int32_t>(result.size()) > limit) {
    result.resize(limit);
  }
  return result;
}

std::vector<mojom::DeviceStatePropertiesPtr>
AmeliaCrosNetworkConfig::BuildDeviceStates() const {
  std::vector<mojom::DeviceStatePropertiesPtr> devices;

  if (snapshot_->has_wifi_device) {
    auto dev = mojom::DeviceStateProperties::New();
    dev->type = mojom::NetworkType::kWiFi;
    dev->device_state = snapshot_->wifi_enabled
                            ? mojom::DeviceStateType::kEnabled
                            : mojom::DeviceStateType::kDisabled;
    dev->scanning = scanning_wifi_;
    if (!snapshot_->wifi_mac.empty()) {
      dev->mac_address = snapshot_->wifi_mac;
    }
    net::IPAddress ip;
    if (!snapshot_->wifi_ipv4.empty() &&
        ip.AssignFromIPLiteral(snapshot_->wifi_ipv4)) {
      dev->ipv4_address = ip;
    }
    devices.push_back(std::move(dev));
  }

  if (!snapshot_->eth_devs.empty()) {
    auto dev = mojom::DeviceStateProperties::New();
    dev->type = mojom::NetworkType::kEthernet;
    dev->device_state = mojom::DeviceStateType::kEnabled;
    for (const auto& eth : snapshot_->eth_devs) {
      if (!eth.mac.empty()) {
        dev->mac_address = eth.mac;
      }
      net::IPAddress ip;
      if (!eth.ipv4.empty() && ip.AssignFromIPLiteral(eth.ipv4)) {
        dev->ipv4_address = ip;
        break;
      }
    }
    devices.push_back(std::move(dev));
  }

  return devices;
}

void AmeliaCrosNetworkConfig::AddObserver(
    mojo::PendingRemote<mojom::CrosNetworkConfigObserver> observer) {
  auto id = observers_.Add(std::move(observer));
  auto* obs = observers_.Get(id);
  if (obs) {
    obs->OnDeviceStateListChanged();
    obs->OnNetworkStateListChanged();
    obs->OnActiveNetworksChanged(
        BuildNetworkStates(mojom::FilterType::kActive, mojom::NetworkType::kAll,
                           mojom::kNoLimit));
  }
}

void AmeliaCrosNetworkConfig::GetNetworkState(
    const std::string& guid,
    GetNetworkStateCallback callback) {
  auto list = BuildNetworkStates(mojom::FilterType::kAll,
                                 mojom::NetworkType::kAll, mojom::kNoLimit);
  for (auto& net : list) {
    if (net->guid == guid) {
      std::move(callback).Run(std::move(net));
      return;
    }
  }
  std::move(callback).Run(nullptr);
}

void AmeliaCrosNetworkConfig::GetNetworkStateList(
    mojom::NetworkFilterPtr filter,
    GetNetworkStateListCallback callback) {
  if (!filter) {
    std::move(callback).Run({});
    return;
  }
  std::move(callback).Run(
      BuildNetworkStates(filter->filter, filter->network_type, filter->limit));
}

void AmeliaCrosNetworkConfig::GetDeviceStateList(
    GetDeviceStateListCallback callback) {
  std::move(callback).Run(BuildDeviceStates());
}

void AmeliaCrosNetworkConfig::GetManagedProperties(
    const std::string& guid,
    GetManagedPropertiesCallback callback) {
  std::move(callback).Run(nullptr);
}

void AmeliaCrosNetworkConfig::SetProperties(
    const std::string& guid,
    mojom::ConfigPropertiesPtr properties,
    SetPropertiesCallback callback) {
  std::move(callback).Run(false, "unsupported");
}

void AmeliaCrosNetworkConfig::ConfigureNetwork(
    mojom::ConfigPropertiesPtr properties,
    bool shared,
    ConfigureNetworkCallback callback) {
  if (properties && properties->type_config &&
      properties->type_config->is_wifi()) {
    const auto& wifi = properties->type_config->get_wifi();
    if (wifi->ssid && !wifi->ssid->empty()) {
      std::string ssid = *wifi->ssid;
      std::string pass = wifi->passphrase.value_or("");
      base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
          base::BindOnce(
              [](const std::string& s, const std::string& p) {
                return ConnectWifiBlocking(s, p, false, nullptr);
              },
              ssid, pass),
          base::BindOnce(
              [](base::WeakPtr<AmeliaCrosNetworkConfig> self, std::string s,
                 ConfigureNetworkCallback cb, bool ok) {
                if (self) {
                  self->RefreshNow(false);
                }
                std::move(cb).Run(ok ? std::optional<std::string>("wifi:" + s)
                                     : std::nullopt,
                                  ok ? "" : "connect_failed");
              },
              weak_factory_.GetWeakPtr(), ssid, std::move(callback)));
      return;
    }
  }
  std::move(callback).Run(std::nullopt, "invalid_config");
}

void AmeliaCrosNetworkConfig::ForgetNetwork(const std::string& guid,
                                            ForgetNetworkCallback callback) {
  std::string name = guid.starts_with("wifi:") ? guid.substr(5) : guid;
  if (name.empty()) {
    std::move(callback).Run(false);
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&ForgetWifiBlocking, name),
      base::BindOnce(
          [](base::WeakPtr<AmeliaCrosNetworkConfig> self,
             ForgetNetworkCallback cb, bool ok) {
            if (self) {
              self->RefreshNow(false);
            }
            std::move(cb).Run(ok);
          },
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void AmeliaCrosNetworkConfig::SetNetworkTypeEnabledState(
    mojom::NetworkType type,
    bool enabled,
    SetNetworkTypeEnabledStateCallback callback) {
  if (type != mojom::NetworkType::kWiFi) {
    std::move(callback).Run(false);
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](bool en) {
            return RunNmcli({"radio", "wifi", en ? "on" : "off"}, nullptr, 10);
          },
          enabled),
      base::BindOnce(
          [](base::WeakPtr<AmeliaCrosNetworkConfig> self,
             SetNetworkTypeEnabledStateCallback cb, bool ok) {
            if (self) {
              self->RefreshNow(false);
            }
            std::move(cb).Run(ok);
          },
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void AmeliaCrosNetworkConfig::SetCellularSimState(
    mojom::CellularSimStatePtr sim_state,
    SetCellularSimStateCallback callback) {
  std::move(callback).Run(false);
}

void AmeliaCrosNetworkConfig::SelectCellularMobileNetwork(
    const std::string& guid,
    const std::string& network_id,
    SelectCellularMobileNetworkCallback callback) {
  std::move(callback).Run(false);
}

void AmeliaCrosNetworkConfig::RequestNetworkScan(mojom::NetworkType type) {
  if (type == mojom::NetworkType::kWiFi ||
      type == mojom::NetworkType::kAll ||
      type == mojom::NetworkType::kWireless) {
    RefreshNow(true);
  }
}

void AmeliaCrosNetworkConfig::GetGlobalPolicy(
    GetGlobalPolicyCallback callback) {
  std::move(callback).Run(mojom::GlobalPolicy::New());
}

void AmeliaCrosNetworkConfig::StartConnect(const std::string& guid,
                                           StartConnectCallback callback) {
  if (guid.starts_with("wifi:")) {
    std::string ssid = guid.substr(5);
    if (ssid.empty()) {
      std::move(callback).Run(mojom::StartConnectResult::kInvalidGuid,
                              "invalid");
      return;
    }
    bool is_saved = false;
    bool is_open = false;
    bool needs_password = false;
    for (const auto& ap : snapshot_->wifi_aps) {
      if (ap.ssid == ssid) {
        is_saved = ap.saved;
        is_open = (ParseSecurityType(ap.security) == mojom::SecurityType::kNone);
        needs_password = !ap.saved && !is_open;
        break;
      }
    }
    if (needs_password) {
      if (password_prompt_callback_) {
        password_prompt_callback_.Run(ssid);
      }
      std::move(callback).Run(mojom::StartConnectResult::kNotConfigured,
                              "password_required");
      return;
    }

    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](const std::string& s, bool saved) {
              return ConnectWifiBlocking(s, std::string(), saved, nullptr);
            },
            ssid, is_saved),
        base::BindOnce(
            [](base::WeakPtr<AmeliaCrosNetworkConfig> self, std::string s,
               bool open_network, StartConnectCallback cb, bool ok) {
              if (self) {
                self->RefreshNow(false);
                if (!ok && !open_network && self->password_prompt_callback_) {
                  self->password_prompt_callback_.Run(s);
                }
              }
              std::move(cb).Run(ok ? mojom::StartConnectResult::kSuccess
                                   : mojom::StartConnectResult::kNotConfigured,
                                ok ? "" : "connect_failed");
            },
            weak_factory_.GetWeakPtr(), ssid, is_open, std::move(callback)));
    return;
  }

  if (guid.starts_with("eth:")) {
    std::string dev = guid.substr(4);
    if (dev.empty()) {
      std::move(callback).Run(mojom::StartConnectResult::kInvalidGuid,
                              "invalid");
      return;
    }
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](const std::string& d) {
              return RunNmcli({"device", "connect", "--", d}, nullptr, 15);
            },
            dev),
        base::BindOnce(
            [](base::WeakPtr<AmeliaCrosNetworkConfig> self,
               StartConnectCallback cb, bool ok) {
              if (self) {
                self->RefreshNow(false);
              }
              std::move(cb).Run(ok ? mojom::StartConnectResult::kSuccess
                                   : mojom::StartConnectResult::kUnknown,
                                "");
            },
            weak_factory_.GetWeakPtr(), std::move(callback)));
    return;
  }

  std::move(callback).Run(mojom::StartConnectResult::kInvalidGuid, "invalid");
}

void AmeliaCrosNetworkConfig::StartDisconnect(
    const std::string& guid,
    StartDisconnectCallback callback) {
  std::string dev;
  std::string ssid;
  if (guid.starts_with("wifi:")) {
    dev = snapshot_->wifi_device;
    ssid = guid.substr(5);
  } else if (guid.starts_with("eth:")) {
    dev = guid.substr(4);
  } else {
    std::move(callback).Run(false);
    return;
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(&DisconnectWifiBlocking, dev, ssid),
      base::BindOnce(
          [](base::WeakPtr<AmeliaCrosNetworkConfig> self,
             StartDisconnectCallback cb, bool ok) {
            if (self) {
              self->RefreshNow(false);
            }
            std::move(cb).Run(ok);
          },
          weak_factory_.GetWeakPtr(), std::move(callback)));
}

void AmeliaCrosNetworkConfig::SetVpnProviders(
    std::vector<mojom::VpnProviderPtr> providers) {}

void AmeliaCrosNetworkConfig::GetVpnProviders(
    GetVpnProvidersCallback callback) {
  std::move(callback).Run({});
}

void AmeliaCrosNetworkConfig::GetNetworkCertificates(
    GetNetworkCertificatesCallback callback) {
  std::move(callback).Run({}, {});
}

void AmeliaCrosNetworkConfig::GetAlwaysOnVpn(GetAlwaysOnVpnCallback callback) {
  auto props = mojom::AlwaysOnVpnProperties::New();
  props->mode = mojom::AlwaysOnVpnMode::kOff;
  std::move(callback).Run(std::move(props));
}

void AmeliaCrosNetworkConfig::SetAlwaysOnVpn(
    mojom::AlwaysOnVpnPropertiesPtr properties) {}

void AmeliaCrosNetworkConfig::GetSupportedVpnTypes(
    GetSupportedVpnTypesCallback callback) {
  std::move(callback).Run({});
}

void AmeliaCrosNetworkConfig::CreateCustomApn(
    const std::string& network_guid,
    mojom::ApnPropertiesPtr apn,
    CreateCustomApnCallback callback) {
  std::move(callback).Run(false);
}

void AmeliaCrosNetworkConfig::CreateExclusivelyEnabledCustomApn(
    const std::string& network_guid,
    mojom::ApnPropertiesPtr apn,
    CreateExclusivelyEnabledCustomApnCallback callback) {
  std::move(callback).Run(false);
}

void AmeliaCrosNetworkConfig::RemoveCustomApn(const std::string& network_guid,
                                              const std::string& apn_id) {}

void AmeliaCrosNetworkConfig::ModifyCustomApn(const std::string& network_guid,
                                              mojom::ApnPropertiesPtr apn) {}

}
