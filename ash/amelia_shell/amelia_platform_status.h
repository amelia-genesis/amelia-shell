#ifndef ASH_AMELIA_SHELL_AMELIA_PLATFORM_STATUS_H_
#define ASH_AMELIA_SHELL_AMELIA_PLATFORM_STATUS_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/time/time.h"

namespace ash::amelia {

enum ProviderKind { kNetwork, kAudio, kPower };

enum ProviderState { kReady, kUnavailable, kPermissionDenied, kFailed };

struct PlatformStatus {
  PlatformStatus();
  std::map<ProviderKind, ProviderState> providers;
  ProviderState Get(ProviderKind kind) const;
  void Set(ProviderKind kind, ProviderState state);
};

void SetProviderState(ProviderKind kind, ProviderState state);
ProviderState GetProviderState(ProviderKind kind);
PlatformStatus GetPlatformStatus();

struct CommandResult {
  int exit_code = -1;
  bool timed_out = false;
  std::string output;
  int pid = -1;
};

using CommandCallback = base::OnceCallback<void(CommandResult)>;

constexpr int kBoundedCommandDeadlineSeconds = 5;
constexpr int kInteractiveCommandDeadlineSeconds = 120;
base::TimeDelta GetBoundedCommandDeadline();

CommandResult RunBoundedCommandBlocking(const std::vector<std::string>& argv,
                                        base::TimeDelta deadline,
                                        bool include_stderr = true);
CommandResult RunInteractiveCommandBlocking(
    const std::vector<std::string>& argv,
    base::TimeDelta deadline,
    bool include_stderr = true);
void RunBoundedCommand(const std::vector<std::string>& argv,
                       CommandCallback callback);
void RunBoundedCommand(const std::vector<std::string>& argv,
                       base::TimeDelta deadline,
                       CommandCallback callback);

ProviderState ProviderStateFromCommandResult(const CommandResult& result);
ProviderState ProviderStateFromNmcliResult(const CommandResult& result);
ProviderState ProviderStateFromCommandResult(int exit_code,
                                             std::string_view output,
                                             bool timed_out);
ProviderState ProviderStateFromErrorText(std::string_view error_text);
ProviderState ProviderStateFromDBusError(std::string_view error_name);

std::string ProviderStateLabel(ProviderKind kind, ProviderState state);
std::string AudioProbeFailureLabel(const CommandResult& result);

std::vector<std::string> SplitNmcliTerseFields(std::string_view line);

struct NmcliWifiNetwork {
  std::string ssid;
  std::string security;
  std::string device;
  std::string bssid;
  int signal = 0;
  int frequency = 0;
  bool active = false;
};

std::vector<NmcliWifiNetwork> ParseNmcliWifiList(std::string_view output);

class AudioReconnectPolicy {
 public:
  static constexpr int kInitialDelaySeconds = 1;
  static constexpr int kMaxDelaySeconds = 15;
  AudioReconnectPolicy();
  base::TimeDelta NextDelay();
  void Reset();
  int attempts() const;
  static base::TimeDelta DelayForAttempt(int attempt);

 private:
  int attempts_ = 0;
};

}

#endif
