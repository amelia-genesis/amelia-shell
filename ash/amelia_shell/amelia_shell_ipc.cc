#include "ash/amelia_shell/amelia_shell_ipc.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <utility>

#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/path_service.h"
#include "base/strings/string_util.h"

namespace ash::amelia {

AmeliaShellIpc::AmeliaShellIpc() = default;

AmeliaShellIpc::~AmeliaShellIpc() {
  Stop();
}

base::FilePath AmeliaShellIpc::GetSocketPath() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto cache = env->GetVar("XDG_CACHE_HOME"); cache && !cache->empty()) {
    return base::FilePath(*cache).Append("amelia-shell").Append("control.sock");
  }
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    return home.Append(".cache").Append("amelia-shell").Append("control.sock");
  }
  return base::FilePath("/tmp/amelia-shell-control.sock");
}

bool AmeliaShellIpc::Start(CommandCallback callback) {
  Stop();
  callback_ = std::move(callback);
  socket_path_ = GetSocketPath();
  if (!base::CreateDirectory(socket_path_.DirName())) {
    return false;
  }
  base::DeleteFile(socket_path_);

  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return false;
  }
  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (socket_path_.value().size() >= sizeof(addr.sun_path)) {
    close(fd);
    return false;
  }
  std::strncpy(addr.sun_path, socket_path_.value().c_str(),
               sizeof(addr.sun_path) - 1);
  if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
      listen(fd, 8) != 0) {
    close(fd);
    return false;
  }

  listen_fd_.reset(fd);
  watcher_ = base::FileDescriptorWatcher::WatchReadable(
      listen_fd_.get(),
      base::BindRepeating(&AmeliaShellIpc::OnReadable, base::Unretained(this)));
  return true;
}

void AmeliaShellIpc::Stop() {
  watcher_.reset();
  listen_fd_.reset();
  if (!socket_path_.empty()) {
    base::DeleteFile(socket_path_);
    socket_path_.clear();
  }
}

void AmeliaShellIpc::OnReadable() {
  while (listen_fd_.is_valid()) {
    int client = accept4(listen_fd_.get(), nullptr, nullptr, SOCK_CLOEXEC);
    if (client < 0) {
      break;
    }
    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    char buf[512];
    ssize_t n = read(client, buf, sizeof(buf) - 1);
    if (n > 0) {
      buf[n] = '\0';
      std::string cmd =
          std::string(base::TrimWhitespaceASCII(buf, base::TRIM_ALL));
      if (!cmd.empty() && callback_) {
        callback_.Run(cmd);
      }
      const char ok[] = "OK\n";
      (void)write(client, ok, sizeof(ok) - 1);
    }
    close(client);
  }
}

}
