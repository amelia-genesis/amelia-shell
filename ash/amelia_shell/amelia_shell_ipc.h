#ifndef ASH_AMELIA_SHELL_AMELIA_SHELL_IPC_H_
#define ASH_AMELIA_SHELL_AMELIA_SHELL_IPC_H_

#include <memory>
#include <string>

#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/file_path.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"

namespace ash::amelia {

class AmeliaShellIpc {
 public:
  using CommandCallback = base::RepeatingCallback<void(const std::string&)>;

  AmeliaShellIpc();
  AmeliaShellIpc(const AmeliaShellIpc&) = delete;
  AmeliaShellIpc& operator=(const AmeliaShellIpc&) = delete;
  ~AmeliaShellIpc();

  bool Start(CommandCallback callback);
  void Stop();

  static base::FilePath GetSocketPath();

 private:
  void OnReadable();

  base::FilePath socket_path_;
  base::ScopedFD listen_fd_;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher_;
  CommandCallback callback_;
};

}

#endif
