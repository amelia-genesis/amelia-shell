// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_audio_client.h"
#include "ash/amelia_shell/amelia_platform_status.h"

#include <pulse/pulseaudio.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"

namespace ash::amelia {
namespace {

constexpr uint64_t kSinkIdBase = 0x100000000ULL;
constexpr uint64_t kSourceIdBase = 0x200000000ULL;

std::string ClassifyDeviceType(bool is_input,
                               std::string_view name,
                               std::string_view desc) {
  std::string combined;
  combined.reserve(name.size() + desc.size() + 1);
  combined.append(name);
  combined.push_back(' ');
  combined.append(desc);
  std::string lower = base::ToLowerASCII(combined);

  if (lower.find("bluez") != std::string::npos ||
      lower.find("bluetooth") != std::string::npos) {
    return "BLUETOOTH";
  }
  if (lower.find("hdmi") != std::string::npos ||
      lower.find("displayport") != std::string::npos) {
    return is_input ? "MIC" : "HDMI";
  }
  if (lower.find("headphone") != std::string::npos ||
      lower.find("headset") != std::string::npos) {
    return is_input ? "MIC" : "HEADPHONE";
  }
  if (lower.find("usb") != std::string::npos) {
    return "USB";
  }
  if (is_input) {
    if (lower.find("internal") != std::string::npos ||
        lower.find("analog") != std::string::npos) {
      return "INTERNAL_MIC";
    }
    return "MIC";
  }
  return "INTERNAL_SPEAKER";
}

int VolumeToPercent(const pa_cvolume& cv) {
  const double avg = static_cast<double>(pa_cvolume_avg(&cv));
  const int pct =
      static_cast<int>(std::lround((avg * 100.0) / PA_VOLUME_NORM));
  return std::clamp(pct, 0, 100);
}

bool NodesEqual(const AudioNodeList& a, const AudioNodeList& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].id != b[i].id || a[i].is_input != b[i].is_input ||
        a[i].active != b[i].active || a[i].device_name != b[i].device_name ||
        a[i].type != b[i].type) {
      return false;
    }
  }
  return true;
}

}  // namespace

AmeliaCrasAudioClient::PulseNodeRecord::PulseNodeRecord() = default;
AmeliaCrasAudioClient::PulseNodeRecord::PulseNodeRecord(
    const PulseNodeRecord&) = default;
AmeliaCrasAudioClient::PulseNodeRecord&
AmeliaCrasAudioClient::PulseNodeRecord::operator=(const PulseNodeRecord&) =
    default;
AmeliaCrasAudioClient::PulseNodeRecord::PulseNodeRecord(PulseNodeRecord&&) =
    default;
AmeliaCrasAudioClient::PulseNodeRecord&
AmeliaCrasAudioClient::PulseNodeRecord::operator=(PulseNodeRecord&&) = default;
AmeliaCrasAudioClient::PulseNodeRecord::~PulseNodeRecord() = default;

AmeliaCrasAudioClient::PulseSnapshot::PulseSnapshot() = default;
AmeliaCrasAudioClient::PulseSnapshot::PulseSnapshot(const PulseSnapshot&) =
    default;
AmeliaCrasAudioClient::PulseSnapshot&
AmeliaCrasAudioClient::PulseSnapshot::operator=(const PulseSnapshot&) = default;
AmeliaCrasAudioClient::PulseSnapshot::PulseSnapshot(PulseSnapshot&&) = default;
AmeliaCrasAudioClient::PulseSnapshot&
AmeliaCrasAudioClient::PulseSnapshot::operator=(PulseSnapshot&&) = default;
AmeliaCrasAudioClient::PulseSnapshot::~PulseSnapshot() = default;

struct AmeliaCrasAudioClient::PulseState {
  scoped_refptr<base::SequencedTaskRunner> ui_task_runner;
  base::WeakPtr<AmeliaCrasAudioClient> client;
  pa_threaded_mainloop* mainloop = nullptr;
  pa_context* context = nullptr;

  bool refresh_in_flight = false;
  bool refresh_queued = false;
  PulseSnapshot building;
};

namespace {

void StartRefreshOnPulseThread(AmeliaCrasAudioClient::PulseState* state);

void FinishRefreshOnPulseThread(AmeliaCrasAudioClient::PulseState* state) {
  AmeliaCrasAudioClient::PulseSnapshot snapshot = std::move(state->building);
  state->building = AmeliaCrasAudioClient::PulseSnapshot();
  state->refresh_in_flight = false;

  state->ui_task_runner->PostTask(
      FROM_HERE, base::BindOnce(&AmeliaCrasAudioClient::ApplyPulseSnapshot,
                                state->client, std::move(snapshot)));

  if (state->refresh_queued && state->context &&
      pa_context_get_state(state->context) == PA_CONTEXT_READY) {
    StartRefreshOnPulseThread(state);
  }
}

void OnSourceInfoList(pa_context* /*context*/,
                      const pa_source_info* info,
                      int eol,
                      void* userdata) {
  auto* state = static_cast<AmeliaCrasAudioClient::PulseState*>(userdata);
  if (!state || !state->context) {
    return;
  }
  if (eol) {
    FinishRefreshOnPulseThread(state);
    return;
  }
  if (!info || info->monitor_of_sink != PA_INVALID_INDEX) {
    return;
  }
  AmeliaCrasAudioClient::PulseNodeRecord rec;
  rec.id = kSourceIdBase + info->index;
  rec.is_input = true;
  rec.pa_name = info->name ? info->name : "";
  rec.description = info->description ? info->description : rec.pa_name;
  rec.type = ClassifyDeviceType(/*is_input=*/true, rec.pa_name, rec.description);
  rec.channels = std::clamp<uint32_t>(info->volume.channels, 1, PA_CHANNELS_MAX);
  rec.active = (!state->building.default_source_name.empty() &&
                rec.pa_name == state->building.default_source_name);
  rec.volume_percent = VolumeToPercent(info->volume);
  rec.muted = info->mute != 0;
  state->building.nodes.push_back(std::move(rec));
}

void OnSinkInfoList(pa_context* context,
                    const pa_sink_info* info,
                    int eol,
                    void* userdata) {
  auto* state = static_cast<AmeliaCrasAudioClient::PulseState*>(userdata);
  if (!state || !state->context) {
    return;
  }
  if (eol) {
    pa_operation* op =
        pa_context_get_source_info_list(context, &OnSourceInfoList, state);
    if (op) {
      pa_operation_unref(op);
    } else {
      FinishRefreshOnPulseThread(state);
    }
    return;
  }
  if (!info) {
    return;
  }
  AmeliaCrasAudioClient::PulseNodeRecord rec;
  rec.id = kSinkIdBase + info->index;
  rec.is_input = false;
  rec.pa_name = info->name ? info->name : "";
  rec.description = info->description ? info->description : rec.pa_name;
  rec.type =
      ClassifyDeviceType(/*is_input=*/false, rec.pa_name, rec.description);
  rec.channels = std::clamp<uint32_t>(info->volume.channels, 1, PA_CHANNELS_MAX);
  rec.active = (!state->building.default_sink_name.empty() &&
                rec.pa_name == state->building.default_sink_name);
  rec.volume_percent = VolumeToPercent(info->volume);
  rec.muted = info->mute != 0;
  state->building.nodes.push_back(std::move(rec));
}

void OnServerInfo(pa_context* context,
                  const pa_server_info* info,
                  void* userdata) {
  auto* state = static_cast<AmeliaCrasAudioClient::PulseState*>(userdata);
  if (!state || !state->context) {
    return;
  }
  if (info) {
    if (info->default_sink_name) {
      state->building.default_sink_name = info->default_sink_name;
    }
    if (info->default_source_name) {
      state->building.default_source_name = info->default_source_name;
    }
  }
  pa_operation* op =
      pa_context_get_sink_info_list(context, &OnSinkInfoList, state);
  if (op) {
    pa_operation_unref(op);
  } else {
    FinishRefreshOnPulseThread(state);
  }
}

void StartRefreshOnPulseThread(AmeliaCrasAudioClient::PulseState* state) {
  if (!state || !state->context) {
    return;
  }
  if (state->refresh_in_flight) {
    state->refresh_queued = true;
    return;
  }
  state->refresh_in_flight = true;
  state->refresh_queued = false;
  state->building = AmeliaCrasAudioClient::PulseSnapshot();

  pa_operation* op =
      pa_context_get_server_info(state->context, &OnServerInfo, state);
  if (op) {
    pa_operation_unref(op);
  } else {
    state->refresh_in_flight = false;
  }
}

void OnPulseSubscribeEvent(pa_context* /*context*/,
                           pa_subscription_event_type_t type,
                           uint32_t /*index*/,
                           void* userdata) {
  auto* state = static_cast<AmeliaCrasAudioClient::PulseState*>(userdata);
  if (!state || !state->context) {
    return;
  }
  const unsigned facility = type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
  if (facility == PA_SUBSCRIPTION_EVENT_SINK ||
      facility == PA_SUBSCRIPTION_EVENT_SOURCE ||
      facility == PA_SUBSCRIPTION_EVENT_SERVER) {
    StartRefreshOnPulseThread(state);
  }
}

void OnPulseContextState(pa_context* context, void* userdata) {
  auto* state = static_cast<AmeliaCrasAudioClient::PulseState*>(userdata);
  if (!state) {
    return;
  }
  const pa_context_state_t ctx_state = pa_context_get_state(context);
  if (ctx_state == PA_CONTEXT_READY) {
    SetProviderState(kAudio, kReady);
    pa_context_set_subscribe_callback(context, &OnPulseSubscribeEvent, state);
    pa_operation* sub = pa_context_subscribe(
        context,
        static_cast<pa_subscription_mask_t>(PA_SUBSCRIPTION_MASK_SINK |
                                            PA_SUBSCRIPTION_MASK_SOURCE |
                                            PA_SUBSCRIPTION_MASK_SERVER),
        nullptr, nullptr);
    if (sub) {
      pa_operation_unref(sub);
    }
    StartRefreshOnPulseThread(state);
  } else if (ctx_state == PA_CONTEXT_FAILED ||
             ctx_state == PA_CONTEXT_TERMINATED) {
    ProviderState state_kind = ProviderStateFromErrorText(
        pa_strerror(pa_context_errno(context)));
    if (state_kind == kFailed) {
      state_kind = kUnavailable;
    }
    SetProviderState(kAudio, state_kind);
    state->ui_task_runner->PostTask(
        FROM_HERE, base::BindOnce(&AmeliaCrasAudioClient::OnPulseDisconnected,
                                  state->client));
  }
}

}  // namespace

AmeliaCrasAudioClient::AmeliaCrasAudioClient() {
  volume_state_.output_volume = 75;
  volume_state_.input_gain = 50;
  volume_state_.output_user_mute = false;
  volume_state_.output_system_mute = false;
  volume_state_.input_mute = false;

  TryConnectPulse();
}

AmeliaCrasAudioClient::~AmeliaCrasAudioClient() {
  reconnect_timer_.Stop();
  weak_ptr_factory_.InvalidateWeakPtrs();
  ShutdownPulse();
}

void AmeliaCrasAudioClient::GetVolumeState(
    chromeos::DBusMethodCallback<VolumeState> callback) {
  std::move(callback).Run(volume_state_);
}

void AmeliaCrasAudioClient::SetOutputNodeVolume(uint64_t node_id,
                                                int32_t volume) {
  const int32_t clamped = std::clamp(volume, 0, 100);
  if (has_pulse_snapshot_ && !initial_output_vol_synced_) {
    initial_output_vol_synced_ = true;
    if (clamped != pulse_output_volume_) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              &FakeCrasAudioClient::NotifyOutputNodeVolumeChangedForTesting,
              weak_ptr_factory_.GetWeakPtr(), node_id, pulse_output_volume_));
      return;
    }
  }

  volume_state_.output_volume = clamped;
  pulse_output_volume_ = clamped;

  std::string sink_name = active_sink_name_;
  uint32_t channels = 2;
  if (auto it = node_meta_.find(node_id);
      it != node_meta_.end() && !it->second.is_input) {
    sink_name = it->second.pa_name;
    channels = it->second.channels;
  }

  if (pulse_ && pulse_->mainloop && !sink_name.empty()) {
    pa_threaded_mainloop_lock(pulse_->mainloop);
    if (pulse_->context &&
        pa_context_get_state(pulse_->context) == PA_CONTEXT_READY) {
      pa_cvolume cv;
      const pa_volume_t pa_vol = static_cast<pa_volume_t>(
          std::llround((static_cast<double>(clamped) * PA_VOLUME_NORM) /
                       100.0));
      pa_cvolume_set(&cv, channels, pa_vol);
      pa_operation* op = pa_context_set_sink_volume_by_name(
          pulse_->context, sink_name.c_str(), &cv, nullptr, nullptr);
      if (op) {
        pa_operation_unref(op);
      }
    }
    pa_threaded_mainloop_unlock(pulse_->mainloop);
  }

  FakeCrasAudioClient::SetOutputNodeVolume(node_id, clamped);
}

void AmeliaCrasAudioClient::SetOutputUserMute(bool mute_on) {
  if (has_pulse_snapshot_ && !initial_output_mute_synced_) {
    initial_output_mute_synced_ = true;
    if (mute_on != pulse_output_mute_) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&AmeliaCrasAudioClient::PushInitialOutputMute,
                         weak_ptr_factory_.GetWeakPtr(), pulse_output_mute_));
      return;
    }
  }

  volume_state_.output_user_mute = mute_on;
  pulse_output_mute_ = mute_on;

  if (pulse_ && pulse_->mainloop && !active_sink_name_.empty()) {
    pa_threaded_mainloop_lock(pulse_->mainloop);
    if (pulse_->context &&
        pa_context_get_state(pulse_->context) == PA_CONTEXT_READY) {
      pa_operation* op = pa_context_set_sink_mute_by_name(
          pulse_->context, active_sink_name_.c_str(), mute_on ? 1 : 0, nullptr,
          nullptr);
      if (op) {
        pa_operation_unref(op);
      }
    }
    pa_threaded_mainloop_unlock(pulse_->mainloop);
  }

  FakeCrasAudioClient::SetOutputUserMute(mute_on);
}

void AmeliaCrasAudioClient::SetInputNodeGain(uint64_t node_id, int32_t gain) {
  const int32_t clamped = std::clamp(gain, 0, 100);
  if (has_pulse_snapshot_ && !initial_input_gain_synced_) {
    initial_input_gain_synced_ = true;
    if (clamped != pulse_input_gain_) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(
              &FakeCrasAudioClient::NotifyInputNodeGainChangedForTesting,
              weak_ptr_factory_.GetWeakPtr(), node_id, pulse_input_gain_));
      return;
    }
  }

  volume_state_.input_gain = clamped;
  pulse_input_gain_ = clamped;

  std::string source_name = active_source_name_;
  uint32_t channels = 1;
  if (auto it = node_meta_.find(node_id);
      it != node_meta_.end() && it->second.is_input) {
    source_name = it->second.pa_name;
    channels = it->second.channels;
  }

  if (pulse_ && pulse_->mainloop && !source_name.empty()) {
    pa_threaded_mainloop_lock(pulse_->mainloop);
    if (pulse_->context &&
        pa_context_get_state(pulse_->context) == PA_CONTEXT_READY) {
      pa_cvolume cv;
      const pa_volume_t pa_vol = static_cast<pa_volume_t>(
          std::llround((static_cast<double>(clamped) * PA_VOLUME_NORM) /
                       100.0));
      pa_cvolume_set(&cv, channels, pa_vol);
      pa_operation* op = pa_context_set_source_volume_by_name(
          pulse_->context, source_name.c_str(), &cv, nullptr, nullptr);
      if (op) {
        pa_operation_unref(op);
      }
    }
    pa_threaded_mainloop_unlock(pulse_->mainloop);
  }

  FakeCrasAudioClient::SetInputNodeGain(node_id, clamped);
}

void AmeliaCrasAudioClient::SetInputMute(bool mute_on) {
  if (has_pulse_snapshot_ && !initial_input_mute_synced_) {
    initial_input_mute_synced_ = true;
    if (mute_on != pulse_input_mute_) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&AmeliaCrasAudioClient::PushInitialInputMute,
                         weak_ptr_factory_.GetWeakPtr(), pulse_input_mute_));
      return;
    }
  }

  volume_state_.input_mute = mute_on;
  pulse_input_mute_ = mute_on;

  if (pulse_ && pulse_->mainloop && !active_source_name_.empty()) {
    pa_threaded_mainloop_lock(pulse_->mainloop);
    if (pulse_->context &&
        pa_context_get_state(pulse_->context) == PA_CONTEXT_READY) {
      pa_operation* op = pa_context_set_source_mute_by_name(
          pulse_->context, active_source_name_.c_str(), mute_on ? 1 : 0,
          nullptr, nullptr);
      if (op) {
        pa_operation_unref(op);
      }
    }
    pa_threaded_mainloop_unlock(pulse_->mainloop);
  }

  FakeCrasAudioClient::SetInputMute(mute_on);
}

void AmeliaCrasAudioClient::SetActiveOutputNode(uint64_t node_id) {
  if (auto it = node_meta_.find(node_id);
      it != node_meta_.end() && !it->second.is_input) {
    active_sink_name_ = it->second.pa_name;
    if (pulse_ && pulse_->mainloop && !active_sink_name_.empty()) {
      pa_threaded_mainloop_lock(pulse_->mainloop);
      if (pulse_->context &&
          pa_context_get_state(pulse_->context) == PA_CONTEXT_READY) {
        pa_operation* op = pa_context_set_default_sink(
            pulse_->context, active_sink_name_.c_str(), nullptr, nullptr);
        if (op) {
          pa_operation_unref(op);
        }
      }
      pa_threaded_mainloop_unlock(pulse_->mainloop);
    }
  }
  FakeCrasAudioClient::SetActiveOutputNode(node_id);
}

void AmeliaCrasAudioClient::SetActiveInputNode(uint64_t node_id) {
  if (auto it = node_meta_.find(node_id);
      it != node_meta_.end() && it->second.is_input) {
    active_source_name_ = it->second.pa_name;
    if (pulse_ && pulse_->mainloop && !active_source_name_.empty()) {
      pa_threaded_mainloop_lock(pulse_->mainloop);
      if (pulse_->context &&
          pa_context_get_state(pulse_->context) == PA_CONTEXT_READY) {
        pa_operation* op = pa_context_set_default_source(
            pulse_->context, active_source_name_.c_str(), nullptr, nullptr);
        if (op) {
          pa_operation_unref(op);
        }
      }
      pa_threaded_mainloop_unlock(pulse_->mainloop);
    }
  }
  FakeCrasAudioClient::SetActiveInputNode(node_id);
}

void AmeliaCrasAudioClient::TryConnectPulse() {
  ShutdownPulse();

  auto state = std::make_unique<PulseState>();
  state->ui_task_runner = base::SingleThreadTaskRunner::GetCurrentDefault();
  state->client = weak_ptr_factory_.GetWeakPtr();

  state->mainloop = pa_threaded_mainloop_new();
  if (!state->mainloop) {
    SetProviderState(kAudio, kFailed);
    return;
  }
  pa_mainloop_api* api = pa_threaded_mainloop_get_api(state->mainloop);
  state->context = pa_context_new(api, "amelia-shell");
  if (!state->context) {
    pa_threaded_mainloop_free(state->mainloop);
    state->mainloop = nullptr;
    SetProviderState(kAudio, kFailed);
    return;
  }

  pa_context_set_state_callback(state->context, &OnPulseContextState,
                                state.get());

  if (pa_context_connect(state->context, nullptr, PA_CONTEXT_NOAUTOSPAWN,
                         nullptr) < 0) {
    const char* error_text =
        pa_strerror(pa_context_errno(state->context));
    VLOG(1) << "PulseAudio/pipewire-pulse not available yet: " << error_text;
    ProviderState connect_state = ProviderStateFromErrorText(error_text);
    if (connect_state == kFailed) {
      connect_state = kUnavailable;
    }
    SetProviderState(kAudio, connect_state);
    pa_context_set_state_callback(state->context, nullptr, nullptr);
    pa_context_unref(state->context);
    pa_threaded_mainloop_free(state->mainloop);
    ScheduleReconnect();
    return;
  }

  if (pa_threaded_mainloop_start(state->mainloop) < 0) {
    SetProviderState(kAudio, kFailed);
    pa_context_set_state_callback(state->context, nullptr, nullptr);
    pa_context_disconnect(state->context);
    pa_context_unref(state->context);
    pa_threaded_mainloop_free(state->mainloop);
    ScheduleReconnect();
    return;
  }

  pulse_ = std::move(state);
}

void AmeliaCrasAudioClient::ShutdownPulse() {
  if (!pulse_) {
    return;
  }
  if (pulse_->mainloop) {
    pa_threaded_mainloop_lock(pulse_->mainloop);
    if (pulse_->context) {
      pa_context_set_state_callback(pulse_->context, nullptr, nullptr);
      pa_context_set_subscribe_callback(pulse_->context, nullptr, nullptr);
      pa_context_disconnect(pulse_->context);
      pa_context_unref(pulse_->context);
      pulse_->context = nullptr;
    }
    pa_threaded_mainloop_unlock(pulse_->mainloop);
    pa_threaded_mainloop_stop(pulse_->mainloop);
    pa_threaded_mainloop_free(pulse_->mainloop);
    pulse_->mainloop = nullptr;
  }
  pulse_.reset();
}

void AmeliaCrasAudioClient::ScheduleReconnect() {
  const base::TimeDelta delay =
      AudioReconnectPolicy::DelayForAttempt(reconnect_attempts_);
  if (reconnect_attempts_ < 1000) {
    ++reconnect_attempts_;
  }
  reconnect_timer_.Start(FROM_HERE, delay,
                         base::BindOnce(&AmeliaCrasAudioClient::TryConnectPulse,
                                        weak_ptr_factory_.GetWeakPtr()));
}

void AmeliaCrasAudioClient::ApplyPulseSnapshot(PulseSnapshot snapshot) {
  SetProviderState(kAudio, kReady);
  reconnect_attempts_ = 0;
  if (snapshot.nodes.empty()) {
    return;
  }

  bool any_active_output = false;
  bool any_active_input = false;
  for (const auto& r : snapshot.nodes) {
    if (!r.is_input && r.active) {
      any_active_output = true;
    } else if (r.is_input && r.active) {
      any_active_input = true;
    }
  }

  AudioNodeList nodes;
  node_meta_.clear();
  uint64_t active_out_id = 0;
  uint64_t active_in_id = 0;
  int next_out_vol = pulse_output_volume_;
  bool next_out_mute = pulse_output_mute_;
  int next_in_gain = pulse_input_gain_;
  bool next_in_mute = pulse_input_mute_;

  for (const auto& rec : snapshot.nodes) {
    bool is_active = rec.active;
    if (!rec.is_input && !any_active_output) {
      is_active = true;
      any_active_output = true;
    } else if (rec.is_input && !any_active_input) {
      is_active = true;
      any_active_input = true;
    }

    AudioNode node;
    node.is_input = rec.is_input;
    node.id = rec.id;
    node.stable_device_id_v1 = rec.id;
    node.max_supported_channels = rec.channels;
    node.audio_effect = rec.is_input ? 1u : 0u;
    node.device_name = rec.description;
    node.type = rec.type;
    node.name = rec.description;
    node.active = is_active;
    node.number_of_volume_steps = rec.is_input ? 0 : 25;
    nodes.push_back(node);

    node_meta_[rec.id] = NodeMeta{rec.pa_name, rec.channels, rec.is_input};

    if (is_active && !rec.is_input) {
      active_out_id = rec.id;
      active_sink_name_ = rec.pa_name;
      next_out_vol = rec.volume_percent;
      next_out_mute = rec.muted;
    } else if (is_active && rec.is_input) {
      active_in_id = rec.id;
      active_source_name_ = rec.pa_name;
      next_in_gain = rec.volume_percent;
      next_in_mute = rec.muted;
    }
  }

  const bool was_connected = has_pulse_snapshot_;
  has_pulse_snapshot_ = true;
  pulse_output_volume_ = next_out_vol;
  pulse_output_mute_ = next_out_mute;
  pulse_input_gain_ = next_in_gain;
  pulse_input_mute_ = next_in_mute;

  const bool nodes_changed = !was_connected || !NodesEqual(node_list(), nodes);
  if (nodes_changed) {
    initial_output_vol_synced_ = false;
    initial_output_mute_synced_ = false;
    initial_input_gain_synced_ = false;
    initial_input_mute_synced_ = false;
    SetAudioNodesAndNotifyObserversForTesting(nodes);
  }

  if (active_out_id != 0) {
    if (!was_connected || next_out_vol != volume_state_.output_volume) {
      volume_state_.output_volume = next_out_vol;
      NotifyOutputNodeVolumeChangedForTesting(active_out_id, next_out_vol);
    }
    if (!was_connected || next_out_mute != volume_state_.output_user_mute) {
      volume_state_.output_user_mute = next_out_mute;
      FakeCrasAudioClient::SetOutputUserMute(next_out_mute);
    }
  }
  if (active_in_id != 0) {
    if (!was_connected || next_in_gain != volume_state_.input_gain) {
      volume_state_.input_gain = next_in_gain;
      NotifyInputNodeGainChangedForTesting(active_in_id, next_in_gain);
    }
    if (!was_connected || next_in_mute != volume_state_.input_mute) {
      volume_state_.input_mute = next_in_mute;
      FakeCrasAudioClient::SetInputMute(next_in_mute);
    }
  }
}

void AmeliaCrasAudioClient::OnPulseDisconnected() {
  ShutdownPulse();
  if (GetProviderState(kAudio) == kReady) {
    SetProviderState(kAudio, kUnavailable);
  }
  ScheduleReconnect();
}

void AmeliaCrasAudioClient::PushInitialOutputMute(bool mute_on) {
  volume_state_.output_user_mute = mute_on;
  FakeCrasAudioClient::SetOutputUserMute(mute_on);
}

void AmeliaCrasAudioClient::PushInitialInputMute(bool mute_on) {
  volume_state_.input_mute = mute_on;
  FakeCrasAudioClient::SetInputMute(mute_on);
}

}  // namespace ash::amelia
