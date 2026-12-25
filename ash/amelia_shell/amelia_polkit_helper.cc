#include "ash/amelia_shell/amelia_polkit_helper.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/synchronization/condition_variable.h"
#include "base/synchronization/lock.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"

namespace ash::amelia {
namespace {

bool WriteAll(int fd, std::string_view data, bool is_socket) {
  size_t offset = 0;
  while (offset < data.size()) {
    ssize_t n = is_socket
                    ? send(fd, data.data() + offset, data.size() - offset,
                           MSG_NOSIGNAL)
                    : write(fd, data.data() + offset, data.size() - offset);
    if (n > 0) {
      offset += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return false;
  }
  return true;
}

bool WriteLineAndWipe(int fd, bool is_socket, std::string* value) {
  bool ok = WriteAll(fd, *value, is_socket) && WriteAll(fd, "\n", is_socket);
  SecureZeroString(value);
  return ok;
}

void CloseFd(int* fd) {
  if (fd && *fd >= 0) {
    close(*fd);
    *fd = -1;
  }
}

void CloseExtraFds() {
#if defined(SYS_close_range)
  if (syscall(SYS_close_range, 3, ~0U, 0) == 0) {
    return;
  }
#endif
  long max_fd = sysconf(_SC_OPEN_MAX);
  int limit = max_fd > 0 ? static_cast<int>(std::min<long>(max_fd, 65536))
                         : 1024;
  for (int fd = 3; fd < limit; ++fd) {
    close(fd);
  }
}

std::string StripLineEnding(std::string_view line) {
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
    line.remove_suffix(1);
  }
  return std::string(line);
}

int ConnectUnixSocket(const std::string& socket_path) {
  if (socket_path.empty()) {
    return -1;
  }
  struct sockaddr_un addr {};
  if (socket_path.size() >= sizeof(addr.sun_path)) {
    return -1;
  }
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return -1;
  }
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);
  if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) !=
      0) {
    close(fd);
    return -1;
  }
  return fd;
}

bool SpawnHelperProcess(const std::string& binary_path,
                        const std::string& username,
                        int* out_write_fd,
                        int* out_read_fd,
                        pid_t* out_pid) {
  int stdin_pipe[2] = {-1, -1};
  int stdout_pipe[2] = {-1, -1};
  if (pipe2(stdin_pipe, O_CLOEXEC) != 0) {
    return false;
  }
  if (pipe2(stdout_pipe, O_CLOEXEC) != 0) {
    CloseFd(&stdin_pipe[0]);
    CloseFd(&stdin_pipe[1]);
    return false;
  }

  pid_t pid = fork();
  if (pid < 0) {
    CloseFd(&stdin_pipe[0]);
    CloseFd(&stdin_pipe[1]);
    CloseFd(&stdout_pipe[0]);
    CloseFd(&stdout_pipe[1]);
    return false;
  }

  if (pid == 0) {
    int in_fd = stdin_pipe[0];
    int out_fd = stdout_pipe[1];
    if (out_fd == STDIN_FILENO) {
      int dupped = fcntl(out_fd, F_DUPFD_CLOEXEC, 3);
      if (dupped < 0) {
        _exit(127);
      }
      out_fd = dupped;
    }
    if (in_fd != STDIN_FILENO) {
      if (dup2(in_fd, STDIN_FILENO) < 0) {
        _exit(127);
      }
    } else {
      fcntl(STDIN_FILENO, F_SETFD, 0);
    }
    if (out_fd != STDOUT_FILENO) {
      if (dup2(out_fd, STDOUT_FILENO) < 0) {
        _exit(127);
      }
    } else {
      fcntl(STDOUT_FILENO, F_SETFD, 0);
    }
    for (int fd : {stdin_pipe[0], stdin_pipe[1], stdout_pipe[0], stdout_pipe[1],
                   out_fd}) {
      if (fd > STDOUT_FILENO) {
        close(fd);
      }
    }
    CloseExtraFds();

    char* arg0 = const_cast<char*>(binary_path.c_str());
    char* arg1 = const_cast<char*>(username.c_str());
    char* argv[] = {arg0, arg1, nullptr};
    execv(binary_path.c_str(), argv);
    _exit(127);
  }

  CloseFd(&stdin_pipe[0]);
  CloseFd(&stdout_pipe[1]);
  *out_write_fd = stdin_pipe[1];
  *out_read_fd = stdout_pipe[0];
  *out_pid = pid;
  return true;
}

void ReapChild(pid_t pid) {
  if (pid <= 0) {
    return;
  }
  int status = 0;
  pid_t r = waitpid(pid, &status, WNOHANG);
  if (r == pid || r < 0) {
    return;
  }
  kill(pid, SIGTERM);
  for (int i = 0; i < 20; ++i) {
    r = waitpid(pid, &status, WNOHANG);
    if (r == pid || r < 0) {
      return;
    }
    usleep(10000);
  }
  kill(pid, SIGKILL);
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
}

bool ReadNextLine(int read_fd,
                  int cancel_fd,
                  base::TimeTicks deadline,
                  std::string* pending_buf,
                  std::string* out_line,
                  bool* out_cancelled,
                  bool* out_timed_out) {
  while (true) {
    size_t nl = pending_buf->find('\n');
    if (nl != std::string::npos) {
      *out_line = StripLineEnding(std::string_view(*pending_buf).substr(0, nl));
      pending_buf->erase(0, nl + 1);
      return true;
    }

    base::TimeDelta remaining = deadline - base::TimeTicks::Now();
    if (remaining <= base::TimeDelta()) {
      *out_timed_out = true;
      return false;
    }

    int timeout_ms = static_cast<int>(
        std::min<int64_t>(remaining.InMilliseconds() + 1, 60000));
    struct pollfd fds[2];
    nfds_t nfds = 1;
    fds[0].fd = read_fd;
    fds[0].events = POLLIN | POLLHUP | POLLERR;
    fds[0].revents = 0;
    if (cancel_fd >= 0) {
      fds[1].fd = cancel_fd;
      fds[1].events = POLLIN | POLLHUP | POLLERR;
      fds[1].revents = 0;
      nfds = 2;
    }

    int rc = poll(fds, nfds, timeout_ms);
    if (rc < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (rc == 0) {
      continue;
    }
    if (nfds == 2 && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
      *out_cancelled = true;
      return false;
    }
    if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
      char chunk[1024];
      ssize_t n = read(read_fd, chunk, sizeof(chunk));
      if (n > 0) {
        pending_buf->append(chunk, static_cast<size_t>(n));
        if (pending_buf->size() > 65536) {
          return false;
        }
        continue;
      }
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (!pending_buf->empty()) {
        *out_line = StripLineEnding(*pending_buf);
        pending_buf->clear();
        return true;
      }
      return false;
    }
  }
}

}

PolkitHelperMessage ParsePolkitHelperLine(std::string_view line) {
  std::string cleaned = StripLineEnding(line);
  std::string_view view(cleaned);
  PolkitHelperMessage msg;

  constexpr std::string_view kEchoOff = "PAM_PROMPT_ECHO_OFF ";
  constexpr std::string_view kEchoOn = "PAM_PROMPT_ECHO_ON ";
  constexpr std::string_view kError = "PAM_ERROR_MSG ";
  constexpr std::string_view kInfo = "PAM_TEXT_INFO ";

  if (view.starts_with(kEchoOff)) {
    msg.type = PolkitHelperMessageType::kPromptEchoOff;
    msg.text = std::string(view.substr(kEchoOff.size()));
    return msg;
  }
  if (view == "PAM_PROMPT_ECHO_OFF") {
    msg.type = PolkitHelperMessageType::kPromptEchoOff;
    return msg;
  }
  if (view.starts_with(kEchoOn)) {
    msg.type = PolkitHelperMessageType::kPromptEchoOn;
    msg.text = std::string(view.substr(kEchoOn.size()));
    return msg;
  }
  if (view == "PAM_PROMPT_ECHO_ON") {
    msg.type = PolkitHelperMessageType::kPromptEchoOn;
    return msg;
  }
  if (view.starts_with(kError)) {
    msg.type = PolkitHelperMessageType::kErrorMsg;
    msg.text = std::string(view.substr(kError.size()));
    return msg;
  }
  if (view.starts_with(kInfo)) {
    msg.type = PolkitHelperMessageType::kTextInfo;
    msg.text = std::string(view.substr(kInfo.size()));
    return msg;
  }
  if (view == "SUCCESS") {
    msg.type = PolkitHelperMessageType::kSuccess;
    return msg;
  }
  if (view == "FAILURE") {
    msg.type = PolkitHelperMessageType::kFailure;
    return msg;
  }
  msg.type = PolkitHelperMessageType::kUnknown;
  msg.text = std::move(cleaned);
  return msg;
}

void SecureZeroString(std::string* value) {
  if (!value) {
    return;
  }
  if (!value->empty()) {
    volatile char* p = value->data();
    for (size_t i = 0; i < value->size(); ++i) {
      p[i] = 0;
    }
  }
  value->clear();
  value->shrink_to_fit();
}

std::string FindPolkitHelperBinary(const std::vector<std::string>& candidates) {
  for (const std::string& candidate : candidates) {
    if (!candidate.empty() && access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
  }
  return "";
}

struct AmeliaPolkitHelperSession::State
    : public base::RefCountedThreadSafe<State> {
  explicit State(scoped_refptr<base::SequencedTaskRunner> runner)
      : caller_runner(std::move(runner)), response_cv(&lock) {}

  void InitCancelPipe() {
    int p[2] = {-1, -1};
    if (pipe2(p, O_CLOEXEC | O_NONBLOCK) == 0) {
      cancel_read_fd = p[0];
      cancel_write_fd = p[1];
    }
  }

  void SignalCancel() {
    base::AutoLock auto_lock(lock);
    if (cancelled) {
      return;
    }
    cancelled = true;
    if (pending_response.has_value()) {
      SecureZeroString(&*pending_response);
      pending_response.reset();
    }
    if (cancel_write_fd >= 0) {
      char byte = 1;
      ssize_t ignored = write(cancel_write_fd, &byte, 1);
      (void)ignored;
    }
    if (child_pid > 0) {
      kill(child_pid, SIGTERM);
    }
    response_cv.Signal();
  }

  bool Submit(std::string response) {
    base::AutoLock auto_lock(lock);
    if (cancelled) {
      SecureZeroString(&response);
      return false;
    }
    if (pending_response.has_value()) {
      SecureZeroString(&*pending_response);
    }
    pending_response = std::move(response);
    response_cv.Signal();
    return true;
  }

  std::optional<std::string> WaitForResponse(base::TimeTicks deadline) {
    base::AutoLock auto_lock(lock);
    while (!cancelled && !pending_response.has_value()) {
      base::TimeDelta remaining = deadline - base::TimeTicks::Now();
      if (remaining <= base::TimeDelta()) {
        return std::nullopt;
      }
      response_cv.TimedWait(remaining);
    }
    if (cancelled || !pending_response.has_value()) {
      return std::nullopt;
    }
    std::string out(*pending_response);
    SecureZeroString(&*pending_response);
    pending_response.reset();
    return out;
  }

  void CleanupPipes() {
    base::AutoLock auto_lock(lock);
    CloseFd(&cancel_read_fd);
    CloseFd(&cancel_write_fd);
    child_pid = -1;
    if (pending_response.has_value()) {
      SecureZeroString(&*pending_response);
      pending_response.reset();
    }
  }

  void RunWorker(AmeliaPolkitHelperConfig config,
                 std::string username,
                 std::string cookie,
                 PromptCallback on_prompt,
                 MessageCallback on_message,
                 CompleteCallback on_complete) {
    {
      base::AutoLock auto_lock(lock);
      if (cancelled) {
        SecureZeroString(&cookie);
        CloseFd(&cancel_read_fd);
        CloseFd(&cancel_write_fd);
        return;
      }
    }

    const base::TimeTicks deadline = base::TimeTicks::Now() + config.timeout;

    int read_fd = -1;
    int write_fd = -1;
    pid_t pid = -1;
    bool using_socket = false;

    int sock_fd = ConnectUnixSocket(config.socket_path);
    if (sock_fd >= 0) {
      using_socket = true;
      read_fd = sock_fd;
      write_fd = sock_fd;
      std::string header = username + "\n" + cookie + "\n";
      bool wrote = WriteAll(write_fd, header, true);
      SecureZeroString(&header);
      if (!wrote) {
        SecureZeroString(&cookie);
        CloseFd(&sock_fd);
        Finish(PolkitHelperResult::kHelperError,
               "Failed to write credentials request to polkit socket.",
               std::move(on_complete));
        CleanupPipes();
        return;
      }
    } else {
      std::string binary = FindPolkitHelperBinary(config.helper_paths);
      if (binary.empty()) {
        SecureZeroString(&cookie);
        Finish(PolkitHelperResult::kHelperError,
               "polkit-agent-helper-1 not found.", std::move(on_complete));
        CleanupPipes();
        return;
      }
      if (!SpawnHelperProcess(binary, username, &write_fd, &read_fd, &pid)) {
        SecureZeroString(&cookie);
        Finish(PolkitHelperResult::kHelperError,
               "Failed to launch polkit-agent-helper-1.",
               std::move(on_complete));
        CleanupPipes();
        return;
      }
      bool pre_cancelled = false;
      {
        base::AutoLock auto_lock(lock);
        if (cancelled) {
          pre_cancelled = true;
        } else {
          child_pid = pid;
        }
      }
      if (pre_cancelled) {
        SecureZeroString(&cookie);
        CloseFd(&write_fd);
        CloseFd(&read_fd);
        ReapChild(pid);
        CleanupPipes();
        return;
      }
      if (!WriteLineAndWipe(write_fd, false, &cookie)) {
        CloseFd(&write_fd);
        CloseFd(&read_fd);
        {
          base::AutoLock auto_lock(lock);
          child_pid = -1;
        }
        ReapChild(pid);
        Finish(PolkitHelperResult::kHelperError,
               "Failed to send cookie to polkit-agent-helper-1.",
               std::move(on_complete));
        CleanupPipes();
        return;
      }
    }
    SecureZeroString(&cookie);

    PolkitHelperResult result = PolkitHelperResult::kHelperError;
    bool saw_result = false;
    bool timed_out = false;
    bool was_cancelled = false;
    bool write_failed = false;
    std::string error_detail;
    std::string pending_buf;

    int cancel_fd = -1;
    {
      base::AutoLock auto_lock(lock);
      cancel_fd = cancel_read_fd;
    }

    while (true) {
      {
        base::AutoLock auto_lock(lock);
        if (cancelled) {
          was_cancelled = true;
          break;
        }
      }
      std::string line;
      if (!ReadNextLine(read_fd, cancel_fd, deadline, &pending_buf, &line,
                        &was_cancelled, &timed_out)) {
        break;
      }
      PolkitHelperMessage msg = ParsePolkitHelperLine(line);
      switch (msg.type) {
        case PolkitHelperMessageType::kPromptEchoOff:
        case PolkitHelperMessageType::kPromptEchoOn: {
          bool echo_on = msg.type == PolkitHelperMessageType::kPromptEchoOn;
          if (caller_runner && on_prompt) {
            caller_runner->PostTask(
                FROM_HERE, base::BindOnce(on_prompt, echo_on, msg.text));
          }
          std::optional<std::string> response = WaitForResponse(deadline);
          if (!response.has_value()) {
            base::AutoLock auto_lock(lock);
            was_cancelled = cancelled;
            if (!was_cancelled) {
              timed_out = true;
            }
            break;
          }
          bool ok = WriteLineAndWipe(write_fd, using_socket, &*response);
          if (!ok) {
            error_detail = "Failed to send authentication response.";
            write_failed = true;
            break;
          }
          break;
        }
        case PolkitHelperMessageType::kErrorMsg:
        case PolkitHelperMessageType::kTextInfo: {
          bool is_err = msg.type == PolkitHelperMessageType::kErrorMsg;
          if (is_err && !msg.text.empty()) {
            error_detail = msg.text;
          }
          if (caller_runner && on_message) {
            caller_runner->PostTask(
                FROM_HERE, base::BindOnce(on_message, is_err, msg.text));
          }
          break;
        }
        case PolkitHelperMessageType::kSuccess:
          result = PolkitHelperResult::kAuthenticated;
          saw_result = true;
          break;
        case PolkitHelperMessageType::kFailure:
          result = PolkitHelperResult::kAuthFailed;
          saw_result = true;
          if (error_detail.empty()) {
            error_detail = "Authentication failed.";
          }
          break;
        case PolkitHelperMessageType::kUnknown:
          break;
      }
      if (saw_result || was_cancelled || timed_out || write_failed) {
        break;
      }
    }

    if (using_socket) {
      CloseFd(&read_fd);
      write_fd = -1;
    } else {
      CloseFd(&write_fd);
      CloseFd(&read_fd);
      {
        base::AutoLock auto_lock(lock);
        child_pid = -1;
      }
      ReapChild(pid);
    }

    if (!was_cancelled) {
      if (timed_out && !saw_result) {
        result = PolkitHelperResult::kTimedOut;
        error_detail = "Authentication timed out.";
      } else if (!saw_result) {
        result = PolkitHelperResult::kHelperError;
        if (error_detail.empty()) {
          error_detail = "Authentication helper closed unexpectedly.";
        }
      }
      Finish(result, std::move(error_detail), std::move(on_complete));
    }
    CleanupPipes();
  }

  void Finish(PolkitHelperResult result,
              std::string error_detail,
              CompleteCallback on_complete) {
    bool is_cancelled = false;
    {
      base::AutoLock auto_lock(lock);
      is_cancelled = cancelled;
    }
    if (!is_cancelled && caller_runner && on_complete) {
      caller_runner->PostTask(
          FROM_HERE,
          base::BindOnce(std::move(on_complete), result,
                         std::move(error_detail)));
    }
  }

 private:
  friend class base::RefCountedThreadSafe<State>;
  ~State() { CleanupPipes(); }

  scoped_refptr<base::SequencedTaskRunner> caller_runner;
  base::Lock lock;
  base::ConditionVariable response_cv;
  bool cancelled = false;
  int cancel_read_fd = -1;
  int cancel_write_fd = -1;
  pid_t child_pid = -1;
  std::optional<std::string> pending_response;
};

AmeliaPolkitHelperSession::AmeliaPolkitHelperSession(
    AmeliaPolkitHelperConfig config)
    : config_(std::move(config)) {}

AmeliaPolkitHelperSession::~AmeliaPolkitHelperSession() {
  Cancel();
}

void AmeliaPolkitHelperSession::Start(std::string username,
                                      std::string cookie,
                                      PromptCallback on_prompt,
                                      MessageCallback on_message,
                                      CompleteCallback on_complete) {
  Cancel();
  state_ = base::MakeRefCounted<State>(
      base::SequencedTaskRunner::GetCurrentDefault());
  state_->InitCancelPipe();
  base::ThreadPool::PostTask(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(&State::RunWorker, state_, config_, std::move(username),
                     std::move(cookie), std::move(on_prompt),
                     std::move(on_message), std::move(on_complete)));
}

void AmeliaPolkitHelperSession::SubmitResponse(std::string response) {
  if (!state_) {
    SecureZeroString(&response);
    return;
  }
  state_->Submit(std::move(response));
}

void AmeliaPolkitHelperSession::Cancel() {
  if (state_) {
    state_->SignalCancel();
    state_.reset();
  }
}

}
