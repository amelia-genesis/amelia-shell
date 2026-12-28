#ifndef ASH_AMELIA_SHELL_AMELIA_CAPTURE_TRANSPORT_H_
#define ASH_AMELIA_SHELL_AMELIA_CAPTURE_TRANSPORT_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_descriptor_watcher_posix.h"
#include "base/files/file_path.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "ui/gfx/geometry/size.h"

namespace ash::amelia {

class AmeliaCaptureTransport {
 public:
  enum class CaptureResult {
    kSuccess,
    kCancelled,
    kFailed,
  };
  enum class CaptureKind {
    kSnapshot,
    kStream,
  };
  using ImageCallback = base::OnceCallback<void(
      CaptureResult result,
      std::vector<uint8_t> image,
      const gfx::Size& size)>;
  using CancelCallback = base::OnceClosure;
  using CaptureSource =
      base::RepeatingCallback<CancelCallback(ImageCallback, bool, CaptureKind)>;
  using PeerLookup = base::RepeatingCallback<std::optional<uid_t>(int)>;

  AmeliaCaptureTransport();
  explicit AmeliaCaptureTransport(CaptureSource source);
  AmeliaCaptureTransport(CaptureSource source, PeerLookup peer_lookup);
  AmeliaCaptureTransport(const AmeliaCaptureTransport&) = delete;
  AmeliaCaptureTransport& operator=(const AmeliaCaptureTransport&) = delete;
  ~AmeliaCaptureTransport();

  bool Start(const base::FilePath& session_dir);
  void Stop();
  void SetLocked(bool locked);
  bool is_locked() const { return locked_; }
  bool is_running() const { return listen_fd_.is_valid(); }
  static base::FilePath GetSocketPath(const base::FilePath& session_dir);

 private:
  struct Client {
    base::ScopedFD fd;
    std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher;
    base::OneShotTimer timeout;
    std::string request;
    bool awaiting_capture = false;
    bool stream_consent_granted = false;
    uint64_t capture_generation = 0;
    uint64_t lock_generation_at_start = 0;
    CancelCallback cancel_callback;
  };

  void OnReadable();
  void OnClientReadable(int fd);
  void OnClientTimeout(int fd);
  void HandleCaptureRequest(int fd);
  void OnCaptureResult(int fd,
                       uint64_t generation,
                       CaptureResult result,
                       std::vector<uint8_t> image,
                       const gfx::Size& size);
  void RespondError(int fd, const char* text);
  void CloseClient(int fd);
  void CloseAllClients();

  CaptureSource source_;
  PeerLookup peer_lookup_;
  base::FilePath socket_path_;
  base::ScopedFD listen_fd_;
  std::unique_ptr<base::FileDescriptorWatcher::Controller> watcher_;
  std::map<int, std::unique_ptr<Client>> clients_;
  dev_t socket_device_ = 0;
  ino_t socket_inode_ = 0;
  uint64_t next_capture_generation_ = 0;
  uint64_t lock_generation_ = 0;
  bool locked_ = false;
  base::WeakPtrFactory<AmeliaCaptureTransport> weak_factory_{this};
};

}

#endif
