#ifndef ASH_AMELIA_SHELL_AMELIA_NETWORK_CONFIG_H_
#define ASH_AMELIA_SHELL_AMELIA_NETWORK_CONFIG_H_

#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "chromeos/services/network_config/public/mojom/cros_network_config.mojom.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote_set.h"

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

  NetworkSnapshot();
  NetworkSnapshot(const NetworkSnapshot&);
  NetworkSnapshot& operator=(const NetworkSnapshot&);
  NetworkSnapshot(NetworkSnapshot&&);
  NetworkSnapshot& operator=(NetworkSnapshot&&);
  ~NetworkSnapshot();
};

class AmeliaCrosNetworkConfig final
    : public chromeos::network_config::mojom::CrosNetworkConfig {
 public:
  using PasswordPromptCallback =
      base::RepeatingCallback<void(const std::string& ssid)>;

  AmeliaCrosNetworkConfig();
  AmeliaCrosNetworkConfig(const AmeliaCrosNetworkConfig&) = delete;
  AmeliaCrosNetworkConfig& operator=(const AmeliaCrosNetworkConfig&) = delete;
  ~AmeliaCrosNetworkConfig() override;

  void Start();
  void Stop();
  void RefreshNow(bool rescan_wifi = false);
  void SetPasswordPromptCallback(PasswordPromptCallback callback);

  static AmeliaCrosNetworkConfig* Get();

  void AddObserver(
      mojo::PendingRemote<
          chromeos::network_config::mojom::CrosNetworkConfigObserver> observer)
      override;
  void GetNetworkState(const std::string& guid,
                       GetNetworkStateCallback callback) override;
  void GetNetworkStateList(
      chromeos::network_config::mojom::NetworkFilterPtr filter,
      GetNetworkStateListCallback callback) override;
  void GetDeviceStateList(GetDeviceStateListCallback callback) override;
  void GetManagedProperties(const std::string& guid,
                            GetManagedPropertiesCallback callback) override;
  void SetProperties(
      const std::string& guid,
      chromeos::network_config::mojom::ConfigPropertiesPtr properties,
      SetPropertiesCallback callback) override;
  void ConfigureNetwork(
      chromeos::network_config::mojom::ConfigPropertiesPtr properties,
      bool shared,
      ConfigureNetworkCallback callback) override;
  void ForgetNetwork(const std::string& guid,
                     ForgetNetworkCallback callback) override;
  void SetNetworkTypeEnabledState(
      chromeos::network_config::mojom::NetworkType type,
      bool enabled,
      SetNetworkTypeEnabledStateCallback callback) override;
  void SetCellularSimState(
      chromeos::network_config::mojom::CellularSimStatePtr sim_state,
      SetCellularSimStateCallback callback) override;
  void SelectCellularMobileNetwork(
      const std::string& guid,
      const std::string& network_id,
      SelectCellularMobileNetworkCallback callback) override;
  void RequestNetworkScan(
      chromeos::network_config::mojom::NetworkType type) override;
  void GetGlobalPolicy(GetGlobalPolicyCallback callback) override;
  void StartConnect(const std::string& guid,
                    StartConnectCallback callback) override;
  void StartDisconnect(const std::string& guid,
                       StartDisconnectCallback callback) override;
  void SetVpnProviders(
      std::vector<chromeos::network_config::mojom::VpnProviderPtr> providers)
      override;
  void GetVpnProviders(GetVpnProvidersCallback callback) override;
  void GetNetworkCertificates(GetNetworkCertificatesCallback callback) override;
  void GetAlwaysOnVpn(GetAlwaysOnVpnCallback callback) override;
  void SetAlwaysOnVpn(
      chromeos::network_config::mojom::AlwaysOnVpnPropertiesPtr properties)
      override;
  void GetSupportedVpnTypes(GetSupportedVpnTypesCallback callback) override;
  void CreateCustomApn(
      const std::string& network_guid,
      chromeos::network_config::mojom::ApnPropertiesPtr apn,
      CreateCustomApnCallback callback) override;
  void CreateExclusivelyEnabledCustomApn(
      const std::string& network_guid,
      chromeos::network_config::mojom::ApnPropertiesPtr apn,
      CreateExclusivelyEnabledCustomApnCallback callback) override;
  void RemoveCustomApn(const std::string& network_guid,
                       const std::string& apn_id) override;
  void ModifyCustomApn(
      const std::string& network_guid,
      chromeos::network_config::mojom::ApnPropertiesPtr apn) override;

 private:
  void Poll(bool rescan_wifi, bool force_notify);
  void OnSnapshotReady(bool force_notify, NetworkSnapshot snapshot);
  void NotifyObservers();

  std::vector<chromeos::network_config::mojom::NetworkStatePropertiesPtr>
  BuildNetworkStates(
      chromeos::network_config::mojom::FilterType filter_type,
      chromeos::network_config::mojom::NetworkType network_type,
      int32_t limit) const;
  std::vector<chromeos::network_config::mojom::DeviceStatePropertiesPtr>
  BuildDeviceStates() const;

  NetworkSnapshot snapshot_;
  bool poll_in_flight_ = false;
  bool scanning_wifi_ = false;
  base::RepeatingTimer poll_timer_;
  PasswordPromptCallback password_prompt_callback_;
  mojo::RemoteSet<chromeos::network_config::mojom::CrosNetworkConfigObserver>
      observers_;
  base::WeakPtrFactory<AmeliaCrosNetworkConfig> weak_factory_{this};
};

}

#endif
