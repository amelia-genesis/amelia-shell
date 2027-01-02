#include "ash/amelia_shell/amelia_platform_status.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/scoped_refptr.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"

namespace ash::amelia {
namespace {

struct PlatformStatusStore {
  std::mutex mutex;
  PlatformStatus status;
};

PlatformStatusStore& GetStatusStore() {
  static PlatformStatusStore* store = new PlatformStatusStore();
  return *store;
}

std::string ToLowerAscii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

bool ContainsAny(std::string_view text,
                 std::initializer_list<std::string_view> patterns) {
  for (std::string_view pattern : patterns) {
    if (text.find(pattern) != std::string_view::npos) {
      return true;
    }
  }
  return false;
}

std::string_view TrimLine(std::string_view line) {
  while (!line.empty() &&
         (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
    line.remove_suffix(1);
  }
  while (!line.empty() &&
         (line.front() == ' ' || line.front() == '\t')) {
    line.remove_prefix(1);
  }
  return line;
}

base::TimeDelta ClampDeadlineToMax(base::TimeDelta deadline,
                                    base::TimeDelta max_deadline) {
  if (deadline.InMilliseconds() <= 0) {
    return base::Milliseconds(1);
  }
  if (deadline.InMilliseconds() > max_deadline.InMilliseconds()) {
    return max_deadline;
  }
  return deadline;
}

base::TimeDelta ClampDeadline(base::TimeDelta deadline) {
  return ClampDeadlineToMax(deadline, GetBoundedCommandDeadline());
}

}

CommandResult RunCommandWithDeadline(const std::vector<std::string>& argv,
                                     base::TimeDelta deadline,
                                     bool include_stderr);

PlatformStatus::PlatformStatus() {
  providers[kNetwork] = kFailed;
  providers[kAudio] = kFailed;
  providers[kPower] = kFailed;
}

ProviderState PlatformStatus::Get(ProviderKind kind) const {
  auto it = providers.find(kind);
  return it == providers.end() ? kFailed : it->second;
}

void PlatformStatus::Set(ProviderKind kind, ProviderState state) {
  providers[kind] = state;
}

void SetProviderState(ProviderKind kind, ProviderState state) {
  PlatformStatusStore& store = GetStatusStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  store.status.Set(kind, state);
}

ProviderState GetProviderState(ProviderKind kind) {
  PlatformStatusStore& store = GetStatusStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  return store.status.Get(kind);
}

PlatformStatus GetPlatformStatus() {
  PlatformStatusStore& store = GetStatusStore();
  std::lock_guard<std::mutex> lock(store.mutex);
  return store.status;
}

base::TimeDelta GetBoundedCommandDeadline() {
  return base::Seconds(kBoundedCommandDeadlineSeconds);
}

CommandResult RunBoundedCommandBlocking(const std::vector<std::string>& argv,
                                        base::TimeDelta deadline,
                                        bool include_stderr) {
  return RunCommandWithDeadline(argv, ClampDeadline(deadline), include_stderr);
}

CommandResult RunInteractiveCommandBlocking(
    const std::vector<std::string>& argv,
    base::TimeDelta deadline,
    bool include_stderr) {
  return RunCommandWithDeadline(
      argv,
      ClampDeadlineToMax(deadline,
                         base::Seconds(kInteractiveCommandDeadlineSeconds)),
      include_stderr);
}

CommandResult RunCommandWithDeadline(const std::vector<std::string>& argv,
                                     base::TimeDelta deadline,
                                     bool include_stderr) {
  CommandResult result;
  if (argv.empty()) {
    result.exit_code = -1;
    return result;
  }

  int pipefd[2] = {-1, -1};
  if (pipe2(pipefd, O_CLOEXEC) != 0) {
    result.exit_code = -1;
    return result;
  }

  int stdin_null = open("/dev/null", O_RDONLY | O_CLOEXEC);
  int stderr_null = -1;
  if (!include_stderr) {
    stderr_null = open("/dev/null", O_WRONLY | O_CLOEXEC);
  }

  std::vector<char*> args;
  args.reserve(argv.size() + 1);
  for (const std::string& arg : argv) {
    args.push_back(const_cast<char*>(arg.c_str()));
  }
  args.push_back(nullptr);

  pid_t pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    if (stdin_null >= 0) {
      close(stdin_null);
    }
    if (stderr_null >= 0) {
      close(stderr_null);
    }
    result.exit_code = -1;
    return result;
  }

  if (pid == 0) {
    setpgid(0, 0);
    if (stdin_null >= 0) {
      dup2(stdin_null, STDIN_FILENO);
    }
    dup2(pipefd[1], STDOUT_FILENO);
    if (include_stderr) {
      dup2(pipefd[1], STDERR_FILENO);
    } else if (stderr_null >= 0) {
      dup2(stderr_null, STDERR_FILENO);
    }
    if (stdin_null > STDERR_FILENO) {
      close(stdin_null);
    }
    if (stderr_null > STDERR_FILENO) {
      close(stderr_null);
    }
    if (pipefd[0] > STDERR_FILENO) {
      close(pipefd[0]);
    }
    if (pipefd[1] > STDERR_FILENO) {
      close(pipefd[1]);
    }
    execvp(args[0], args.data());
    int code = errno == ENOENT ? 127 : (errno == EACCES ? 126 : 125);
    _exit(code);
  }

  setpgid(pid, pid);
  result.pid = static_cast<int>(pid);

  if (stdin_null >= 0) {
    close(stdin_null);
  }
  if (stderr_null >= 0) {
    close(stderr_null);
  }
  close(pipefd[1]);

  int flags = fcntl(pipefd[0], F_GETFL, 0);
  if (flags >= 0) {
    fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
  }

  const int64_t deadline_ms = deadline.InMilliseconds();
  const auto deadline_at = std::chrono::steady_clock::now() +
                           std::chrono::milliseconds(deadline_ms);

  bool eof = false;
  while (!eof) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline_at) {
      result.timed_out = true;
      break;
    }
    const auto remaining_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline_at - now)
            .count();
    struct pollfd pfd {};
    pfd.fd = pipefd[0];
    pfd.events = POLLIN | POLLHUP | POLLERR;
    const int poll_timeout = static_cast<int>(
        std::clamp<int64_t>(remaining_ms, 1, 1000));
    const int poll_result = poll(&pfd, 1, poll_timeout);
    if (poll_result < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (poll_result == 0) {
      continue;
    }
    char buffer[4096];
    const ssize_t bytes = read(pipefd[0], buffer, sizeof(buffer));
    if (bytes > 0) {
      if (result.output.size() < 4 * 1024 * 1024) {
        result.output.append(buffer, static_cast<size_t>(bytes));
      }
      continue;
    }
    if (bytes == 0) {
      eof = true;
      break;
    }
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
      continue;
    }
    break;
  }
  close(pipefd[0]);

  int status = 0;
  bool reaped = false;
  while (!result.timed_out) {
    const pid_t waited = waitpid(pid, &status, WNOHANG);
    if (waited == pid) {
      reaped = true;
      break;
    }
    if (waited < 0) {
      if (errno == EINTR) {
        continue;
      }
      result.exit_code = -1;
      return result;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline_at) {
      result.timed_out = true;
      break;
    }
    const auto remaining_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline_at - now)
            .count();
    if (remaining_ms > 0) {
      const int sleep_ms = static_cast<int>(
          std::clamp<int64_t>(remaining_ms, 1, 50));
      struct pollfd dummy {};
      poll(&dummy, 0, sleep_ms);
    }
  }

  if (result.timed_out || !reaped) {
    result.timed_out = true;
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    for (;;) {
      const pid_t waited = waitpid(pid, &status, 0);
      if (waited == pid) {
        reaped = true;
        break;
      }
      if (waited < 0 && errno == EINTR) {
        continue;
      }
      break;
    }
    result.exit_code = -1;
    return result;
  }

  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exit_code = 128 + WTERMSIG(status);
  } else {
    result.exit_code = -1;
  }
  return result;
}

void RunBoundedCommand(const std::vector<std::string>& argv,
                       CommandCallback callback) {
  RunBoundedCommand(argv, GetBoundedCommandDeadline(), std::move(callback));
}

void RunBoundedCommand(const std::vector<std::string>& argv,
                       base::TimeDelta deadline,
                       CommandCallback callback) {
  deadline = ClampDeadline(deadline);
  scoped_refptr<base::SequencedTaskRunner> origin_task_runner =
      base::SequencedTaskRunner::GetCurrentDefault();
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
      base::BindOnce(
          [](std::vector<std::string> args, base::TimeDelta command_deadline,
             scoped_refptr<base::SequencedTaskRunner> origin,
             CommandCallback completion) {
            CommandResult command_result =
                RunBoundedCommandBlocking(args, command_deadline, true);
            origin->PostTask(
                FROM_HERE,
                base::BindOnce(
                    [](CommandCallback cb, CommandResult res) {
                      if (cb) {
                        std::move(cb).Run(std::move(res));
                      }
                    },
                    std::move(completion), std::move(command_result)));
          },
          argv, deadline, std::move(origin_task_runner),
          std::move(callback)));
}

ProviderState ProviderStateFromErrorText(std::string_view error_text) {
  const std::string lower = ToLowerAscii(error_text);
  if (ContainsAny(lower,
                  {"accessdenied", "access denied", "permission denied",
                   "not authorized", "not permitted",
                   "operation not permitted", "authentication required",
                   "authentication failed", "insufficient privileges",
                   "authkey"})) {
    return kPermissionDenied;
  }
  if (ContainsAny(lower,
                  {"command not found", "no such file or directory",
                   "not installed", "networkmanager is not running",
                   "could not create nmclient object",
                   "failed to connect to bus", "connection refused",
                   "connection terminated", "service unknown",
                   "no such entity", "daemon is not running",
                   "name has no owner", "failed to connect to pipewire",
                   "could not connect to pipewire", "pipewire daemon",
                   "pulseaudio server", "server is not running",
                   "cannot connect to server", "connection failure"})) {
    return kUnavailable;
  }
  return kFailed;
}

ProviderState ProviderStateFromCommandResult(int exit_code,
                                             std::string_view output,
                                             bool timed_out) {
  if (timed_out) {
    return kFailed;
  }
  if (exit_code == 0) {
    return kReady;
  }
  if (exit_code == 127) {
    return kUnavailable;
  }
  if (exit_code == 126) {
    return kPermissionDenied;
  }
  if (exit_code < 0) {
    return kFailed;
  }
  return ProviderStateFromErrorText(output);
}

ProviderState ProviderStateFromCommandResult(const CommandResult& result) {
  return ProviderStateFromCommandResult(result.exit_code, result.output,
                                        result.timed_out);
}

ProviderState ProviderStateFromNmcliResult(const CommandResult& result) {
  ProviderState state = ProviderStateFromCommandResult(result);
  if (state != kFailed) {
    return state;
  }
  if (result.timed_out || result.exit_code <= 0) {
    return kFailed;
  }
  switch (result.exit_code) {
    case 2:
    case 4:
    case 5:
    case 6:
    case 7:
    case 9:
    case 10:
      return kReady;
    default:
      break;
  }
  const std::string lower = ToLowerAscii(result.output);
  if (ContainsAny(lower, {"error: invalid user input",
                          "invalid user input",
                          "wrong nmcli invocation",
                          "connection activation failed",
                          "connection deactivation failed",
                          "disconnecting device failed",
                          "connection deletion failed",
                          "does not exist",
                          "unknown connection",
                          "no such connection",
                          "no such device",
                          "no such access point"})) {
    return kReady;
  }
  return kFailed;
}

ProviderState ProviderStateFromDBusError(std::string_view error_name) {
  const std::string lower = ToLowerAscii(error_name);
  if (ContainsAny(lower, {"accessdenied", "permission", "notauthorized",
                          "authfailed"})) {
    return kPermissionDenied;
  }
  if (ContainsAny(lower, {"serviceunknown", "namehasnoowner", "noowner",
                          "notfound", "disconnected", "unknownobject"})) {
    return kUnavailable;
  }
  return kFailed;
}

std::string ProviderStateLabel(ProviderKind kind, ProviderState state) {
  switch (state) {
    case kReady:
      return "Ready";
    case kUnavailable:
      if (kind == kNetwork) {
        return "NetworkManager is not installed or not running";
      }
      if (kind == kAudio) {
        return "Audio server is not installed or not running";
      }
      return "Power service is not installed or not running";
    case kPermissionDenied:
      if (kind == kNetwork) {
        return "Permission denied accessing NetworkManager";
      }
      if (kind == kAudio) {
        return "Permission denied accessing the audio server";
      }
      return "Permission denied accessing the power service";
    case kFailed:
      if (kind == kNetwork) {
        return "NetworkManager failed";
      }
      if (kind == kAudio) {
        return "Audio server failed";
      }
      return "Power service failed";
  }
  return "Unknown";
}

std::string AudioProbeFailureLabel(const CommandResult& result) {
  if (result.timed_out) {
    return "Volume status timed out";
  }
  if (result.exit_code == 127) {
    return "Volume helper not installed";
  }
  if (result.exit_code == 126) {
    return "Volume helper permission denied";
  }
  return "Volume status unavailable";
}

std::vector<std::string> SplitNmcliTerseFields(std::string_view line) {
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
      fields.push_back(std::move(current));
      current.clear();
    } else {
      current.push_back(c);
    }
  }
  if (escaped) {
    current.push_back('\\');
  }
  fields.push_back(std::move(current));
  return fields;
}

std::vector<NmcliWifiNetwork> ParseNmcliWifiList(std::string_view output) {
  std::vector<NmcliWifiNetwork> networks;
  size_t pos = 0;
  while (pos <= output.size()) {
    const size_t newline = output.find('\n', pos);
    std::string_view line = newline == std::string_view::npos
                                ? output.substr(pos)
                                : output.substr(pos, newline - pos);
    pos = newline == std::string_view::npos ? output.size() + 1 : newline + 1;
    line = TrimLine(line);
    if (line.empty()) {
      continue;
    }
    const std::vector<std::string> fields = SplitNmcliTerseFields(line);
    if (fields.size() != 5 && fields.size() != 7) {
      continue;
    }
    if (fields[0] != "yes" && fields[0] != "no") {
      continue;
    }
    if (fields[1].empty() || fields[1] == "--") {
      continue;
    }
    int signal = 0;
    if (fields[2].empty() || !base::StringToInt(fields[2], &signal) ||
        signal < 0 || signal > 100) {
      continue;
    }
    if (fields.size() == 5) {
      if (fields[4].empty()) {
        continue;
      }
    } else if (fields[6].empty()) {
      continue;
    }
    NmcliWifiNetwork network;
    network.active = fields[0] == "yes";
    network.ssid = fields[1];
    network.signal = signal;
    network.security = fields[3];
    if (fields.size() == 5) {
      network.device = fields[4];
    } else {
      network.bssid = fields[4];
      std::string frequency_text(TrimLine(fields[5]));
      const size_t space = frequency_text.find(' ');
      if (space != std::string::npos) {
        frequency_text.resize(space);
      }
      if (frequency_text.empty() || frequency_text == "--") {
        network.frequency = 0;
      } else if (!base::StringToInt(frequency_text, &network.frequency) ||
                 network.frequency < 0) {
        continue;
      }
      network.device = fields[6];
    }
    networks.push_back(std::move(network));
  }
  return networks;
}

AudioReconnectPolicy::AudioReconnectPolicy() = default;

base::TimeDelta AudioReconnectPolicy::NextDelay() {
  const base::TimeDelta delay = DelayForAttempt(attempts_);
  if (attempts_ < 1000) {
    ++attempts_;
  }
  return delay;
}

void AudioReconnectPolicy::Reset() {
  attempts_ = 0;
}

int AudioReconnectPolicy::attempts() const {
  return attempts_;
}

base::TimeDelta AudioReconnectPolicy::DelayForAttempt(int attempt) {
  if (attempt <= 0) {
    return base::Seconds(kInitialDelaySeconds);
  }
  const int shift = std::min(attempt, 4);
  const int seconds = std::min(kInitialDelaySeconds << shift, kMaxDelaySeconds);
  return base::Seconds(seconds);
}

}
