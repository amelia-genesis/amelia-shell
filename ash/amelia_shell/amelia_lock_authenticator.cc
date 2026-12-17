#include "ash/amelia_shell/amelia_lock_authenticator.h"

#include <string>
#include <utility>

#include "ash/amelia_shell/amelia_pam_backend.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"

namespace ash::amelia {
namespace {

void SecureZeroBytes(char* data, size_t len) {
  if (!data || len == 0) {
    return;
  }
  volatile char* ptr = data;
  for (size_t i = 0; i < len; ++i) {
    ptr[i] = 0;
  }
}

void SecureZeroString(std::string* value) {
  if (value && !value->empty()) {
    SecureZeroBytes(value->data(), value->size());
    value->clear();
  }
}

bool RunBackend(AmeliaLockAuthenticator::AuthBackendFn backend,
                std::string user,
                std::string secret) {
  const bool ok = backend.Run(std::move(user), secret);
  SecureZeroString(&secret);
  return ok;
}

}

AmeliaLockAuthenticator::AmeliaLockAuthenticator(AuthBackendFn auth_backend)
    : pam_backend_(base::MakeRefCounted<AmeliaPamBackend>()),
      auth_backend_(
          auth_backend
              ? std::move(auth_backend)
              : base::BindRepeating(
                    [](scoped_refptr<AmeliaPamBackend> backend,
                       std::string user, std::string secret) {
                      return backend->Authenticate(user, secret);
                    },
                    pam_backend_)),
      blocking_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_BLOCKING})) {}

AmeliaLockAuthenticator::~AmeliaLockAuthenticator() = default;

void AmeliaLockAuthenticator::AuthenticatePassword(std::string username,
                                                   std::string password,
                                                   AuthCallback callback) {
  if (username.empty() || password.empty() || authentication_in_flight_) {
    SecureZeroString(&password);
    std::move(callback).Run(false);
    return;
  }
  authentication_in_flight_ = true;
  blocking_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&RunBackend, auth_backend_, std::move(username),
                     std::move(password)),
      base::BindOnce(&AmeliaLockAuthenticator::OnAuthenticationComplete,
                     weak_factory_.GetWeakPtr(), std::move(callback)));
}

void AmeliaLockAuthenticator::OnAuthenticationComplete(AuthCallback callback,
                                                       bool success) {
  authentication_in_flight_ = false;
  std::move(callback).Run(success);
}

}
