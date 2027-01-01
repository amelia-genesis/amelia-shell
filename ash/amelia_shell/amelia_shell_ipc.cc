#include "ash/amelia_shell/amelia_shell_ipc.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/time/time.h"

namespace ash::amelia {
namespace {

std::optional<uid_t> LookupCredentials(int fd) {
  struct ucred credentials{};
  socklen_t size = sizeof(credentials);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 ||
      size != sizeof(credentials)) {
    return std::nullopt;
  }
  return credentials.uid;
}

}

AmeliaShellIpc::AmeliaShellIpc()
    : AmeliaShellIpc(base::BindRepeating(&LookupCredentials)) {}

AmeliaShellIpc::AmeliaShellIpc(CredentialLookup credential_lookup)
    : credential_lookup_(std::move(credential_lookup)) {}

AmeliaShellIpc::~AmeliaShellIpc() {
  Stop();
}

base::FilePath AmeliaShellIpc::GetSocketPath() {
  auto env = base::Environment::Create();
  auto session = env->GetVar("AMELIA_SESSION_DIR");
  if (!session || session->empty() || !base::FilePath(*session).IsAbsolute()) {
    return base::FilePath();
  }
  return base::FilePath(*session).Append("control.sock");
}

bool AmeliaShellIpc::Start(CommandCallback callback) {
  Stop();
  auto path = GetSocketPath();
  struct stat directory{};
  if (path.empty() || lstat(path.DirName().value().c_str(), &directory) != 0 ||
      !S_ISDIR(directory.st_mode) || directory.st_uid != getuid() ||
      (directory.st_mode & 0777) != 0700) {
    return false;
  }
  base::ScopedFD fd(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (!fd.is_valid() || path.value().size() >= sizeof(addr.sun_path)) {
    return false;
  }
  std::strncpy(addr.sun_path, path.value().c_str(), sizeof(addr.sun_path) - 1);
  if (bind(fd.get(), reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
    return false;
  }
  socket_path_ = path;
  struct stat socket_stat{};
  if (lstat(path.value().c_str(), &socket_stat) != 0) {
    socket_path_.clear();
    return false;
  }
  socket_device_ = socket_stat.st_dev;
  socket_inode_ = socket_stat.st_ino;
  if (chmod(path.value().c_str(), 0600) != 0 || listen(fd.get(), 8) != 0) {
    Stop();
    return false;
  }
  callback_ = std::move(callback);
  auto env = base::Environment::Create();
  session_token_ = env->GetVar("AMELIA_SESSION_TOKEN").value_or("");
  env->UnSetVar("AMELIA_SESSION_TOKEN");
  listen_fd_ = std::move(fd);
  watcher_ = base::FileDescriptorWatcher::WatchReadable(
      listen_fd_.get(),
      base::BindRepeating(&AmeliaShellIpc::OnReadable, base::Unretained(this)));
  return true;
}

void AmeliaShellIpc::Stop() {
  weak_factory_.InvalidateWeakPtrs();
  clients_.clear();
  watcher_.reset();
  listen_fd_.reset();
  if (!socket_path_.empty()) {
    struct stat socket_stat{};
    if (lstat(socket_path_.value().c_str(), &socket_stat) == 0 &&
        socket_stat.st_dev == socket_device_ &&
        socket_stat.st_ino == socket_inode_) {
      base::DeleteFile(socket_path_);
    }
    socket_path_.clear();
  }
  initialized_ = false;
  locked_ = false;
  mandatory_helpers_ready_ = false;
  session_token_.clear();
  callback_.Reset();
}

void AmeliaShellIpc::SetInitialized(bool initialized) {
  initialized_ = initialized;
}

void AmeliaShellIpc::SetLocked(bool locked) {
  locked_ = locked;
}

void AmeliaShellIpc::OnReadable() {
  for (int accepted = 0; accepted < 16; ++accepted) {
    base::ScopedFD fd(accept4(listen_fd_.get(), nullptr, nullptr,
                             SOCK_CLOEXEC | SOCK_NONBLOCK));
    if (!fd.is_valid()) {
      return;
    }
    auto uid = credential_lookup_.Run(fd.get());
    if (!uid || *uid != getuid() || clients_.size() >= 32) {
      continue;
    }
    int key = fd.get();
    auto client = std::make_unique<Client>();
    client->fd = std::move(fd);
    client->watcher = base::FileDescriptorWatcher::WatchReadable(
        key, base::BindRepeating(&AmeliaShellIpc::OnClientReadable,
                                 weak_factory_.GetWeakPtr(), key));
    client->timeout.Start(
        FROM_HERE, base::Seconds(1),
        base::BindOnce(&AmeliaShellIpc::CloseClient, weak_factory_.GetWeakPtr(), key));
    clients_.emplace(key, std::move(client));
  }
}

void AmeliaShellIpc::CloseClient(int fd) {
  clients_.erase(fd);
}

void AmeliaShellIpc::Respond(int fd, const std::string& response) {
  auto& client = *clients_.at(fd);
  client.response = response.size() <= 4095 ? response + "\n" : "ERR response-too-large\n";
  client.watcher = base::FileDescriptorWatcher::WatchWritable(
      fd, base::BindRepeating(&AmeliaShellIpc::OnClientWritable,
                              weak_factory_.GetWeakPtr(), fd));
  OnClientWritable(fd);
}

void AmeliaShellIpc::OnClientWritable(int fd) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  auto& client = *found->second;
  ssize_t count = send(fd, client.response.data() + client.written,
                       client.response.size() - client.written,
                       MSG_NOSIGNAL | MSG_DONTWAIT);
  if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
    return;
  }
  if (count <= 0) {
    CloseClient(fd);
    return;
  }
  client.written += count;
  if (client.written == client.response.size()) {
    CloseClient(fd);
  }
}

void AmeliaShellIpc::OnClientReadable(int fd) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  char buffer[513];
  ssize_t count = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
  if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
    return;
  }
  if (count <= 0) {
    CloseClient(fd);
    return;
  }
  auto& request = found->second->request;
  request.append(buffer, count);
  auto newline = request.find('\n');
  if (request.size() > 512 ||
      (newline != std::string::npos && newline != request.size() - 1)) {
    Respond(fd, "ERR malformed");
    return;
  }
  for (size_t i = 0; i < request.size(); ++i) {
    unsigned char character = request[i];
    if ((character < 32 || character > 126) &&
        !(character == '\n' && i == request.size() - 1)) {
      Respond(fd, "ERR malformed");
      return;
    }
  }
  if (newline != std::string::npos) {
    Respond(fd, Dispatch(request.substr(0, newline)));
  }
}

std::string AmeliaShellIpc::Dispatch(const std::string& command) {
  if (command == "status") {
    return std::string("{\"schema_version\":1,\"ready\":") +
           (initialized_ && mandatory_helpers_ready_ ? "true" : "false") +
           ",\"locked\":" + (locked_ ? "true" : "false") +
           ",\"mandatory_helpers_ready\":" +
           (mandatory_helpers_ready_ ? "true" : "false") +
           ",\"degraded\":[]}";
  }
  const std::string prefix = "internal:helpers-ready:" + session_token_ + ":";
  if (!session_token_.empty() && command.starts_with(prefix)) {
    const auto value = command.substr(prefix.size());
    if (value != "true" && value != "false") {
      return "ERR malformed";
    }
    mandatory_helpers_ready_ = value == "true";
    return "OK";
  }
  const std::string locked_prefix = "internal:locked:" + session_token_ + ":";
  if (!session_token_.empty() && command.starts_with(locked_prefix)) {
    const auto value = command.substr(locked_prefix.size());
    if (value != "true" && value != "false") {
      return "ERR malformed";
    }
    locked_ = value == "true";
    return "OK";
  }
  if (command.starts_with("internal:")) {
    return "ERR unauthorized";
  }
  if (command.empty()) {
    return "ERR malformed";
  }
  return callback_ ? callback_.Run(command) : "ERR unknown";
}

}
