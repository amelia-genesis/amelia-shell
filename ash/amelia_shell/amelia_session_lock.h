// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_SESSION_LOCK_H_
#define ASH_AMELIA_SHELL_AMELIA_SESSION_LOCK_H_

#include <string>

#include "ash/amelia_shell/amelia_lock_authenticator.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"

namespace ash::amelia {

class AmeliaSessionLock {
 public:
  enum class State {
    Unlocked,
    LockPending,
    Locked,
    Authenticating,
  };

  class LockUi {
   public:
    virtual ~LockUi() = default;
    virtual void SetSessionLocked(bool locked) = 0;
    virtual bool IsLockPresented() const = 0;
  };

  class LogindClient {
   public:
    virtual ~LogindClient() = default;
    virtual void SetLockedHint(bool locked) = 0;
    virtual void AcquireSleepDelay(
        base::OnceCallback<void(base::ScopedFD)> callback) = 0;
    virtual void RequestSuspend() = 0;
  };

  AmeliaSessionLock(LockUi* lock_ui,
                    LogindClient* logind,
                    AmeliaLockAuthenticator* authenticator);
  AmeliaSessionLock(const AmeliaSessionLock&) = delete;
  AmeliaSessionLock& operator=(const AmeliaSessionLock&) = delete;
  ~AmeliaSessionLock();

  void SetHostSession(bool host_session);
  bool host_session() const { return host_session_; }

  State state() const { return state_; }
  bool sleep_delay_held() const { return sleep_delay_fd_.is_valid(); }

  void RequestLock();
  void RequestSuspend();
  void OnLockPresented();
  void OnPrepareForSleep(bool start);
  void AuthenticatePassword(std::string username,
                            std::string password,
                            base::OnceCallback<void(bool)> completion = {});
  void OnAuthenticationResult(bool success);
  void OnLogindUnlock();
  void OnLogindDisconnected();

  static void SetActiveInstance(AmeliaSessionLock* instance);
  static AmeliaSessionLock* GetActiveInstance();

 private:
  void BeginSleep(bool request_suspend);
  void EnsureSleepDelay();
  void ReleaseSleepDelay();
  void OnSleepDelayAcquired(base::ScopedFD fd);
  void MaybeReleaseSleepDelayAndSuspend();
  void ApplyLockedHint();

  const raw_ptr<LockUi> lock_ui_;
  const raw_ptr<LogindClient> logind_;
  const raw_ptr<AmeliaLockAuthenticator> authenticator_;
  bool host_session_ = true;
  bool logind_lost_ = false;
  State state_ = State::Unlocked;
  bool sleep_pending_ = false;
  bool request_suspend_ = false;
  bool sleep_delay_wanted_ = false;
  bool sleep_delay_requested_ = false;
  base::ScopedFD sleep_delay_fd_;
  base::OnceCallback<void(bool)> auth_completion_;
  base::WeakPtrFactory<AmeliaSessionLock> weak_factory_{this};
};

}

#endif
