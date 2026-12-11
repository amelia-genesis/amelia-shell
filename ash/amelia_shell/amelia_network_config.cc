#include "ash/amelia_shell/amelia_network_config.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "net/base/ip_address.h"

namespace ash::amelia {

namespace {

namespace mojom = ::chromeos::network_config::mojom;

AmeliaCrosNetworkConfig* g_network_config_instance = nullptr;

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

std::string RunNmcli(const std::vector<std::string>& args) {
  std::vector<std::string> argv = {"nmcli"};
  argv.insert(argv.end(), args.begin(), args.end());
  std::string output;
  base::GetAppOutput(argv, &output);
  return output;
}

bool RunNmcliStatus(const std::vector<std::string>& args) {
  std::vector<std::string> argv = {"nmcli"};
  argv.insert(argv.end(), args.begin(), args.end());
  std::string output;
  return base::GetAppOutput(argv, &output);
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
  std::string out = RunNmcli(
      {"-t", "-f", "IP4.ADDRESS,GENERAL.HWADDR", "dev", "show", device});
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

  std::string radio = std::string(
      base::TrimWhitespaceASCII(RunNmcli({"radio", "wifi"}), base::TRIM_ALL));
  snap.wifi_enabled = (radio == "enabled");

  std::string dev_out =
      RunNmcli({"-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "dev", "status"});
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
      if (state == "connected" && snap.wifi_ipv4.empty()) {
        snap.wifi_device = dev;
        QueryDeviceIpAndMac(dev, &snap.wifi_ipv4, &snap.wifi_mac);
      }
    } else if (type == "ethernet") {
      NetworkSnapshot::EthDev eth;
      eth.device = dev;
      eth.state = state;
      eth.connection = conn;
      if (state == "connected") {
        QueryDeviceIpAndMac(dev, &eth.ipv4, &eth.mac);
      }
      snap.eth_devs.push_back(std::move(eth));
    }
  }

  std::set<std::string> saved_wifi;
  std::string con_out = RunNmcli({"-t", "-f", "NAME,TYPE", "con", "show"});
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
    std::vector<std::string> wifi_args = {
        "-t", "-f", "ACTIVE,SSID,SIGNAL,SECURITY,BSSID,FREQ,DEVICE",
        "dev", "wifi", "list"};
    if (rescan_wifi) {
      wifi_args.push_back("--rescan");
      wifi_args.push_back("yes");
    }
    std::string wifi_out = RunNmcli(wifi_args);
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

NetworkSnapshot::NetworkSnapshot() = default;
NetworkSnapshot::NetworkSnapshot(const NetworkSnapshot&) = default;
NetworkSnapshot& NetworkSnapshot::operator=(const NetworkSnapshot&) = default;
NetworkSnapshot::NetworkSnapshot(NetworkSnapshot&&) = default;
NetworkSnapshot& NetworkSnapshot::operator=(NetworkSnapshot&&) = default;
NetworkSnapshot::~NetworkSnapshot() = default;

AmeliaCrosNetworkConfig::AmeliaCrosNetworkConfig() {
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
  if (poll_in_flight_ && !rescan_wifi) {
    return;
  }
  poll_in_flight_ = true;
  if (rescan_wifi) {
    scanning_wifi_ = true;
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
  const bool changed = (snapshot.signature != snapshot_.signature);
  snapshot_ = std::move(snapshot);
  if (changed || force_notify) {
    NotifyObservers();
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
    for (const auto& eth : snapshot_.eth_devs) {
      const bool connected = (eth.state == "connected");
      const bool connecting = eth.state.starts_with("connecting");
      const bool active = connected || connecting;
      if (filter_type == mojom::FilterType::kActive && !active) {
        continue;
      }
      if (!active && eth.state == "unavailable") {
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
      snapshot_.wifi_enabled) {
    for (const auto& ap : snapshot_.wifi_aps) {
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

  if (snapshot_.has_wifi_device) {
    auto dev = mojom::DeviceStateProperties::New();
    dev->type = mojom::NetworkType::kWiFi;
    dev->device_state = snapshot_.wifi_enabled
                            ? mojom::DeviceStateType::kEnabled
                            : mojom::DeviceStateType::kDisabled;
    dev->scanning = scanning_wifi_;
    if (!snapshot_.wifi_mac.empty()) {
      dev->mac_address = snapshot_.wifi_mac;
    }
    net::IPAddress ip;
    if (!snapshot_.wifi_ipv4.empty() &&
        ip.AssignFromIPLiteral(snapshot_.wifi_ipv4)) {
      dev->ipv4_address = ip;
    }
    devices.push_back(std::move(dev));
  }

  if (!snapshot_.eth_devs.empty()) {
    auto dev = mojom::DeviceStateProperties::New();
    dev->type = mojom::NetworkType::kEthernet;
    dev->device_state = mojom::DeviceStateType::kEnabled;
    for (const auto& eth : snapshot_.eth_devs) {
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
                std::vector<std::string> args = {"device", "wifi", "connect",
                                                 s};
                if (!p.empty()) {
                  args.push_back("password");
                  args.push_back(p);
                }
                return RunNmcliStatus(args);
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
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](const std::string& n) {
            return RunNmcliStatus({"con", "delete", n});
          },
          name),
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
            return RunNmcliStatus({"radio", "wifi", en ? "on" : "off"});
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
    bool is_saved = false;
    bool needs_password = false;
    for (const auto& ap : snapshot_.wifi_aps) {
      if (ap.ssid == ssid) {
        is_saved = ap.saved;
        needs_password =
            !ap.saved && ParseSecurityType(ap.security) != mojom::SecurityType::kNone;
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
              if (saved && RunNmcliStatus({"con", "up", s})) {
                return true;
              }
              return RunNmcliStatus({"device", "wifi", "connect", s});
            },
            ssid, is_saved),
        base::BindOnce(
            [](base::WeakPtr<AmeliaCrosNetworkConfig> self, std::string s,
               StartConnectCallback cb, bool ok) {
              if (self) {
                self->RefreshNow(false);
                if (!ok && self->password_prompt_callback_) {
                  self->password_prompt_callback_.Run(s);
                }
              }
              std::move(cb).Run(ok ? mojom::StartConnectResult::kSuccess
                                   : mojom::StartConnectResult::kNotConfigured,
                                ok ? "" : "connect_failed");
            },
            weak_factory_.GetWeakPtr(), ssid, std::move(callback)));
    return;
  }

  if (guid.starts_with("eth:")) {
    std::string dev = guid.substr(4);
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](const std::string& d) {
              return RunNmcliStatus({"device", "connect", d});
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
  std::string dev = snapshot_.wifi_device;
  if (guid.starts_with("eth:")) {
    dev = guid.substr(4);
  }
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](const std::string& d, const std::string& g) {
            if (!d.empty() && RunNmcliStatus({"device", "disconnect", d})) {
              return true;
            }
            if (g.starts_with("wifi:")) {
              return RunNmcliStatus({"con", "down", g.substr(5)});
            }
            return false;
          },
          dev, guid),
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
