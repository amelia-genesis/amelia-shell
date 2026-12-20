// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_session_lock.h"

#include <string>
#include <utility>

#include "base/functional/bind.h"

namespace ash::amelia {
namespace {

AmeliaSessionLock* g_active_instance = nullptr;

}

AmeliaSessionLock::AmeliaSessionLock(LockUi* lock_ui,
                                     LogindClient* logind,
                                     AmeliaLockAuthenticator* authenticator)
    : lock_ui_(lock_ui), logind_(logind), authenticator_(authenticator) {}

AmeliaSessionLock::~AmeliaSessionLock() {
  if (g_active_instance == this) {
    g_active_instance = nullptr;
  }
}

void AmeliaSessionLock::SetHostSession(bool host_session) {
  host_session_ = host_session;
}

void AmeliaSessionLock::SetActiveInstance(AmeliaSessionLock* instance) {
  g_active_instance = instance;
}

AmeliaSessionLock* AmeliaSessionLock::GetActiveInstance() {
  return g_active_instance;
}

void AmeliaSessionLock::RequestLock() {
  if (state_ == State::LockPending || state_ == State::Locked ||
      state_ == State::Authenticating) {
    return;
  }
  state_ = State::LockPending;
  if (lock_ui_) {
    lock_ui_->SetSessionLocked(true);
  }
}

void AmeliaSessionLock::RequestSuspend() {
  if (!host_session_ || !logind_ || logind_lost_) {
    return;
  }
  BeginSleep(true);
}

void AmeliaSessionLock::OnLockPresented() {
  if (state_ == State::LockPending) {
    state_ = State::Locked;
    ApplyLockedHint();
  }
  if (sleep_pending_) {
    MaybeReleaseSleepDelayAndSuspend();
  }
}

void AmeliaSessionLock::OnPrepareForSleep(bool start) {
  if (!host_session_ || !logind_) {
    return;
  }
  if (!start) {
    sleep_pending_ = false;
    request_suspend_ = false;
    ReleaseSleepDelay();
    const bool presented = lock_ui_ && lock_ui_->IsLockPresented();
    state_ = presented ? State::Locked : State::Unlocked;
    ApplyLockedHint();
    EnsureSleepDelay();
    return;
  }
  BeginSleep(false);
}

void AmeliaSessionLock::BeginSleep(bool request_suspend) {
  sleep_pending_ = true;
  request_suspend_ = request_suspend;
  EnsureSleepDelay();
  if (state_ == State::Locked || state_ == State::Authenticating) {
    MaybeReleaseSleepDelayAndSuspend();
    return;
  }
  RequestLock();
}

void AmeliaSessionLock::AuthenticatePassword(
    std::string username,
    std::string password,
    base::OnceCallback<void(bool)> completion) {
  if (state_ != State::Locked || !authenticator_) {
    if (completion) {
      std::move(completion).Run(false);
    }
    return;
  }
  state_ = State::Authenticating;
  auth_completion_ = std::move(completion);
  authenticator_->AuthenticatePassword(
      std::move(username), std::move(password),
      base::BindOnce(&AmeliaSessionLock::OnAuthenticationResult,
                     weak_factory_.GetWeakPtr()));
}

void AmeliaSessionLock::OnAuthenticationResult(bool success) {
  if (state_ != State::Authenticating) {
    return;
  }
  if (success) {
    state_ = State::Unlocked;
    if (lock_ui_) {
      lock_ui_->SetSessionLocked(false);
    }
  } else {
    state_ = State::Locked;
  }
  ApplyLockedHint();
  if (auth_completion_) {
    std::move(auth_completion_).Run(success);
  }
}

void AmeliaSessionLock::OnLogindUnlock() {
  ApplyLockedHint();
}

void AmeliaSessionLock::OnLogindDisconnected() {
  logind_lost_ = true;
  ReleaseSleepDelay();
}

void AmeliaSessionLock::EnsureSleepDelay() {
  if (!host_session_ || logind_lost_ || !logind_) {
    return;
  }
  if (sleep_delay_fd_.is_valid() || sleep_delay_requested_) {
    return;
  }
  sleep_delay_wanted_ = true;
  sleep_delay_requested_ = true;
  logind_->AcquireSleepDelay(base::BindOnce(
      &AmeliaSessionLock::OnSleepDelayAcquired, weak_factory_.GetWeakPtr()));
}

void AmeliaSessionLock::ReleaseSleepDelay() {
  sleep_delay_wanted_ = false;
  sleep_delay_requested_ = false;
  sleep_delay_fd_.reset();
}

void AmeliaSessionLock::OnSleepDelayAcquired(base::ScopedFD fd) {
  sleep_delay_requested_ = false;
  if (!sleep_delay_wanted_) {
    return;
  }
  sleep_delay_fd_ = std::move(fd);
}

void AmeliaSessionLock::MaybeReleaseSleepDelayAndSuspend() {
  if (!sleep_pending_) {
    return;
  }
  sleep_pending_ = false;
  const bool request_suspend = request_suspend_;
  request_suspend_ = false;
  ReleaseSleepDelay();
  if (request_suspend && host_session_ && logind_ && !logind_lost_) {
    logind_->RequestSuspend();
  }
}

void AmeliaSessionLock::ApplyLockedHint() {
  if (!host_session_ || logind_lost_ || !logind_) {
    return;
  }
  logind_->SetLockedHint(lock_ui_ && lock_ui_->IsLockPresented());
}

}
