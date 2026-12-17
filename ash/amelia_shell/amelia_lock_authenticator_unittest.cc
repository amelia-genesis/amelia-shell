#include "ash/amelia_shell/amelia_lock_authenticator.h"

#include <atomic>
#include <thread>

#include "base/functional/bind.h"
#include "base/run_loop.h"
#include "base/synchronization/waitable_event.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

TEST(AmeliaLockAuthenticatorTest, EmptyPasswordFailsWithoutCallingBackend) {
  base::test::TaskEnvironment task_environment;
  std::atomic_bool backend_called = false;
  AmeliaLockAuthenticator authenticator(base::BindRepeating(
      [](std::atomic_bool* called, std::string username, std::string password) {
        called->store(true);
        return true;
      },
      &backend_called));
  bool success = true;
  authenticator.AuthenticatePassword(
      "user", "",
      base::BindOnce([](bool* result, bool value) { *result = value; },
                     &success));
  EXPECT_FALSE(success);
  EXPECT_FALSE(backend_called.load());
}

TEST(AmeliaLockAuthenticatorTest, BackendCompletesOnCallerSequence) {
  base::test::TaskEnvironment task_environment;
  const auto caller_thread = std::this_thread::get_id();
  AmeliaLockAuthenticator authenticator(base::BindRepeating(
      [](std::string username, std::string password) { return true; }));
  base::RunLoop run_loop;
  bool success = false;
  std::thread::id callback_thread;
  authenticator.AuthenticatePassword(
      "user", "secret",
      base::BindOnce(
          [](base::RunLoop* run_loop, bool* success,
             std::thread::id* callback_thread, std::thread::id caller_thread,
             bool value) {
            *success = value;
            *callback_thread = std::this_thread::get_id();
            EXPECT_EQ(*callback_thread, caller_thread);
            run_loop->Quit();
          },
          &run_loop, &success, &callback_thread, caller_thread));
  run_loop.Run();
  EXPECT_TRUE(success);
  EXPECT_EQ(callback_thread, caller_thread);
}

TEST(AmeliaLockAuthenticatorTest, RejectsConcurrentAuthentication) {
  base::test::TaskEnvironment task_environment;
  base::WaitableEvent release_backend;
  AmeliaLockAuthenticator authenticator(base::BindRepeating(
      [](base::WaitableEvent* release, std::string username,
         std::string password) {
        release->Wait();
        return true;
      },
      &release_backend));
  base::RunLoop run_loop;
  bool first_success = false;
  bool second_success = true;
  authenticator.AuthenticatePassword(
      "user", "secret",
      base::BindOnce(
          [](base::RunLoop* loop, bool* success, bool value) {
            *success = value;
            loop->Quit();
          },
          &run_loop, &first_success));
  authenticator.AuthenticatePassword(
      "user", "secret",
      base::BindOnce([](bool* success, bool value) { *success = value; },
                     &second_success));
  EXPECT_FALSE(second_success);
  release_backend.Signal();
  run_loop.Run();
  EXPECT_TRUE(first_success);
}

TEST(AmeliaLockAuthenticatorTest, DestroyedDuringPendingRequestDropsReply) {
  base::test::TaskEnvironment task_environment;
  base::WaitableEvent entered;
  base::WaitableEvent release_backend;
  base::WaitableEvent finished_backend;
  bool callback_ran = false;
  {
    AmeliaLockAuthenticator authenticator(base::BindRepeating(
        [](base::WaitableEvent* entered, base::WaitableEvent* release,
           base::WaitableEvent* finished, std::string username,
           std::string password) {
          entered->Signal();
          release->Wait();
          finished->Signal();
          return true;
        },
        &entered, &release_backend, &finished_backend));
    authenticator.AuthenticatePassword(
        "user", "secret",
        base::BindOnce([](bool* ran, bool) { *ran = true; }, &callback_ran));
    entered.Wait();
    EXPECT_FALSE(callback_ran);
  }
  release_backend.Signal();
  finished_backend.Wait();
  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(callback_ran);
}

}
}
