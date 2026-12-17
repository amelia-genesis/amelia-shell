#ifndef ASH_AMELIA_SHELL_AMELIA_LOCK_AUTHENTICATOR_H_
#define ASH_AMELIA_SHELL_AMELIA_LOCK_AUTHENTICATOR_H_

#include <string>

#include "ash/amelia_shell/amelia_pam_backend.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"

namespace ash::amelia {

class AmeliaLockAuthenticator {
 public:
  using AuthCallback = base::OnceCallback<void(bool)>;
  using AuthBackendFn = base::RepeatingCallback<bool(std::string, std::string)>;

  explicit AmeliaLockAuthenticator(AuthBackendFn auth_backend = {});
  AmeliaLockAuthenticator(const AmeliaLockAuthenticator&) = delete;
  AmeliaLockAuthenticator& operator=(const AmeliaLockAuthenticator&) = delete;
  ~AmeliaLockAuthenticator();

  void AuthenticatePassword(std::string username, std::string password,
                            AuthCallback callback);

 private:
  void OnAuthenticationComplete(AuthCallback callback, bool success);

  scoped_refptr<AmeliaPamBackend> pam_backend_;
  AuthBackendFn auth_backend_;
  scoped_refptr<base::SequencedTaskRunner> blocking_runner_;
  bool authentication_in_flight_ = false;
  base::WeakPtrFactory<AmeliaLockAuthenticator> weak_factory_{this};
};

}

#endif
