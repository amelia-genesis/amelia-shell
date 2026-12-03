// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_POWER_CLIENT_H_
#define ASH_AMELIA_SHELL_AMELIA_POWER_CLIENT_H_

#include <memory>
#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/threading/thread.h"
#include "base/timer/timer.h"
#include "chromeos/dbus/power/fake_power_manager_client.h"

namespace dbus {
class Bus;
}

namespace ash::amelia {

// In-process PowerManagerClient backed by Linux sysfs (/sys/class/power_supply,
// /sys/class/backlight) and systemd-logind over the system D-Bus.
class AmeliaPowerManagerClient final : public chromeos::FakePowerManagerClient {
 public:
  AmeliaPowerManagerClient();
  AmeliaPowerManagerClient(const AmeliaPowerManagerClient&) = delete;
  AmeliaPowerManagerClient& operator=(const AmeliaPowerManagerClient&) = delete;
  ~AmeliaPowerManagerClient() override;

  // chromeos::PowerManagerClient:
  void DecreaseScreenBrightness(bool allow_off) override;
  void IncreaseScreenBrightness() override;
  void SetScreenBrightness(
      const power_manager::SetBacklightBrightnessRequest& request) override;
  void RequestStatusUpdate() override;
  void RequestSuspend(std::optional<uint64_t> wakeup_count,
                      int32_t duration_secs,
                      power_manager::RequestSuspendFlavor flavor) override;
  void RequestRestart(power_manager::RequestRestartReason reason,
                      const std::string& description) override;
  void RequestShutdown(power_manager::RequestShutdownReason reason,
                       const std::string& description) override;

 private:
  struct BacklightDevice {
    base::FilePath dir;
    std::string name;
    int64_t max_brightness = 0;
  };

  void RefreshPowerSupply(bool force_notify);
  void SyncBacklightFromSysfs();
  void ApplyBacklightPercent(double percent);
  bool EnsureSystemBus();
  void CallLogindManagerMethod(const std::string& method_name,
                               bool interactive);
  void CallLogindSetBrightness(const std::string& device_name,
                               uint32_t raw_brightness);

  std::optional<BacklightDevice> backlight_;
  double current_brightness_percent_ = 80.0;
  std::string last_serialized_props_;

  base::RepeatingTimer poll_timer_;
  std::unique_ptr<base::Thread> dbus_thread_;
  scoped_refptr<dbus::Bus> system_bus_;

  base::WeakPtrFactory<AmeliaPowerManagerClient> weak_ptr_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_POWER_CLIENT_H_
