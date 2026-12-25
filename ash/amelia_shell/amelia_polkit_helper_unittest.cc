#include "ash/amelia_shell/amelia_polkit_helper.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/run_loop.h"
#include "base/test/bind.h"
#include "base/test/task_environment.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

TEST(AmeliaPolkitHelperTest, ParsesAllProtocolLines) {
  auto echo_off = ParsePolkitHelperLine("PAM_PROMPT_ECHO_OFF Password: \n");
  EXPECT_EQ(echo_off.type, PolkitHelperMessageType::kPromptEchoOff);
  EXPECT_EQ(echo_off.text, "Password: ");

  auto echo_on = ParsePolkitHelperLine("PAM_PROMPT_ECHO_ON Code: \r\n");
  EXPECT_EQ(echo_on.type, PolkitHelperMessageType::kPromptEchoOn);
  EXPECT_EQ(echo_on.text, "Code: ");

  auto err = ParsePolkitHelperLine("PAM_ERROR_MSG Authentication failure");
  EXPECT_EQ(err.type, PolkitHelperMessageType::kErrorMsg);
  EXPECT_EQ(err.text, "Authentication failure");

  auto info = ParsePolkitHelperLine("PAM_TEXT_INFO Place finger on reader");
  EXPECT_EQ(info.type, PolkitHelperMessageType::kTextInfo);
  EXPECT_EQ(info.text, "Place finger on reader");

  EXPECT_EQ(ParsePolkitHelperLine("SUCCESS\n").type,
            PolkitHelperMessageType::kSuccess);
  EXPECT_EQ(ParsePolkitHelperLine("FAILURE\n").type,
            PolkitHelperMessageType::kFailure);
  EXPECT_EQ(ParsePolkitHelperLine("UNKNOWN_LINE").type,
            PolkitHelperMessageType::kUnknown);
}

TEST(AmeliaPolkitHelperTest, SecureZeroClearsBuffer) {
  std::string secret = "super-secret-password";
  SecureZeroString(&secret);
  EXPECT_TRUE(secret.empty());
}

TEST(AmeliaPolkitHelperTest, SocketProtocolSendsUserCookieAndPassword) {
  std::string received_user;
  std::string received_cookie;
  std::string received_password;
  bool got_prompt = false;
  PolkitHelperResult result = PolkitHelperResult::kHelperError;
  base::test::TaskEnvironment task_environment;
  base::RunLoop loop;
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath sock_path = temp_dir.GetPath().Append("agent.sock");

  int server_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  ASSERT_GE(server_fd, 0);
  struct sockaddr_un addr {};
  addr.sun_family = AF_UNIX;
  ASSERT_LT(sock_path.value().size(), sizeof(addr.sun_path));
  std::memcpy(addr.sun_path, sock_path.value().c_str(),
              sock_path.value().size() + 1);
  ASSERT_EQ(bind(server_fd, reinterpret_cast<struct sockaddr*>(&addr),
                 sizeof(addr)),
            0);
  ASSERT_EQ(listen(server_fd, 1), 0);

  std::thread server([&]() {
    int client = accept(server_fd, nullptr, nullptr);
    if (client < 0) {
      return;
    }
    auto read_line = [&](std::string* out) {
      out->clear();
      char c = 0;
      while (read(client, &c, 1) == 1) {
        if (c == '\n') {
          return true;
        }
        out->push_back(c);
      }
      return false;
    };
    read_line(&received_user);
    read_line(&received_cookie);
    const char prompt[] = "PAM_PROMPT_ECHO_OFF Password:\n";
    ssize_t ignored1 = send(client, prompt, sizeof(prompt) - 1, MSG_NOSIGNAL);
    (void)ignored1;
    read_line(&received_password);
    const char ok_line[] = "SUCCESS\n";
    ssize_t ignored2 = send(client, ok_line, sizeof(ok_line) - 1, MSG_NOSIGNAL);
    (void)ignored2;
    close(client);
  });

  AmeliaPolkitHelperConfig config;
  config.socket_path = sock_path.value();
  config.helper_paths.clear();
  AmeliaPolkitHelperSession session(config);

  session.Start(
      "alice", "cookie-123",
      base::BindLambdaForTesting([&](bool echo_on, std::string prompt) {
        got_prompt = true;
        EXPECT_FALSE(echo_on);
        EXPECT_EQ(prompt, "Password:");
        session.SubmitResponse("hunter2");
      }),
      base::BindLambdaForTesting([](bool, std::string) {}),
      base::BindLambdaForTesting([&](PolkitHelperResult res, std::string) {
        result = res;
        loop.Quit();
      }));

  loop.Run();
  server.join();
  close(server_fd);

  EXPECT_TRUE(got_prompt);
  EXPECT_EQ(result, PolkitHelperResult::kAuthenticated);
  EXPECT_EQ(received_user, "alice");
  EXPECT_EQ(received_cookie, "cookie-123");
  EXPECT_EQ(received_password, "hunter2");
}

TEST(AmeliaPolkitHelperTest, FallsBackToSetuidHelperScript) {
  PolkitHelperResult result = PolkitHelperResult::kHelperError;
  base::test::TaskEnvironment task_environment;
  base::RunLoop loop;
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath script_path = temp_dir.GetPath().Append("mock-helper.sh");
  const std::string script =
      "#!/bin/sh\n"
      "IFS= read -r cookie\n"
      "echo 'PAM_PROMPT_ECHO_OFF Password:'\n"
      "IFS= read -r pw\n"
      "if [ \"$1\" = \"bob\" ] && [ \"$cookie\" = \"ck-9\" ] && [ \"$pw\" = \"pw-ok\" ]; then\n"
      "  echo 'SUCCESS'\n"
      "else\n"
      "  echo 'FAILURE'\n"
      "fi\n";
  ASSERT_TRUE(base::WriteFile(script_path, script));
  ASSERT_TRUE(base::SetPosixFilePermissions(script_path, 0755));

  AmeliaPolkitHelperConfig config;
  config.socket_path = temp_dir.GetPath().Append("missing.sock").value();
  config.helper_paths = {script_path.value()};
  AmeliaPolkitHelperSession session(config);

  session.Start(
      "bob", "ck-9",
      base::BindLambdaForTesting([&](bool, std::string) {
        session.SubmitResponse("pw-ok");
      }),
      base::BindLambdaForTesting([](bool, std::string) {}),
      base::BindLambdaForTesting([&](PolkitHelperResult res, std::string) {
        result = res;
        loop.Quit();
      }));

  loop.Run();
  EXPECT_EQ(result, PolkitHelperResult::kAuthenticated);
}

TEST(AmeliaPolkitHelperTest, ReportsErrorMessageAndAuthFailure) {
  std::vector<std::pair<bool, std::string>> messages;
  PolkitHelperResult result = PolkitHelperResult::kAuthenticated;
  std::string error_detail;
  base::test::TaskEnvironment task_environment;
  base::RunLoop loop;
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath script_path = temp_dir.GetPath().Append("fail-helper.sh");
  const std::string script =
      "#!/bin/sh\n"
      "IFS= read -r cookie\n"
      "echo 'PAM_TEXT_INFO Checking'\n"
      "echo 'PAM_ERROR_MSG Bad password'\n"
      "echo 'FAILURE'\n";
  ASSERT_TRUE(base::WriteFile(script_path, script));
  ASSERT_TRUE(base::SetPosixFilePermissions(script_path, 0755));

  AmeliaPolkitHelperConfig config;
  config.socket_path = temp_dir.GetPath().Append("missing.sock").value();
  config.helper_paths = {script_path.value()};
  AmeliaPolkitHelperSession session(config);

  session.Start(
      "bob", "ck-fail",
      base::BindLambdaForTesting([](bool, std::string) {}),
      base::BindLambdaForTesting([&](bool is_err, std::string msg) {
        messages.emplace_back(is_err, std::move(msg));
      }),
      base::BindLambdaForTesting(
          [&](PolkitHelperResult res, std::string detail) {
            result = res;
            error_detail = std::move(detail);
            loop.Quit();
          }));

  loop.Run();
  ASSERT_EQ(messages.size(), 2u);
  EXPECT_FALSE(messages[0].first);
  EXPECT_EQ(messages[0].second, "Checking");
  EXPECT_TRUE(messages[1].first);
  EXPECT_EQ(messages[1].second, "Bad password");
  EXPECT_EQ(result, PolkitHelperResult::kAuthFailed);
  EXPECT_EQ(error_detail, "Bad password");
}

TEST(AmeliaPolkitHelperTest, TimesOutWhenHelperStalls) {
  PolkitHelperResult result = PolkitHelperResult::kAuthenticated;
  base::test::TaskEnvironment task_environment;
  base::RunLoop loop;
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath sock_path = temp_dir.GetPath().Append("stall.sock");

  int server_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  ASSERT_GE(server_fd, 0);
  struct sockaddr_un addr {};
  addr.sun_family = AF_UNIX;
  ASSERT_LT(sock_path.value().size(), sizeof(addr.sun_path));
  std::memcpy(addr.sun_path, sock_path.value().c_str(),
              sock_path.value().size() + 1);
  ASSERT_EQ(bind(server_fd, reinterpret_cast<struct sockaddr*>(&addr),
                 sizeof(addr)),
            0);
  ASSERT_EQ(listen(server_fd, 1), 0);

  std::atomic<bool> stop_server{false};
  std::thread server([&]() {
    int client = accept(server_fd, nullptr, nullptr);
    if (client < 0) {
      return;
    }
    while (!stop_server.load()) {
      usleep(10000);
    }
    close(client);
  });

  AmeliaPolkitHelperConfig config;
  config.socket_path = sock_path.value();
  config.helper_paths.clear();
  config.timeout = base::Milliseconds(150);
  AmeliaPolkitHelperSession session(config);

  session.Start(
      "alice", "ck-timeout",
      base::BindLambdaForTesting([](bool, std::string) {}),
      base::BindLambdaForTesting([](bool, std::string) {}),
      base::BindLambdaForTesting([&](PolkitHelperResult res, std::string) {
        result = res;
        loop.Quit();
      }));

  loop.Run();
  stop_server.store(true);
  server.join();
  close(server_fd);
  EXPECT_EQ(result, PolkitHelperResult::kTimedOut);
}

TEST(AmeliaPolkitHelperTest, CancelStopsPendingPrompt) {
  std::atomic<bool> completed{false};
  base::test::TaskEnvironment task_environment;
  base::RunLoop loop;
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath script_path = temp_dir.GetPath().Append("wait-helper.sh");
  const std::string script =
      "#!/bin/sh\n"
      "IFS= read -r cookie\n"
      "echo 'PAM_PROMPT_ECHO_OFF Password:'\n"
      "exec sleep 30\n";
  ASSERT_TRUE(base::WriteFile(script_path, script));
  ASSERT_TRUE(base::SetPosixFilePermissions(script_path, 0755));

  AmeliaPolkitHelperConfig config;
  config.socket_path = temp_dir.GetPath().Append("missing.sock").value();
  config.helper_paths = {script_path.value()};
  AmeliaPolkitHelperSession session(config);

  session.Start(
      "bob", "ck-cancel",
      base::BindLambdaForTesting([&](bool, std::string) {
        session.Cancel();
        loop.Quit();
      }),
      base::BindLambdaForTesting([](bool, std::string) {}),
      base::BindLambdaForTesting([&](PolkitHelperResult, std::string) {
        completed.store(true);
      }));

  loop.Run();
  EXPECT_FALSE(completed.load());
}

}
}
