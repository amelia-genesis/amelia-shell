// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_AUDIO_CLIENT_H_
#define ASH_AMELIA_SHELL_AMELIA_AUDIO_CLIENT_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/containers/flat_map.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "chromeos/ash/components/dbus/audio/fake_cras_audio_client.h"

namespace ash::amelia {

// In-process CrasAudioClient backed by libpulse (PulseAudio / pipewire-pulse).
// Connects asynchronously so headless environments without a sound daemon still
// start cleanly with zero UI-thread blocking.
class AmeliaCrasAudioClient final : public ash::FakeCrasAudioClient {
 public:
  struct PulseNodeRecord {
    PulseNodeRecord();
    PulseNodeRecord(const PulseNodeRecord&);
    PulseNodeRecord& operator=(const PulseNodeRecord&);
    PulseNodeRecord(PulseNodeRecord&&);
    PulseNodeRecord& operator=(PulseNodeRecord&&);
    ~PulseNodeRecord();

    uint64_t id = 0;
    bool is_input = false;
    std::string pa_name;
    std::string description;
    std::string type;
    uint32_t channels = 2;
    bool active = false;
    int volume_percent = 75;
    bool muted = false;
  };

  struct PulseSnapshot {
    PulseSnapshot();
    PulseSnapshot(const PulseSnapshot&);
    PulseSnapshot& operator=(const PulseSnapshot&);
    PulseSnapshot(PulseSnapshot&&);
    PulseSnapshot& operator=(PulseSnapshot&&);
    ~PulseSnapshot();

    std::vector<PulseNodeRecord> nodes;
    std::string default_sink_name;
    std::string default_source_name;
  };

  struct PulseState;

  AmeliaCrasAudioClient();
  AmeliaCrasAudioClient(const AmeliaCrasAudioClient&) = delete;
  AmeliaCrasAudioClient& operator=(const AmeliaCrasAudioClient&) = delete;
  ~AmeliaCrasAudioClient() override;

  // ash::CrasAudioClient:
  void GetVolumeState(
      chromeos::DBusMethodCallback<VolumeState> callback) override;
  void SetOutputNodeVolume(uint64_t node_id, int32_t volume) override;
  void SetOutputUserMute(bool mute_on) override;
  void SetInputNodeGain(uint64_t node_id, int32_t gain) override;
  void SetInputMute(bool mute_on) override;
  void SetActiveOutputNode(uint64_t node_id) override;
  void SetActiveInputNode(uint64_t node_id) override;

  // Invoked on the UI task runner from PulseState mainloop callbacks.
  void ApplyPulseSnapshot(PulseSnapshot snapshot);
  void OnPulseDisconnected();

 private:
  struct NodeMeta {
    std::string pa_name;
    uint32_t channels = 2;
    bool is_input = false;
  };

  void TryConnectPulse();
  void ShutdownPulse();
  void ScheduleReconnect();
  void PushInitialOutputMute(bool mute_on);
  void PushInitialInputMute(bool mute_on);

  std::unique_ptr<PulseState> pulse_;
  base::OneShotTimer reconnect_timer_;
  int reconnect_attempts_ = 0;

  VolumeState volume_state_;
  base::flat_map<uint64_t, NodeMeta> node_meta_;
  std::string active_sink_name_;
  std::string active_source_name_;

  bool has_pulse_snapshot_ = false;
  bool initial_output_vol_synced_ = false;
  bool initial_output_mute_synced_ = false;
  bool initial_input_gain_synced_ = false;
  bool initial_input_mute_synced_ = false;

  int pulse_output_volume_ = 75;
  bool pulse_output_mute_ = false;
  int pulse_input_gain_ = 50;
  bool pulse_input_mute_ = false;

  base::WeakPtrFactory<AmeliaCrasAudioClient> weak_ptr_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_AUDIO_CLIENT_H_
