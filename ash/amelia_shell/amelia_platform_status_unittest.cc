#include "ash/amelia_shell/amelia_platform_status.h"

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <cerrno>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

base::FilePath WriteScript(const base::FilePath& dir,
                           const std::string& name,
                           const std::string& body) {
  base::FilePath path = dir.Append(name);
  if (!base::WriteFile(path, body)) {
    return base::FilePath();
  }
  if (chmod(path.value().c_str(), 0755) != 0) {
    return base::FilePath();
  }
  return path;
}

}

class AmeliaPlatformStatusTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(temp_dir_.CreateUniqueTempDir()); }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::IO};
  base::ScopedTempDir temp_dir_;
};

TEST_F(AmeliaPlatformStatusTest, MissingNmcliIsUnavailable) {
  const base::FilePath missing =
      temp_dir_.GetPath().Append("missing-nmcli-binary");
  ASSERT_FALSE(base::PathExists(missing));
  CommandResult result =
      RunBoundedCommandBlocking({missing.value()}, base::Seconds(1), true);
  EXPECT_EQ(result.exit_code, 127);
  EXPECT_FALSE(result.timed_out);
  ProviderState state = ProviderStateFromCommandResult(result);
  EXPECT_EQ(state, kUnavailable);
  EXPECT_NE(state, kReady);

  SetProviderState(kNetwork, state);
  SetProviderState(kAudio, kReady);
  SetProviderState(kPower, kPermissionDenied);
  PlatformStatus status = GetPlatformStatus();
  EXPECT_EQ(status.Get(kNetwork), kUnavailable);
  EXPECT_EQ(status.Get(kAudio), kReady);
  EXPECT_EQ(status.Get(kPower), kPermissionDenied);
  EXPECT_EQ(GetProviderState(kNetwork), kUnavailable);
  EXPECT_NE(ProviderStateLabel(kNetwork, kUnavailable),
            ProviderStateLabel(kNetwork, kReady));
}

TEST_F(AmeliaPlatformStatusTest, AudioServerRestartRecovers) {
  base::FilePath marker = temp_dir_.GetPath().Append("audio-restarted");
  base::FilePath probe = WriteScript(
      temp_dir_.GetPath(), "audio-probe.sh",
      "#!/bin/sh\n"
      "if [ -f '" + marker.value() + "' ]; then\n"
      "  echo 'Volume: 0.50 [MUTED]'\n"
      "  exit 0\n"
      "fi\n"
      "echo 'Connection refused' >&2\n"
      "exit 1\n");
  ASSERT_FALSE(probe.empty());

  AudioReconnectPolicy policy;
  CommandResult down =
      RunBoundedCommandBlocking({probe.value()}, base::Seconds(1), true);
  ProviderState down_state = ProviderStateFromCommandResult(down);
  EXPECT_EQ(down_state, kUnavailable);
  SetProviderState(kAudio, down_state);
  EXPECT_EQ(GetProviderState(kAudio), kUnavailable);
  EXPECT_EQ(policy.NextDelay(), base::Seconds(1));
  EXPECT_EQ(policy.NextDelay(), base::Seconds(2));
  EXPECT_EQ(policy.attempts(), 2);

  ASSERT_TRUE(base::WriteFile(marker, "up"));
  CommandResult up =
      RunBoundedCommandBlocking({probe.value()}, base::Seconds(1), true);
  EXPECT_EQ(ProviderStateFromCommandResult(up), kReady);
  SetProviderState(kAudio, kReady);
  policy.Reset();
  EXPECT_EQ(GetProviderState(kAudio), kReady);
  EXPECT_EQ(policy.attempts(), 0);
  EXPECT_EQ(policy.NextDelay(), base::Seconds(1));
}

TEST_F(AmeliaPlatformStatusTest, PermissionDeniedIsNotSuccess) {
  base::FilePath script = WriteScript(
      temp_dir_.GetPath(), "denied-probe.sh",
      "#!/bin/sh\n"
      "echo 'Error: Access denied' >&2\n"
      "exit 1\n");
  ASSERT_FALSE(script.empty());
  CommandResult result =
      RunBoundedCommandBlocking({script.value()}, base::Seconds(1), true);
  EXPECT_NE(result.exit_code, 0);
  EXPECT_FALSE(result.timed_out);
  ProviderState state = ProviderStateFromCommandResult(result);
  EXPECT_EQ(state, kPermissionDenied);
  EXPECT_NE(state, kReady);
  SetProviderState(kPower, state);
  EXPECT_EQ(GetProviderState(kPower), kPermissionDenied);
  EXPECT_NE(ProviderStateLabel(kPower, kPermissionDenied),
            ProviderStateLabel(kPower, kReady));
  EXPECT_EQ(ProviderStateFromDBusError(
                "org.freedesktop.DBus.Error.AccessDenied"),
            kPermissionDenied);
  EXPECT_EQ(ProviderStateFromDBusError(
                "org.freedesktop.DBus.Error.ServiceUnknown"),
            kUnavailable);
}

TEST_F(AmeliaPlatformStatusTest, TimedOutChildIsReaped) {
  base::FilePath script = WriteScript(
      temp_dir_.GetPath(), "sleep-forever.sh",
      "#!/bin/sh\n"
      "exec sleep 30\n");
  ASSERT_FALSE(script.empty());
  CommandResult result =
      RunBoundedCommandBlocking({script.value()}, base::Milliseconds(150), true);
  EXPECT_TRUE(result.timed_out);
  EXPECT_EQ(result.exit_code, -1);
  ASSERT_GT(result.pid, 0);
  EXPECT_EQ(kill(result.pid, 0), -1);
  EXPECT_EQ(errno, ESRCH);
  int status = 0;
  EXPECT_EQ(waitpid(result.pid, &status, WNOHANG), -1);
  EXPECT_EQ(errno, ECHILD);
}

TEST_F(AmeliaPlatformStatusTest, RefreshDoesNotBlockUi) {
  base::FilePath script = WriteScript(
      temp_dir_.GetPath(), "slow-refresh.sh",
      "#!/bin/sh\n"
      "sleep 1\n"
      "echo refreshed\n");
  ASSERT_FALSE(script.empty());
  base::RunLoop loop;
  bool callback_ran = false;
  bool ui_tick_before_callback = false;
  bool callback_saw_success = false;
  const base::TimeTicks start = base::TimeTicks::Now();
  RunBoundedCommand(
      {script.value()}, base::Seconds(2),
      base::BindOnce(
          [](base::RunLoop* run_loop, bool* ran, bool* saw_success,
             CommandResult result) {
            *ran = true;
            *saw_success = !result.timed_out && result.exit_code == 0 &&
                           result.output.find("refreshed") !=
                               std::string::npos;
            run_loop->Quit();
          },
          &loop, &callback_ran, &callback_saw_success));
  const base::TimeDelta call_duration = base::TimeTicks::Now() - start;
  EXPECT_LT(call_duration.InMilliseconds(), 500);
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](bool* callback_ran, bool* ui_tick) {
            if (!*callback_ran) {
              *ui_tick = true;
            }
          },
          &callback_ran, &ui_tick_before_callback),
      base::Milliseconds(50));
  loop.Run();
  EXPECT_TRUE(callback_saw_success);
  EXPECT_TRUE(ui_tick_before_callback);
}

TEST_F(AmeliaPlatformStatusTest, NmcliParserHandlesSsidWithColonAndBackslash) {
  const std::string output =
      "yes:My\\:SSID\\\\Net:75:WPA2:AA\\:BB\\:CC\\:DD\\:EE\\:FF:2412 MHz:wlan0\n";
  std::vector<NmcliWifiNetwork> networks = ParseNmcliWifiList(output);
  ASSERT_EQ(networks.size(), 1u);
  EXPECT_EQ(networks[0].ssid, "My:SSID\\Net");
  EXPECT_EQ(networks[0].bssid, "AA:BB:CC:DD:EE:FF");
  EXPECT_EQ(networks[0].signal, 75);
  EXPECT_EQ(networks[0].security, "WPA2");
  EXPECT_EQ(networks[0].frequency, 2412);
  EXPECT_EQ(networks[0].device, "wlan0");
  EXPECT_TRUE(networks[0].active);

  std::vector<std::string> fields =
      SplitNmcliTerseFields("a\\:b:c\\\\d:");
  ASSERT_EQ(fields.size(), 3u);
  EXPECT_EQ(fields[0], "a:b");
  EXPECT_EQ(fields[1], "c\\d");
  EXPECT_EQ(fields[2], "");
}

TEST_F(AmeliaPlatformStatusTest, MalformedCommandOutputIsRejected) {
  const std::string output =
      "yes:Good:50:WPA2:wlan0\n"
      "maybe:BadActive:50:WPA2:wlan0\n"
      "no::10:WPA2:wlan0\n"
      "yes:BadSignal:abc:WPA2:wlan0\n"
      "yes:HighSignal:101:WPA2:wlan0\n"
      "yes:MissingDevice:20:WPA2:\n"
      "yes:TooFew:10:WPA2\n"
      "yes:TooMany:10:WPA2:bssid:2412:wlan0:extra\n"
      "yes:BadFreq:10:WPA2:bssid:notanumber:wlan0\n";
  std::vector<NmcliWifiNetwork> networks = ParseNmcliWifiList(output);
  ASSERT_EQ(networks.size(), 1u);
  EXPECT_EQ(networks[0].ssid, "Good");
  EXPECT_EQ(networks[0].signal, 50);
  EXPECT_EQ(networks[0].device, "wlan0");
  EXPECT_TRUE(networks[0].active);
}

TEST_F(AmeliaPlatformStatusTest, NmcliOperationalErrorsDoNotHideFailures) {
  CommandResult ready;
  ready.exit_code = 0;
  EXPECT_EQ(ProviderStateFromNmcliResult(ready), kReady);

  CommandResult missing;
  missing.exit_code = 127;
  EXPECT_EQ(ProviderStateFromNmcliResult(missing), kUnavailable);

  CommandResult denied;
  denied.exit_code = 126;
  EXPECT_EQ(ProviderStateFromNmcliResult(denied), kPermissionDenied);

  CommandResult timed_out;
  timed_out.timed_out = true;
  timed_out.exit_code = -1;
  EXPECT_EQ(ProviderStateFromNmcliResult(timed_out), kFailed);

  for (int code : {2, 4, 5, 6, 7, 9, 10}) {
    CommandResult operational;
    operational.exit_code = code;
    operational.output = "Error: operation failed";
    EXPECT_EQ(ProviderStateFromNmcliResult(operational), kReady) << code;
  }

  CommandResult nm_down;
  nm_down.exit_code = 8;
  nm_down.output = "Error: NetworkManager is not running.";
  EXPECT_EQ(ProviderStateFromNmcliResult(nm_down), kUnavailable);

  CommandResult denied_text;
  denied_text.exit_code = 4;
  denied_text.output = "Error: Access denied";
  EXPECT_EQ(ProviderStateFromNmcliResult(denied_text), kPermissionDenied);

  CommandResult unknown;
  unknown.exit_code = 1;
  unknown.output = "Error: unexpected internal failure";
  EXPECT_EQ(ProviderStateFromNmcliResult(unknown), kFailed);

  CommandResult unlisted;
  unlisted.exit_code = 8;
  EXPECT_EQ(ProviderStateFromNmcliResult(unlisted), kFailed);
}

TEST_F(AmeliaPlatformStatusTest,
       AudioProbeFailureLabelStaysDistinctFromProviderState) {
  CommandResult missing;
  missing.exit_code = 127;
  CommandResult denied;
  denied.exit_code = 126;
  CommandResult timed_out;
  timed_out.timed_out = true;
  timed_out.exit_code = -1;
  CommandResult failed;
  failed.exit_code = 1;
  EXPECT_EQ(AudioProbeFailureLabel(missing), "Volume helper not installed");
  EXPECT_EQ(AudioProbeFailureLabel(denied),
            "Volume helper permission denied");
  EXPECT_EQ(AudioProbeFailureLabel(timed_out), "Volume status timed out");
  EXPECT_EQ(AudioProbeFailureLabel(failed), "Volume status unavailable");
  EXPECT_NE(AudioProbeFailureLabel(missing),
            ProviderStateLabel(kAudio, kUnavailable));
}

}
