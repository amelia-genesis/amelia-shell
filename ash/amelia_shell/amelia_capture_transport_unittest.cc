#include "ash/amelia_shell/amelia_capture_transport.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/gfx/geometry/size.h"

namespace ash::amelia {
namespace {

class AmeliaCaptureTransportTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(directory_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")));
    ASSERT_TRUE(base::SetPosixFilePermissions(directory_.GetPath(), 0700));
  }

  void Pump() {
    base::RunLoop loop;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), base::Milliseconds(50));
    loop.Run();
  }

  base::ScopedFD Connect() {
    base::ScopedFD fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    struct sockaddr_un address {};
    address.sun_family = AF_UNIX;
    const std::string path =
        AmeliaCaptureTransport::GetSocketPath(directory_.GetPath()).value();
    if (path.size() >= sizeof(address.sun_path)) {
      ADD_FAILURE() << "Test socket path exceeds Unix socket limit";
      return base::ScopedFD();
    }
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (connect(fd.get(), reinterpret_cast<struct sockaddr*>(&address),
                sizeof(address)) != 0) {
      ADD_FAILURE() << "Cannot connect to capture socket";
      return base::ScopedFD();
    }
    return fd;
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::IO};
  base::ScopedTempDir directory_;
};

TEST_F(AmeliaCaptureTransportTest, LockCancelsPendingCapture) {
  auto pending = std::make_shared<
      std::optional<AmeliaCaptureTransport::ImageCallback>>();
  AmeliaCaptureTransport transport(base::BindRepeating(
      [](std::shared_ptr<std::optional<AmeliaCaptureTransport::ImageCallback>>
             pending,
         AmeliaCaptureTransport::ImageCallback callback)
          -> AmeliaCaptureTransport::CancelCallback {
        *pending = std::move(callback);
        return AmeliaCaptureTransport::CancelCallback();
      },
      pending));
  ASSERT_TRUE(transport.Start(directory_.GetPath()));
  base::ScopedFD client = Connect();
  ASSERT_TRUE(client.is_valid());
  const char request[] = "capture\n";
  ASSERT_EQ(static_cast<ssize_t>(sizeof(request) - 1),
            send(client.get(), request, sizeof(request) - 1, 0));
  Pump();
  ASSERT_TRUE(pending->has_value());

  transport.SetLocked(true);
  Pump();

  char header[64] = {};
  char control[CMSG_SPACE(sizeof(int))] = {};
  struct iovec iov {};
  iov.iov_base = header;
  iov.iov_len = sizeof(header);
  struct msghdr message {};
  message.msg_iov = &iov;
  message.msg_iovlen = 1;
  message.msg_control = control;
  message.msg_controllen = sizeof(control);
  ssize_t received = recvmsg(client.get(), &message, 0);
  ASSERT_GT(received, 0);
  EXPECT_EQ(std::string(header, static_cast<size_t>(received)), "ERR locked\n");
  EXPECT_EQ(message.msg_controllen, 0u);
  EXPECT_EQ(CMSG_FIRSTHDR(&message), nullptr);

  std::move(**pending)
      .Run(AmeliaCaptureTransport::CaptureResult::kSuccess, {1, 2, 3},
           gfx::Size(1, 1));
  Pump();
  char extra[16] = {};
  EXPECT_EQ(recv(client.get(), extra, sizeof(extra), 0), 0);
}

}
}
