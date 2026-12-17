#ifndef ASH_AMELIA_SHELL_AMELIA_SHELL_IPC_H_
#define ASH_AMELIA_SHELL_AMELIA_SHELL_IPC_H_

#include <sys/types.h>

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/file_path.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"

namespace ash::amelia {

class AmeliaShellIpc {
 public:
  using CommandCallback = base::RepeatingCallback<std::string(const std::string&)>;
  using CredentialLookup = base::RepeatingCallback<std::optional<uid_t>(int)>;

  AmeliaShellIpc();
  explicit AmeliaShellIpc(CredentialLookup credential_lookup);
  AmeliaShellIpc(const AmeliaShellIpc&) = delete;
  AmeliaShellIpc& operator=(const AmeliaShellIpc&) = delete;
  ~AmeliaShellIpc();

  bool Start(CommandCallback callback);
  void Stop();
  void SetInitialized(bool initialized);
  void SetLocked(bool locked);
  static base::FilePath GetSocketPath();

 private:
  struct Client {
    base::ScopedFD fd;
    std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher;
    base::OneShotTimer timeout;
    std::string request;
    std::string response;
    size_t written = 0;
  };

  void OnReadable();
  void OnClientReadable(int fd);
  void CloseClient(int fd);
  void OnClientWritable(int fd);
  void Respond(int fd, const std::string& response);
  std::string Dispatch(const std::string& command);

  base::FilePath socket_path_;
  base::ScopedFD listen_fd_;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher_;
  std::map<int, std::unique_ptr<Client>> clients_;
  CommandCallback callback_;
  CredentialLookup credential_lookup_;
  std::string session_token_;
  dev_t socket_device_ = 0;
  ino_t socket_inode_ = 0;
  bool initialized_ = false;
  bool locked_ = false;
  bool mandatory_helpers_ready_ = false;
  base::WeakPtrFactory<AmeliaShellIpc> weak_factory_{this};
};

}

#endif
