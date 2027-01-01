#include "ash/amelia_shell/amelia_capture_transport.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"

namespace ash::amelia {
namespace {

constexpr size_t kMaxRequestBytes = 64;
constexpr size_t kMaxImageBytes = 64 * 1024 * 1024;
constexpr size_t kMaxClients = 8;

int CaptureTimeoutMs() {
  const char* value = std::getenv("AMELIA_PORTAL_REQUEST_TIMEOUT_MS");
  if (value == nullptr || value[0] == '\0') {
    return 60000;
  }
  char* end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0') {
    return 60000;
  }
  if (parsed < 50) {
    parsed = 50;
  }
  if (parsed > 120000) {
    parsed = 120000;
  }
  return static_cast<int>(parsed);
}

std::optional<uid_t> LookupPeerUid(int fd) {
  struct ucred credentials {};
  socklen_t size = sizeof(credentials);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0 ||
      size != sizeof(credentials)) {
    return std::nullopt;
  }
  return credentials.uid;
}

bool WriteAll(int fd, const uint8_t* data, size_t size) {
  size_t written = 0;
  while (written < size) {
    ssize_t count = write(fd, data + written, size - written);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      return false;
    }
    written += static_cast<size_t>(count);
  }
  return true;
}

}

AmeliaCaptureTransport::AmeliaCaptureTransport()
    : AmeliaCaptureTransport(CaptureSource()) {}

AmeliaCaptureTransport::AmeliaCaptureTransport(CaptureSource source)
    : AmeliaCaptureTransport(std::move(source),
                             base::BindRepeating(&LookupPeerUid)) {}

AmeliaCaptureTransport::AmeliaCaptureTransport(CaptureSource source,
                                               PeerLookup peer_lookup)
    : source_(std::move(source)), peer_lookup_(std::move(peer_lookup)) {}

AmeliaCaptureTransport::~AmeliaCaptureTransport() {
  Stop();
}

base::FilePath AmeliaCaptureTransport::GetSocketPath(
    const base::FilePath& session_dir) {
  if (session_dir.empty() || !session_dir.IsAbsolute()) {
    return base::FilePath();
  }
  return session_dir.Append("capture.sock");
}

bool AmeliaCaptureTransport::Start(const base::FilePath& session_dir) {
  Stop();
  base::FilePath path = GetSocketPath(session_dir);
  struct stat directory {};
  if (path.empty() ||
      lstat(session_dir.value().c_str(), &directory) != 0 ||
      !S_ISDIR(directory.st_mode) || directory.st_uid != getuid() ||
      (directory.st_mode & 0777) != 0700) {
    return false;
  }
  base::ScopedFD fd(
      socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  struct sockaddr_un address {};
  address.sun_family = AF_UNIX;
  if (!fd.is_valid() || path.value().size() >= sizeof(address.sun_path)) {
    return false;
  }
  std::strncpy(address.sun_path, path.value().c_str(),
               sizeof(address.sun_path) - 1);
  if (bind(fd.get(), reinterpret_cast<struct sockaddr*>(&address),
           sizeof(address)) != 0) {
    return false;
  }
  socket_path_ = path;
  struct stat socket_stat {};
  if (lstat(path.value().c_str(), &socket_stat) != 0) {
    socket_path_.clear();
    return false;
  }
  socket_device_ = socket_stat.st_dev;
  socket_inode_ = socket_stat.st_ino;
  if (chmod(path.value().c_str(), 0600) != 0 ||
      listen(fd.get(), static_cast<int>(kMaxClients)) != 0) {
    Stop();
    return false;
  }
  listen_fd_ = std::move(fd);
  watcher_ = base::FileDescriptorWatcher::WatchReadable(
      listen_fd_.get(),
      base::BindRepeating(&AmeliaCaptureTransport::OnReadable,
                          base::Unretained(this)));
  return true;
}

void AmeliaCaptureTransport::Stop() {
  weak_factory_.InvalidateWeakPtrs();
  ++lock_generation_;
  CloseAllClients();
  watcher_.reset();
  listen_fd_.reset();
  if (!socket_path_.empty()) {
    struct stat socket_stat {};
    if (lstat(socket_path_.value().c_str(), &socket_stat) == 0 &&
        socket_stat.st_dev == socket_device_ &&
        socket_stat.st_ino == socket_inode_) {
      base::DeleteFile(socket_path_);
    }
    socket_path_.clear();
  }
}

void AmeliaCaptureTransport::SetLocked(bool locked) {
  if (locked_ == locked) {
    return;
  }
  locked_ = locked;
  if (!locked) {
    return;
  }
  ++lock_generation_;
  for (auto& [fd, client] : clients_) {
    if (client->awaiting_capture || client->stream_consent_granted) {
      send(fd, "ERR locked\n", 11, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
  }
  CloseAllClients();
}

void AmeliaCaptureTransport::CloseAllClients() {
  std::vector<CancelCallback> cancellations;
  for (auto& entry : clients_) {
    if (entry.second->awaiting_capture && entry.second->cancel_callback) {
      cancellations.push_back(std::move(entry.second->cancel_callback));
    }
  }
  clients_.clear();
  for (auto& cancel : cancellations) {
    if (cancel) {
      std::move(cancel).Run();
    }
  }
}

void AmeliaCaptureTransport::CloseClient(int fd) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  CancelCallback cancel;
  if (found->second->awaiting_capture) {
    cancel = std::move(found->second->cancel_callback);
  }
  clients_.erase(found);
  if (cancel) {
    std::move(cancel).Run();
  }
}

void AmeliaCaptureTransport::OnReadable() {
  for (size_t accepted = 0; accepted < kMaxClients; ++accepted) {
    base::ScopedFD fd(
        accept4(listen_fd_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
    if (!fd.is_valid()) {
      return;
    }
    auto uid = peer_lookup_.Run(fd.get());
    if (!uid || *uid != getuid() || clients_.size() >= kMaxClients) {
      continue;
    }
    int key = fd.get();
    auto client = std::make_unique<Client>();
    client->fd = std::move(fd);
    client->watcher = base::FileDescriptorWatcher::WatchReadable(
        key, base::BindRepeating(&AmeliaCaptureTransport::OnClientReadable,
                                 weak_factory_.GetWeakPtr(), key));
    client->timeout.Start(
        FROM_HERE, base::Milliseconds(CaptureTimeoutMs()),
        base::BindOnce(&AmeliaCaptureTransport::OnClientTimeout,
                       weak_factory_.GetWeakPtr(), key));
    clients_.emplace(key, std::move(client));
  }
}

void AmeliaCaptureTransport::OnClientTimeout(int fd) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  CancelCallback cancel;
  if (found->second->awaiting_capture) {
    cancel = std::move(found->second->cancel_callback);
  }
  RespondError(fd, "ERR timeout\n");
  if (cancel) {
    std::move(cancel).Run();
  }
}

void AmeliaCaptureTransport::OnClientReadable(int fd) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  char buffer[65];
  ssize_t count = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
  if (count < 0 && (errno == EAGAIN || errno == EINTR)) {
    return;
  }
  if (count <= 0) {
    CloseClient(fd);
    return;
  }
  auto& client = *found->second;
  if (client.awaiting_capture) {
    return;
  }
  client.request.append(buffer, static_cast<size_t>(count));
  if (client.request.size() > kMaxRequestBytes) {
    RespondError(fd, "ERR malformed\n");
    return;
  }
  for (size_t i = 0; i < client.request.size(); ++i) {
    unsigned char character = static_cast<unsigned char>(client.request[i]);
    if ((character < 32 || character > 126) &&
        !(character == '\n' && i == client.request.size() - 1)) {
      RespondError(fd, "ERR malformed\n");
      return;
    }
  }
  auto newline = client.request.find('\n');
  if (newline == std::string::npos) {
    return;
  }
  std::string command = client.request.substr(0, newline);
  if (newline != client.request.size() - 1 ||
      (command != "capture" && command != "stream")) {
    RespondError(fd, "ERR malformed\n");
    return;
  }
  HandleCaptureRequest(fd);
}

void AmeliaCaptureTransport::HandleCaptureRequest(int fd) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  auto& client = *found->second;
  if (locked_) {
    RespondError(fd, "ERR locked\n");
    return;
  }
  if (source_.is_null()) {
    RespondError(fd, "ERR failed\n");
    return;
  }
  client.awaiting_capture = true;
  client.timeout.Start(
      FROM_HERE, base::Milliseconds(CaptureTimeoutMs()),
      base::BindOnce(&AmeliaCaptureTransport::OnClientTimeout,
                     weak_factory_.GetWeakPtr(), fd));
  uint64_t generation = ++next_capture_generation_;
  client.capture_generation = generation;
  client.lock_generation_at_start = lock_generation_;
  Client* client_ptr = &client;
  const bool is_stream = client.request == "stream\n";
  const bool consent_granted =
      is_stream && client.stream_consent_granted;
  CancelCallback cancel = source_.Run(
      base::BindOnce(&AmeliaCaptureTransport::OnCaptureResult,
                     weak_factory_.GetWeakPtr(), fd, generation),
      consent_granted,
      is_stream ? CaptureKind::kStream : CaptureKind::kSnapshot);
  auto still = clients_.find(fd);
  if (still != clients_.end() && still->second.get() == client_ptr &&
      cancel) {
    still->second->cancel_callback = std::move(cancel);
  }
}

void AmeliaCaptureTransport::OnCaptureResult(int fd,
                                             uint64_t generation,
                                             CaptureResult result,
                                             std::vector<uint8_t> image,
                                             const gfx::Size& size) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  auto& client = *found->second;
  if (!client.awaiting_capture || client.capture_generation != generation ||
      client.lock_generation_at_start != lock_generation_) {
    return;
  }
  if (locked_) {
    RespondError(fd, "ERR locked\n");
    return;
  }
  if (result == CaptureResult::kCancelled) {
    RespondError(fd, "ERR cancelled\n");
    return;
  }
  if (result != CaptureResult::kSuccess || image.empty() || size.IsEmpty() ||
      image.size() > kMaxImageBytes) {
    RespondError(fd, "ERR failed\n");
    return;
  }
  int image_fd = memfd_create("amelia-capture", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (image_fd < 0) {
    RespondError(fd, "ERR failed\n");
    return;
  }
  base::ScopedFD scoped_image_fd(image_fd);
  if (!WriteAll(image_fd, image.data(), image.size()) ||
      lseek(image_fd, 0, SEEK_SET) != 0) {
    RespondError(fd, "ERR failed\n");
    return;
  }
  if (fcntl(image_fd, F_ADD_SEALS,
            F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL) != 0) {
    RespondError(fd, "ERR failed\n");
    return;
  }
  std::string header = "OK " + base::NumberToString(size.width()) + " " +
                       base::NumberToString(size.height()) + " " +
                       base::NumberToString(image.size()) + "\n";
  struct msghdr message {};
  struct iovec iov {};
  iov.iov_base = const_cast<char*>(header.data());
  iov.iov_len = header.size();
  message.msg_iov = &iov;
  message.msg_iovlen = 1;
  char control[CMSG_SPACE(sizeof(int))] {};
  message.msg_control = control;
  message.msg_controllen = sizeof(control);
  struct cmsghdr* cmsg = CMSG_FIRSTHDR(&message);
  cmsg->cmsg_level = SOL_SOCKET;
  cmsg->cmsg_type = SCM_RIGHTS;
  cmsg->cmsg_len = CMSG_LEN(sizeof(int));
  std::memcpy(CMSG_DATA(cmsg), &image_fd, sizeof(int));
  ssize_t sent = sendmsg(fd, &message, MSG_NOSIGNAL | MSG_DONTWAIT);
  if (sent != static_cast<ssize_t>(header.size())) {
    RespondError(fd, "ERR failed\n");
    return;
  }
  if (client.request == "stream\n") {
    client.stream_consent_granted = true;
    client.awaiting_capture = false;
    client.cancel_callback = CancelCallback();
    client.timeout.Start(
        FROM_HERE, base::Milliseconds(40),
        base::BindOnce(&AmeliaCaptureTransport::HandleCaptureRequest,
                       weak_factory_.GetWeakPtr(), fd));
    return;
  }
  clients_.erase(found);
}

void AmeliaCaptureTransport::RespondError(int fd, const char* text) {
  auto found = clients_.find(fd);
  if (found == clients_.end()) {
    return;
  }
  size_t length = std::strlen(text);
  size_t written = 0;
  while (written < length) {
    ssize_t count = send(fd, text + written, length - written,
                         MSG_NOSIGNAL | MSG_DONTWAIT);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    written += static_cast<size_t>(count);
  }
  clients_.erase(found);
}

}
