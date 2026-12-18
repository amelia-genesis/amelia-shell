// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_power_client.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "ash/amelia_shell/amelia_platform_status.h"
#include "ash/amelia_shell/amelia_session_lock.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/message_loop/message_pump_type.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "dbus/bus.h"
#include "dbus/message.h"
#include "dbus/object_path.h"
#include "dbus/object_proxy.h"

namespace ash::amelia {
namespace {

constexpr base::FilePath::CharType kPowerSupplyDir[] =
    FILE_PATH_LITERAL("/sys/class/power_supply");
constexpr base::FilePath::CharType kBacklightDir[] =
    FILE_PATH_LITERAL("/sys/class/backlight");
constexpr base::TimeDelta kPowerPollInterval = base::Seconds(5);
constexpr double kBrightnessStepPercent = 5.0;

std::optional<std::string> ReadTrimmedFile(const base::FilePath& path) {
  std::string content;
  if (!base::ReadFileToString(path, &content)) {
    return std::nullopt;
  }
  std::string trimmed;
  base::TrimWhitespaceASCII(content, base::TRIM_ALL, &trimmed);
  return trimmed;
}

std::optional<int64_t> ReadInt64File(const base::FilePath& path) {
  auto text = ReadTrimmedFile(path);
  if (!text) {
    return std::nullopt;
  }
  int64_t value = 0;
  if (!base::StringToInt64(*text, &value)) {
    return std::nullopt;
  }
  return value;
}

power_manager::PowerSupplyProperties::PowerSource::Type ClassifyPowerSourceType(
    std::string_view type_str) {
  if (type_str == "Mains") {
    return power_manager::PowerSupplyProperties_PowerSource_Type_MAINS;
  }
  if (type_str == "USB_C" || type_str == "USB_PD" ||
      type_str == "USB_PD_DRP" || type_str == "BrickID") {
    return power_manager::PowerSupplyProperties_PowerSource_Type_USB_C;
  }
  if (type_str == "USB" || type_str == "USB_ACA" || type_str == "USB_CDP" ||
      type_str == "USB_DCP") {
    return power_manager::PowerSupplyProperties_PowerSource_Type_USB_BC_1_2;
  }
  return power_manager::PowerSupplyProperties_PowerSource_Type_OTHER;
}

int BacklightPriority(std::string_view type_str) {
  if (type_str == "raw") {
    return 3;
  }
  if (type_str == "platform") {
    return 2;
  }
  if (type_str == "firmware") {
    return 1;
  }
  return 0;
}

power_manager::PowerSupplyProperties BuildPowerPropertiesFromSysfs() {
  power_manager::PowerSupplyProperties props;
  props.set_is_calculating_battery_time(false);
  props.set_external_power(
      power_manager::PowerSupplyProperties_ExternalPower_DISCONNECTED);
  props.set_battery_state(
      power_manager::PowerSupplyProperties_BatteryState_NOT_PRESENT);

  if (!base::DirectoryExists(base::FilePath(kPowerSupplyDir))) {
    // Desktop/VM/container without power_supply sysfs: treat as AC-powered.
    props.set_external_power(
        power_manager::PowerSupplyProperties_ExternalPower_AC);
    return props;
  }

  bool any_ac_online = false;
  bool any_usb_online = false;
  bool any_battery = false;
  bool any_charging = false;
  bool any_discharging = false;
  bool all_full = true;

  double total_energy_now_uwh = 0.0;
  double total_energy_full_uwh = 0.0;
  double total_power_uw = 0.0;
  double fallback_capacity_sum = 0.0;
  int fallback_capacity_count = 0;

  base::FileEnumerator enumerator(base::FilePath(kPowerSupplyDir), false,
                                  base::FileEnumerator::DIRECTORIES);
  for (base::FilePath dir = enumerator.Next(); !dir.empty();
       dir = enumerator.Next()) {
    auto type = ReadTrimmedFile(dir.Append("type"));
    if (!type) {
      continue;
    }

    if (*type == "Battery") {
      if (auto present = ReadInt64File(dir.Append("present"));
          present && *present == 0) {
        continue;
      }
      // Ignore peripheral device batteries (mice, styluses, controllers).
      if (auto scope = ReadTrimmedFile(dir.Append("scope"));
          scope && *scope == "Device") {
        continue;
      }

      any_battery = true;
      std::string status =
          ReadTrimmedFile(dir.Append("status")).value_or("Unknown");
      if (status == "Charging") {
        any_charging = true;
        all_full = false;
      } else if (status == "Discharging") {
        any_discharging = true;
        all_full = false;
      } else if (status != "Full") {
        all_full = false;
      }

      if (auto capacity = ReadInt64File(dir.Append("capacity"))) {
        fallback_capacity_sum +=
            std::clamp(static_cast<double>(*capacity), 0.0, 100.0);
        ++fallback_capacity_count;
      }

      std::optional<int64_t> energy_now =
          ReadInt64File(dir.Append("energy_now"));
      std::optional<int64_t> energy_full =
          ReadInt64File(dir.Append("energy_full"));
      std::optional<int64_t> voltage_uv =
          ReadInt64File(dir.Append("voltage_now"));
      if (energy_now && energy_full && *energy_full > 0) {
        total_energy_now_uwh += static_cast<double>(*energy_now);
        total_energy_full_uwh += static_cast<double>(*energy_full);
      } else if (auto charge_now = ReadInt64File(dir.Append("charge_now")),
                 charge_full = ReadInt64File(dir.Append("charge_full"));
                 charge_now && charge_full && *charge_full > 0) {
        const double volts =
            (voltage_uv && *voltage_uv > 0) ? (*voltage_uv / 1e6) : 1.0;
        total_energy_now_uwh += static_cast<double>(*charge_now) * volts;
        total_energy_full_uwh += static_cast<double>(*charge_full) * volts;
      }

      if (auto power_uw = ReadInt64File(dir.Append("power_now"))) {
        total_power_uw += static_cast<double>(std::abs(*power_uw));
      } else if (auto current_ua = ReadInt64File(dir.Append("current_now"));
                 current_ua && voltage_uv && *voltage_uv > 0) {
        total_power_uw += (static_cast<double>(std::abs(*current_ua)) *
                           static_cast<double>(*voltage_uv)) /
                          1e6;
      }

      if (!props.has_battery_voltage() && voltage_uv && *voltage_uv > 0) {
        props.set_battery_voltage(*voltage_uv / 1e6);
      }
      if (!props.has_battery_vendor()) {
        if (auto manufacturer = ReadTrimmedFile(dir.Append("manufacturer"));
            manufacturer && !manufacturer->empty()) {
          props.set_battery_vendor(*manufacturer);
        }
      }
      continue;
    }

    auto online = ReadInt64File(dir.Append("online"));
    if (!online || *online != 1) {
      continue;
    }

    const auto src_type = ClassifyPowerSourceType(*type);
    const std::string src_id = dir.BaseName().value();
    auto* source = props.add_available_external_power_source();
    source->set_id(src_id);
    source->set_type(src_type);
    source->set_active_by_default(true);
    if (auto manufacturer = ReadTrimmedFile(dir.Append("manufacturer"))) {
      source->set_manufacturer_id(*manufacturer);
    }
    if (auto model = ReadTrimmedFile(dir.Append("model_name"))) {
      source->set_model_id(*model);
    }

    if (src_type ==
            power_manager::PowerSupplyProperties_PowerSource_Type_MAINS ||
        src_type ==
            power_manager::PowerSupplyProperties_PowerSource_Type_USB_C) {
      any_ac_online = true;
      props.set_external_power_source_id(src_id);
    } else {
      any_usb_online = true;
      if (!props.has_external_power_source_id()) {
        props.set_external_power_source_id(src_id);
      }
    }
  }

  if (any_ac_online || (!any_battery && !any_usb_online)) {
    props.set_external_power(
        power_manager::PowerSupplyProperties_ExternalPower_AC);
  } else if (any_usb_online) {
    props.set_external_power(
        power_manager::PowerSupplyProperties_ExternalPower_USB);
  }

  if (!any_battery) {
    return props;
  }

  double percent = 100.0;
  if (total_energy_full_uwh > 0.0) {
    percent = (total_energy_now_uwh * 100.0) / total_energy_full_uwh;
  } else if (fallback_capacity_count > 0) {
    percent = fallback_capacity_sum / fallback_capacity_count;
  }
  percent = std::clamp(percent, 0.0, 100.0);
  props.set_battery_percent(percent);

  if (any_charging) {
    props.set_battery_state(
        power_manager::PowerSupplyProperties_BatteryState_CHARGING);
    if (total_power_uw > 1e3 && total_energy_full_uwh > total_energy_now_uwh) {
      const double hours =
          (total_energy_full_uwh - total_energy_now_uwh) / total_power_uw;
      props.set_battery_time_to_full_sec(static_cast<int64_t>(hours * 3600.0));
      props.set_battery_discharge_rate(-(total_power_uw / 1e6));
    } else {
      props.set_battery_time_to_full_sec(0);
    }
    props.set_battery_time_to_empty_sec(0);
  } else if (any_discharging) {
    props.set_battery_state(
        power_manager::PowerSupplyProperties_BatteryState_DISCHARGING);
    if (total_power_uw > 1e3 && total_energy_now_uwh > 0.0) {
      const double hours = total_energy_now_uwh / total_power_uw;
      props.set_battery_time_to_empty_sec(static_cast<int64_t>(hours * 3600.0));
      props.set_battery_discharge_rate(total_power_uw / 1e6);
    } else {
      props.set_battery_time_to_empty_sec(0);
    }
    props.set_battery_time_to_full_sec(0);
  } else if (all_full || percent >= 99.0) {
    props.set_battery_state(
        power_manager::PowerSupplyProperties_BatteryState_FULL);
    props.set_battery_time_to_full_sec(0);
    props.set_battery_time_to_empty_sec(0);
  } else {
    props.set_battery_state(
        power_manager::PowerSupplyProperties_BatteryState_DISCHARGING);
    props.set_battery_time_to_empty_sec(0);
    props.set_battery_time_to_full_sec(0);
  }

  return props;
}

}  // namespace

AmeliaPowerManagerClient::AmeliaPowerManagerClient() {
  SyncBacklightFromSysfs();
  RefreshPowerSupply(/*force_notify=*/true);
  if (EnsureSystemBus()) {
    dbus::ObjectProxy* proxy = system_bus_->GetObjectProxy(
        "org.freedesktop.login1",
        dbus::ObjectPath("/org/freedesktop/login1"));
    proxy->WaitForServiceToBeAvailable(base::BindOnce(
        [](base::WeakPtr<AmeliaPowerManagerClient> client, bool available) {
          if (client) {
            SetProviderState(kPower, available ? kReady : kUnavailable);
          }
        },
        weak_ptr_factory_.GetWeakPtr()));
  } else {
    SetProviderState(kPower, kUnavailable);
  }
  poll_timer_.Start(FROM_HERE, kPowerPollInterval,
                    base::BindRepeating(
                        &AmeliaPowerManagerClient::RefreshPowerSupply,
                        weak_ptr_factory_.GetWeakPtr(), /*force_notify=*/false));
}

AmeliaPowerManagerClient::~AmeliaPowerManagerClient() {
  poll_timer_.Stop();
  if (system_bus_) {
    system_bus_->ShutdownOnDBusThreadAndBlock();
    system_bus_.reset();
  }
  dbus_thread_.reset();
}

void AmeliaPowerManagerClient::DecreaseScreenBrightness(bool allow_off) {
  const double floor_percent = allow_off ? 0.0 : kBrightnessStepPercent;
  const double target = std::max(floor_percent,
                                 current_brightness_percent_ -
                                     kBrightnessStepPercent);
  power_manager::SetBacklightBrightnessRequest request;
  request.set_percent(target);
  request.set_transition(
      power_manager::SetBacklightBrightnessRequest_Transition_FAST);
  request.set_cause(
      power_manager::SetBacklightBrightnessRequest_Cause_USER_REQUEST);
  SetScreenBrightness(request);
}

void AmeliaPowerManagerClient::IncreaseScreenBrightness() {
  const double target =
      std::min(100.0, current_brightness_percent_ + kBrightnessStepPercent);
  power_manager::SetBacklightBrightnessRequest request;
  request.set_percent(target);
  request.set_transition(
      power_manager::SetBacklightBrightnessRequest_Transition_FAST);
  request.set_cause(
      power_manager::SetBacklightBrightnessRequest_Cause_USER_REQUEST);
  SetScreenBrightness(request);
}

void AmeliaPowerManagerClient::SetScreenBrightness(
    const power_manager::SetBacklightBrightnessRequest& request) {
  const double clamped = std::clamp(request.percent(), 0.0, 100.0);
  current_brightness_percent_ = clamped;
  ApplyBacklightPercent(clamped);

  power_manager::SetBacklightBrightnessRequest normalized = request;
  normalized.set_percent(clamped);
  FakePowerManagerClient::SetScreenBrightness(normalized);
}

void AmeliaPowerManagerClient::RequestStatusUpdate() {
  RefreshPowerSupply(/*force_notify=*/false);
  FakePowerManagerClient::RequestStatusUpdate();
}

void AmeliaPowerManagerClient::RequestSuspend(
    std::optional<uint64_t> wakeup_count,
    int32_t duration_secs,
    power_manager::RequestSuspendFlavor flavor) {
  FakePowerManagerClient::RequestSuspend(wakeup_count, duration_secs, flavor);
  ash::amelia::AmeliaSessionLock* session_lock =
      ash::amelia::AmeliaSessionLock::GetActiveInstance();
  if (session_lock && session_lock->host_session()) {
    session_lock->RequestSuspend();
    return;
  }
  CallLogindManagerMethod("Suspend", false);
}

void AmeliaPowerManagerClient::RequestRestart(
    power_manager::RequestRestartReason reason,
    const std::string& description) {
  FakePowerManagerClient::RequestRestart(reason, description);
  CallLogindManagerMethod("Reboot", /*interactive=*/false);
}

void AmeliaPowerManagerClient::RequestShutdown(
    power_manager::RequestShutdownReason reason,
    const std::string& description) {
  FakePowerManagerClient::RequestShutdown(reason, description);
  CallLogindManagerMethod("PowerOff", /*interactive=*/false);
}

void AmeliaPowerManagerClient::RefreshPowerSupply(bool force_notify) {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce([]() { return BuildPowerPropertiesFromSysfs(); }),
      base::BindOnce(
          [](base::WeakPtr<AmeliaPowerManagerClient> client,
             bool force_notify,
             power_manager::PowerSupplyProperties props) {
            if (!client) {
              return;
            }
            std::string serialized;
            const bool serialized_ok = props.SerializeToString(&serialized);
            if (force_notify ||
                (serialized_ok && serialized != client->last_serialized_props_)) {
              if (serialized_ok) {
                client->last_serialized_props_ = std::move(serialized);
              }
              client->UpdatePowerProperties(std::move(props));
            }
          },
          weak_ptr_factory_.GetWeakPtr(), force_notify));
}

void AmeliaPowerManagerClient::SyncBacklightFromSysfs() {
  const double fallback_percent = current_brightness_percent_;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](double fallback_percent) {
            std::pair<std::optional<BacklightDevice>, double> result{
                std::nullopt, fallback_percent};
            if (!base::DirectoryExists(base::FilePath(kBacklightDir))) {
              return result;
            }
            int best_priority = -1;
            base::FileEnumerator enumerator(
                base::FilePath(kBacklightDir), false,
                base::FileEnumerator::DIRECTORIES);
            for (base::FilePath dir = enumerator.Next(); !dir.empty();
                 dir = enumerator.Next()) {
              auto max_val = ReadInt64File(dir.Append("max_brightness"));
              if (!max_val || *max_val <= 0) {
                continue;
              }
              const std::string type =
                  ReadTrimmedFile(dir.Append("type")).value_or(std::string());
              const int prio = BacklightPriority(type);
              if (prio > best_priority) {
                best_priority = prio;
                result.first =
                    BacklightDevice{dir, dir.BaseName().value(), *max_val};
              }
            }
            if (result.first) {
              auto cur_val = ReadInt64File(
                  result.first->dir.Append("actual_brightness"));
              if (!cur_val) {
                cur_val = ReadInt64File(result.first->dir.Append("brightness"));
              }
              if (cur_val) {
                result.second = std::clamp(
                    (static_cast<double>(*cur_val) * 100.0) /
                        static_cast<double>(result.first->max_brightness),
                    0.0, 100.0);
              }
            }
            return result;
          },
          fallback_percent),
      base::BindOnce(
          [](base::WeakPtr<AmeliaPowerManagerClient> client,
             std::pair<std::optional<BacklightDevice>, double> result) {
            if (!client) {
              return;
            }
            client->backlight_ = std::move(result.first);
            client->current_brightness_percent_ = result.second;
            client->set_screen_brightness_percent(result.second);
          },
          weak_ptr_factory_.GetWeakPtr()));
}

void AmeliaPowerManagerClient::ApplyBacklightPercent(double percent) {
  if (!backlight_ || backlight_->max_brightness <= 0) {
    return;
  }
  int64_t raw = std::llround((percent * backlight_->max_brightness) / 100.0);
  raw = std::clamp<int64_t>(raw, 0, backlight_->max_brightness);
  if (percent >= 1.0 && raw == 0) {
    raw = 1;
  }
  base::FilePath brightness_path = backlight_->dir.Append("brightness");
  std::string raw_text = base::NumberToString(raw);
  const std::string device_name = backlight_->name;
  const uint32_t raw_brightness = static_cast<uint32_t>(raw);
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](base::FilePath path, std::string text) {
            return base::WriteFile(path, text);
          },
          std::move(brightness_path), std::move(raw_text)),
      base::BindOnce(
          [](base::WeakPtr<AmeliaPowerManagerClient> client,
             std::string name, uint32_t raw, bool written) {
            if (client && !written) {
              client->CallLogindSetBrightness(name, raw);
            }
          },
          weak_ptr_factory_.GetWeakPtr(), std::move(device_name),
          raw_brightness));
}

bool AmeliaPowerManagerClient::EnsureSystemBus() {
  if (system_bus_) {
    return true;
  }
  if (!dbus_thread_) {
    dbus_thread_ = std::make_unique<base::Thread>("AmeliaPowerDBus");
    if (!dbus_thread_->StartWithOptions(
            base::Thread::Options(base::MessagePumpType::IO, 0))) {
      LOG(WARNING) << "Failed to start D-Bus thread for logind calls.";
      dbus_thread_.reset();
      return false;
    }
  }
  dbus::Bus::Options options;
  options.bus_type = dbus::Bus::SYSTEM;
  options.connection_type = dbus::Bus::PRIVATE;
  options.dbus_task_runner = dbus_thread_->task_runner();
  options.disconnected_callback = base::DoNothing();
  system_bus_ = base::MakeRefCounted<dbus::Bus>(std::move(options));
  return system_bus_ != nullptr;
}

void AmeliaPowerManagerClient::CallLogindManagerMethod(
    const std::string& method_name,
    bool interactive) {
  if (!EnsureSystemBus()) {
    return;
  }
  dbus::ObjectProxy* proxy = system_bus_->GetObjectProxy(
      "org.freedesktop.login1",
      dbus::ObjectPath("/org/freedesktop/login1"));
  dbus::MethodCall method_call("org.freedesktop.login1.Manager", method_name);
  dbus::MessageWriter writer(&method_call);
  writer.AppendBool(interactive);
  proxy->CallMethodWithErrorResponse(
      &method_call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
      base::BindOnce(
          [](base::WeakPtr<AmeliaPowerManagerClient> client,
             const std::string& method, dbus::Response* response,
             dbus::ErrorResponse* error) {
            if (!client) {
              return;
            }
            if (response) {
              SetProviderState(kPower, kReady);
              return;
            }
            if (error) {
              SetProviderState(
                  kPower,
                  ProviderStateFromDBusError(error->GetErrorName()));
            } else {
              SetProviderState(kPower, kFailed);
            }
            LOG(WARNING) << "logind Manager." << method << " failed.";
          },
          weak_ptr_factory_.GetWeakPtr(), method_name));
}

void AmeliaPowerManagerClient::CallLogindSetBrightness(
    const std::string& device_name,
    uint32_t raw_brightness) {
  if (!EnsureSystemBus()) {
    return;
  }
  dbus::ObjectProxy* proxy = system_bus_->GetObjectProxy(
      "org.freedesktop.login1",
      dbus::ObjectPath("/org/freedesktop/login1/session/auto"));
  dbus::MethodCall method_call("org.freedesktop.login1.Session",
                               "SetBrightness");
  dbus::MessageWriter writer(&method_call);
  writer.AppendString("backlight");
  writer.AppendString(device_name);
  writer.AppendUint32(raw_brightness);
  proxy->CallMethodWithErrorResponse(
      &method_call, dbus::ObjectProxy::TIMEOUT_USE_DEFAULT,
      base::BindOnce(
          [](base::WeakPtr<AmeliaPowerManagerClient> client,
             dbus::Response* response, dbus::ErrorResponse* error) {
            if (!client) {
              return;
            }
            if (response) {
              SetProviderState(kPower, kReady);
              return;
            }
            if (error) {
              SetProviderState(
                  kPower,
                  ProviderStateFromDBusError(error->GetErrorName()));
            } else {
              SetProviderState(kPower, kFailed);
            }
            VLOG(1) << "logind Session.SetBrightness failed or unavailable.";
          },
          weak_ptr_factory_.GetWeakPtr()));
}

}  // namespace ash::amelia
