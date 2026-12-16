#include "ash/amelia_shell/amelia_lock_authenticator.h"

#include <security/pam_appl.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"

namespace ash::amelia {
namespace {

struct PamConversationData {
  const std::string* username;
  const std::string* password;
};

int PamConversation(int count, const pam_message** messages,
                    pam_response** responses, void* context) {
  if (count <= 0 || !messages || !responses || !context) {
    return PAM_CONV_ERR;
  }
  auto* data = static_cast<PamConversationData*>(context);
  auto* result = static_cast<pam_response*>(
      std::calloc(static_cast<size_t>(count), sizeof(pam_response)));
  if (!result) {
    return PAM_BUF_ERR;
  }
  for (int i = 0; i < count; ++i) {
    const char* answer = nullptr;
    if (messages[i]->msg_style == PAM_PROMPT_ECHO_OFF) {
      answer = data->password->c_str();
    } else if (messages[i]->msg_style == PAM_PROMPT_ECHO_ON) {
      answer = data->username->c_str();
    } else if (messages[i]->msg_style != PAM_TEXT_INFO &&
               messages[i]->msg_style != PAM_ERROR_MSG) {
      for (int j = 0; j < i; ++j) {
        std::free(result[j].resp);
      }
      std::free(result);
      return PAM_CONV_ERR;
    }
    if (answer) {
      result[i].resp = ::strdup(answer);
      if (!result[i].resp) {
        for (int j = 0; j < i; ++j) {
          std::free(result[j].resp);
        }
        std::free(result);
        return PAM_BUF_ERR;
      }
    }
    result[i].resp_retcode = 0;
  }
  *responses = result;
  return PAM_SUCCESS;
}

bool AuthenticateWithPam(std::string username, std::string password) {
  if (username.empty() || password.empty()) {
    return false;
  }
  PamConversationData data{&username, &password};
  struct pam_conv conversation{PamConversation, &data};
  pam_handle_t* handle = nullptr;
  int result = pam_start("login", username.c_str(), &conversation, &handle);
  if (result == PAM_SUCCESS) {
    result = pam_authenticate(handle, 0);
    pam_end(handle, result);
  }
  volatile char* secret = password.data();
  for (size_t i = 0; i < password.size(); ++i) {
    secret[i] = 0;
  }
  return result == PAM_SUCCESS;
}

}  // namespace

AmeliaLockAuthenticator::AmeliaLockAuthenticator(AuthBackendFn auth_backend)
    : auth_backend_(auth_backend ? std::move(auth_backend)
                                 : base::BindRepeating(&AuthenticateWithPam)),
      blocking_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_BLOCKING})) {}

AmeliaLockAuthenticator::~AmeliaLockAuthenticator() = default;

void AmeliaLockAuthenticator::AuthenticatePassword(std::string username,
                                                   std::string password,
                                                   AuthCallback callback) {
  if (password.empty() || authentication_in_flight_) {
    std::move(callback).Run(false);
    return;
  }
  authentication_in_flight_ = true;
  blocking_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(
          [](AuthBackendFn backend, std::string user, std::string secret) {
            return backend.Run(std::move(user), std::move(secret));
          },
          auth_backend_, std::move(username), std::move(password)),
      base::BindOnce(&AmeliaLockAuthenticator::OnAuthenticationComplete,
                     weak_factory_.GetWeakPtr(), std::move(callback)));
}

void AmeliaLockAuthenticator::OnAuthenticationComplete(AuthCallback callback,
                                                       bool success) {
  authentication_in_flight_ = false;
  std::move(callback).Run(success);
}

}  // namespace ash::amelia
