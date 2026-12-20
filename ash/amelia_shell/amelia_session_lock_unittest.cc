#include "ash/amelia_shell/amelia_session_lock.h"

#include <fcntl.h>
#include <unistd.h>

#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_lock_authenticator.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/run_loop.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

class FakeLockUi final : public AmeliaSessionLock::LockUi {
 public:
  void SetSessionLocked(bool locked) override {
    locked_ = locked;
    if (!locked) {
      presented_ = false;
    }
    locked_history_.push_back(locked);
  }

  bool IsLockPresented() const override { return presented_; }

  void Present() { presented_ = true; }
  bool locked() const { return locked_; }
  bool ever_unlocked() const {
    for (bool locked : locked_history_) {
      if (!locked) {
        return true;
      }
    }
    return false;
  }

 private:
  bool locked_ = false;
  bool presented_ = false;
  std::vector<bool> locked_history_;
};

class FakeLogindClient final : public AmeliaSessionLock::LogindClient {
 public:
  void SetLockedHint(bool locked) override {
    locked_hint_history_.push_back(locked);
  }

  void AcquireSleepDelay(
      base::OnceCallback<void(base::ScopedFD)> callback) override {
    ++acquire_count_;
    pending_delay_ = std::move(callback);
  }

  void RequestSuspend() override { ++suspend_count_; }

  void DeliverSleepDelay() {
    ASSERT_TRUE(pending_delay_);
    base::ScopedFD fd(open("/dev/null", O_RDONLY));
    std::move(pending_delay_).Run(std::move(fd));
  }

  int acquire_count() const { return acquire_count_; }
  int suspend_count() const { return suspend_count_; }
  int locked_hint_count() const {
    return static_cast<int>(locked_hint_history_.size());
  }
  bool received_unlocked_hint() const {
    for (bool locked : locked_hint_history_) {
      if (!locked) {
        return true;
      }
    }
    return false;
  }

 private:
  int acquire_count_ = 0;
  int suspend_count_ = 0;
  base::OnceCallback<void(base::ScopedFD)> pending_delay_;
  std::vector<bool> locked_hint_history_;
};

TEST(AmeliaSessionLockTest, SleepWaitsForPresentedLock) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestSuspend();
  EXPECT_EQ(1, logind.acquire_count());
  EXPECT_EQ(AmeliaSessionLock::State::LockPending, lock.state());
  EXPECT_TRUE(ui.locked());

  logind.DeliverSleepDelay();
  EXPECT_TRUE(lock.sleep_delay_held());
  EXPECT_EQ(0, logind.suspend_count());

  ui.Present();
  lock.OnLockPresented();
  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(lock.sleep_delay_held());
  EXPECT_EQ(1, logind.suspend_count());
}

TEST(AmeliaSessionLockTest, ExternalSleepDoesNotRequestSuspendAgain) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(1, logind.acquire_count());
  EXPECT_EQ(AmeliaSessionLock::State::LockPending, lock.state());

  logind.DeliverSleepDelay();
  EXPECT_TRUE(lock.sleep_delay_held());

  ui.Present();
  lock.OnLockPresented();
  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(lock.sleep_delay_held());
  EXPECT_EQ(0, logind.suspend_count());
}

TEST(AmeliaSessionLockTest, LockedSessionSleepReleasesInhibitorWithoutSuspend) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();
  ASSERT_EQ(AmeliaSessionLock::State::Locked, lock.state());

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(1, logind.acquire_count());
  logind.DeliverSleepDelay();

  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(lock.sleep_delay_held());
  EXPECT_EQ(0, logind.suspend_count());
}

TEST(AmeliaSessionLockTest, LockedSessionSuspendRequestReleasesInhibitorOnce) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();
  ASSERT_EQ(AmeliaSessionLock::State::Locked, lock.state());

  lock.RequestSuspend();
  EXPECT_EQ(1, logind.acquire_count());
  logind.DeliverSleepDelay();

  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(lock.sleep_delay_held());
  EXPECT_EQ(1, logind.suspend_count());
}

TEST(AmeliaSessionLockTest, AuthenticatingSessionSleepReleasesInhibitor) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();
  ASSERT_EQ(AmeliaSessionLock::State::Locked, lock.state());

  base::RunLoop run_loop;
  lock.AuthenticatePassword(
      "user", "secret",
      base::BindOnce([](base::RunLoop* loop, bool) { loop->Quit(); },
                     &run_loop));
  ASSERT_EQ(AmeliaSessionLock::State::Authenticating, lock.state());

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(1, logind.acquire_count());
  logind.DeliverSleepDelay();

  EXPECT_EQ(AmeliaSessionLock::State::Authenticating, lock.state());
  EXPECT_FALSE(lock.sleep_delay_held());
  EXPECT_EQ(0, logind.suspend_count());

  run_loop.Run();
}

TEST(AmeliaSessionLockTest, DeliveredDelayAfterLogindLossIsReleased) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(1, logind.acquire_count());

  lock.OnLogindDisconnected();
  logind.DeliverSleepDelay();

  EXPECT_FALSE(lock.sleep_delay_held());
  EXPECT_EQ(0, logind.suspend_count());
}

TEST(AmeliaSessionLockTest, FailedAuthenticationStaysLocked) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return false; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();
  ASSERT_EQ(AmeliaSessionLock::State::Locked, lock.state());

  base::RunLoop run_loop;
  lock.AuthenticatePassword(
      "user", "wrong",
      base::BindOnce([](base::RunLoop* loop, bool) { loop->Quit(); },
                     &run_loop));
  EXPECT_EQ(AmeliaSessionLock::State::Authenticating, lock.state());
  run_loop.Run();

  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(ui.ever_unlocked());
  EXPECT_FALSE(logind.received_unlocked_hint());
}

TEST(AmeliaSessionLockTest, LogindUnlockDoesNotAuthenticate) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  bool backend_called = false;
  AmeliaLockAuthenticator authenticator(base::BindRepeating(
      [](bool* called, std::string, std::string) {
        *called = true;
        return true;
      },
      &backend_called));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();
  ASSERT_EQ(AmeliaSessionLock::State::Locked, lock.state());

  lock.OnLogindUnlock();
  base::RunLoop().RunUntilIdle();

  EXPECT_FALSE(backend_called);
  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(ui.ever_unlocked());
  EXPECT_FALSE(logind.received_unlocked_hint());
}

TEST(AmeliaSessionLockTest, LostBusDoesNotUnlock) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();
  ASSERT_EQ(AmeliaSessionLock::State::Locked, lock.state());

  lock.OnLogindDisconnected();

  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_FALSE(ui.ever_unlocked());
  EXPECT_FALSE(logind.received_unlocked_hint());
}

TEST(AmeliaSessionLockTest, RepeatedSleepSignalsAreIdempotent) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(1, logind.acquire_count());
  EXPECT_EQ(AmeliaSessionLock::State::LockPending, lock.state());

  logind.DeliverSleepDelay();
  EXPECT_TRUE(lock.sleep_delay_held());

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(1, logind.acquire_count());
  EXPECT_TRUE(lock.sleep_delay_held());
  EXPECT_EQ(0, logind.suspend_count());

  ui.Present();
  lock.OnLockPresented();
  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
  EXPECT_EQ(1, logind.acquire_count());
  EXPECT_EQ(0, logind.suspend_count());
  EXPECT_FALSE(lock.sleep_delay_held());
}

TEST(AmeliaSessionLockTest, NestedSessionDoesNotBindHost) {
  base::test::TaskEnvironment task_environment;
  FakeLockUi ui;
  FakeLogindClient logind;
  AmeliaLockAuthenticator authenticator(
      base::BindRepeating([](std::string, std::string) { return true; }));
  AmeliaSessionLock lock(&ui, &logind, &authenticator);
  lock.SetHostSession(false);

  lock.RequestLock();
  ui.Present();
  lock.OnLockPresented();

  EXPECT_EQ(0, logind.acquire_count());
  EXPECT_EQ(0, logind.suspend_count());
  EXPECT_FALSE(logind.received_unlocked_hint());
  EXPECT_EQ(0, logind.locked_hint_count());

  lock.OnPrepareForSleep(true);
  EXPECT_EQ(0, logind.acquire_count());
  EXPECT_EQ(0, logind.suspend_count());

  lock.OnLogindUnlock();
  EXPECT_EQ(AmeliaSessionLock::State::Locked, lock.state());
}

}
}
