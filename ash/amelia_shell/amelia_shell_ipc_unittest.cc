#include "ash/amelia_shell/amelia_shell_ipc.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <memory>
#include <string>

#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

class AmeliaShellIpcTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(directory_.CreateUniqueTempDirUnderPath(base::FilePath("/tmp")));
    ASSERT_TRUE(base::SetPosixFilePermissions(directory_.GetPath(), 0700));
    previous_session_ = environment_->GetVar("AMELIA_SESSION_DIR");
    previous_token_ = environment_->GetVar("AMELIA_SESSION_TOKEN");
    environment_->SetVar("AMELIA_SESSION_DIR", directory_.GetPath().value());
    environment_->SetVar("AMELIA_SESSION_TOKEN", "test-token");
  }

  void TearDown() override {
    ipc_.Stop();
    if (previous_session_) {
      environment_->SetVar("AMELIA_SESSION_DIR", *previous_session_);
    } else {
      environment_->UnSetVar("AMELIA_SESSION_DIR");
    }
    if (previous_token_) {
      environment_->SetVar("AMELIA_SESSION_TOKEN", *previous_token_);
    } else {
      environment_->UnSetVar("AMELIA_SESSION_TOKEN");
    }
  }

  AmeliaShellIpc::CommandCallback Callback() {
    return base::BindRepeating([](const std::string& command) -> std::string {
      return command == "open:settings" ? "OK" : "ERR unknown";
    });
  }

  base::ScopedFD Connect() {
    base::ScopedFD fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
    struct sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const auto path = AmeliaShellIpc::GetSocketPath().value();
    if (path.size() >= sizeof(address.sun_path)) {
      ADD_FAILURE() << "Test socket path exceeds Unix socket limit";
      return base::ScopedFD();
    }
    std::strncpy(address.sun_path, path.c_str(), sizeof(address.sun_path) - 1);
    if (connect(fd.get(), reinterpret_cast<struct sockaddr*>(&address),
                sizeof(address)) != 0) {
      ADD_FAILURE() << "Cannot connect to test socket";
      return base::ScopedFD();
    }
    return fd;
  }

  void Pump() {
    base::RunLoop loop;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, loop.QuitClosure(), base::Milliseconds(30));
    loop.Run();
  }

  std::string Request(const std::string& command) {
    auto fd = Connect();
    if (!fd.is_valid()) {
      return "";
    }
    EXPECT_EQ(send(fd.get(), command.data(), command.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(command.size()));
    Pump();
    char response[4096];
    ssize_t count = recv(fd.get(), response, sizeof(response), MSG_DONTWAIT);
    return count > 0 ? std::string(response, count) : "";
  }

  base::test::TaskEnvironment task_environment_{
      base::test::TaskEnvironment::MainThreadType::IO};
  std::unique_ptr<base::Environment> environment_ = base::Environment::Create();
  base::ScopedTempDir directory_;
  std::optional<std::string> previous_session_;
  std::optional<std::string> previous_token_;
  AmeliaShellIpc ipc_;
};

TEST_F(AmeliaShellIpcTest, SilentPeerDoesNotBlockUi) {
  ASSERT_TRUE(ipc_.Start(Callback()));
  auto silent = Connect();
  ASSERT_TRUE(silent.is_valid());
  auto started = base::TimeTicks::Now();
  Pump();
  EXPECT_LT(base::TimeTicks::Now() - started, base::Milliseconds(150));
  EXPECT_EQ(Request("open:settings\n"), "OK\n");
}

TEST_F(AmeliaShellIpcTest, ForeignPeerRejected) {
  bool lookup_called = false;
  AmeliaShellIpc foreign(base::BindRepeating(
      [](bool* called, int fd) -> std::optional<uid_t> {
        *called = true;
        return getuid() + 1;
      },
      &lookup_called));
  ASSERT_TRUE(foreign.Start(Callback()));
  EXPECT_EQ(Request("open:settings\n"), "");
  EXPECT_TRUE(lookup_called);
}

TEST_F(AmeliaShellIpcTest, MalformedOversizedAndUnknownCommandsFail) {
  ASSERT_TRUE(ipc_.Start(Callback()));
  EXPECT_EQ(Request("unknown\n"), "ERR unknown\n");
  EXPECT_EQ(Request("\n"), "ERR malformed\n");
  EXPECT_EQ(Request("status\nstatus\n"), "ERR malformed\n");
  EXPECT_EQ(Request(std::string("bad\0command\n", 12)), "ERR malformed\n");
  EXPECT_EQ(Request(std::string(512, 'x') + "\n"), "ERR malformed\n");
}

TEST_F(AmeliaShellIpcTest, ReadinessRequiresInitializationAndAuthenticatedHelpers) {
  ASSERT_TRUE(ipc_.Start(Callback()));
  EXPECT_NE(Request("status\n").find("\"ready\":false"), std::string::npos);
  EXPECT_EQ(Request("internal:helpers-ready:wrong:true\n"), "ERR unauthorized\n");
  ipc_.SetInitialized(true);
  EXPECT_NE(Request("status\n").find("\"ready\":false"), std::string::npos);
  EXPECT_EQ(Request("internal:helpers-ready:test-token:true\n"), "OK\n");
  EXPECT_NE(Request("status\n").find("\"ready\":true"), std::string::npos);
  EXPECT_EQ(Request("internal:helpers-ready:test-token:false\n"), "OK\n");
  EXPECT_NE(Request("status\n").find("\"ready\":false"), std::string::npos);
}

TEST_F(AmeliaShellIpcTest, MissingSessionAndExistingSocketArePreserved) {
  environment_->UnSetVar("AMELIA_SESSION_DIR");
  EXPECT_TRUE(AmeliaShellIpc::GetSocketPath().empty());
  EXPECT_FALSE(ipc_.Start(Callback()));
  environment_->SetVar("AMELIA_SESSION_DIR", directory_.GetPath().value());
  ASSERT_TRUE(ipc_.Start(Callback()));
  auto path = AmeliaShellIpc::GetSocketPath();
  {
    AmeliaShellIpc second;
    EXPECT_FALSE(second.Start(Callback()));
  }
  EXPECT_TRUE(base::PathExists(path));
  EXPECT_EQ(Request("open:settings\n"), "OK\n");
  struct stat socket_stat{};
  ASSERT_EQ(stat(path.value().c_str(), &socket_stat), 0);
  EXPECT_EQ(socket_stat.st_mode & 0777, 0600);
}

}
}
