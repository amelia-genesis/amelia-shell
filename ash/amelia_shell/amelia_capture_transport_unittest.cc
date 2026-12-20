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

using ConsentCall =
    std::pair<bool, AmeliaCaptureTransport::CaptureKind>;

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
         AmeliaCaptureTransport::ImageCallback callback, bool,
         AmeliaCaptureTransport::CaptureKind)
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

TEST_F(AmeliaCaptureTransportTest, StreamConsentIsGrantedOncePerClient) {
  auto calls = std::make_shared<std::vector<ConsentCall>>();
  AmeliaCaptureTransport transport(base::BindRepeating(
      [](std::shared_ptr<std::vector<ConsentCall>> calls,
         AmeliaCaptureTransport::ImageCallback callback, bool consent_granted,
         AmeliaCaptureTransport::CaptureKind kind)
          -> AmeliaCaptureTransport::CancelCallback {
        calls->emplace_back(consent_granted, kind);
        std::move(callback)
            .Run(AmeliaCaptureTransport::CaptureResult::kSuccess, {1, 2, 3},
                 gfx::Size(1, 1));
        return AmeliaCaptureTransport::CancelCallback();
      },
      calls));
  ASSERT_TRUE(transport.Start(directory_.GetPath()));
  const char stream[] = "stream\n";
  const char capture[] = "capture\n";
  base::ScopedFD first = Connect();
  ASSERT_TRUE(first.is_valid());
  ASSERT_EQ(static_cast<ssize_t>(sizeof(stream) - 1),
            send(first.get(), stream, sizeof(stream) - 1, 0));
  Pump();
  ASSERT_GE(calls->size(), 2u);
  EXPECT_FALSE(calls->at(0).first);
  EXPECT_EQ(calls->at(0).second, AmeliaCaptureTransport::CaptureKind::kStream);
  for (size_t i = 1; i < calls->size(); ++i) {
    EXPECT_TRUE(calls->at(i).first);
    EXPECT_EQ(calls->at(i).second,
              AmeliaCaptureTransport::CaptureKind::kStream);
  }
  first.reset();
  Pump();
  const size_t new_stream_mark = calls->size();
  base::ScopedFD second = Connect();
  ASSERT_TRUE(second.is_valid());
  ASSERT_EQ(static_cast<ssize_t>(sizeof(stream) - 1),
            send(second.get(), stream, sizeof(stream) - 1, 0));
  Pump();
  ASSERT_GT(calls->size(), new_stream_mark);
  EXPECT_FALSE(calls->at(new_stream_mark).first);
  EXPECT_EQ(calls->at(new_stream_mark).second,
            AmeliaCaptureTransport::CaptureKind::kStream);
  second.reset();
  Pump();
  const size_t capture_mark = calls->size();
  base::ScopedFD third = Connect();
  ASSERT_TRUE(third.is_valid());
  ASSERT_EQ(static_cast<ssize_t>(sizeof(capture) - 1),
            send(third.get(), capture, sizeof(capture) - 1, 0));
  Pump();
  ASSERT_GT(calls->size(), capture_mark);
  EXPECT_FALSE(calls->at(capture_mark).first);
  EXPECT_EQ(calls->at(capture_mark).second,
            AmeliaCaptureTransport::CaptureKind::kSnapshot);
}

}
}
