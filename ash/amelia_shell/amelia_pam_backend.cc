#include "ash/amelia_shell/amelia_pam_backend.h"

#include <security/pam_appl.h>
#include <string.h>

#include <cstdlib>
#include <string>
#include <utility>

namespace ash::amelia {
namespace {

constexpr char kServiceName[] = "amelia-shell";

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

void FreePamResponses(pam_response* responses, int count) {
  if (!responses) {
    return;
  }
  for (int i = 0; i < count; ++i) {
    if (responses[i].resp) {
      SecureZeroBytes(responses[i].resp, ::strlen(responses[i].resp));
      std::free(responses[i].resp);
    }
  }
  std::free(responses);
}

}

struct AmeliaPamBackend::ConversationState {
  std::string username;
  std::string secret;
  int secret_prompts = 0;
  bool secret_available = false;
};

int AmeliaPamBackend::PamConversation(int count,
                                      const struct pam_message** messages,
                                      struct pam_response** responses,
                                      void* context) {
  if (count <= 0 || !messages || !responses || !context) {
    return PAM_CONV_ERR;
  }
  auto* state = static_cast<ConversationState*>(context);
  auto* result = static_cast<pam_response*>(
      std::calloc(static_cast<size_t>(count), sizeof(pam_response)));
  if (!result) {
    return PAM_BUF_ERR;
  }
  for (int i = 0; i < count; ++i) {
    const char* answer = nullptr;
    const int style = messages[i] ? messages[i]->msg_style : -1;
    if (style == PAM_PROMPT_ECHO_OFF) {
      if (!state->secret_available || state->secret_prompts > 0) {
        FreePamResponses(result, i);
        return PAM_CONV_ERR;
      }
      ++state->secret_prompts;
      answer = state->secret.c_str();
    } else if (style == PAM_PROMPT_ECHO_ON) {
      answer = state->username.c_str();
    } else if (style != PAM_TEXT_INFO && style != PAM_ERROR_MSG) {
      FreePamResponses(result, i);
      return PAM_CONV_ERR;
    }
    if (answer) {
      result[i].resp = ::strdup(answer);
      if (!result[i].resp) {
        FreePamResponses(result, i);
        return PAM_BUF_ERR;
      }
    }
    result[i].resp_retcode = 0;
  }
  *responses = result;
  return PAM_SUCCESS;
}

AmeliaPamBackend::AmeliaPamBackend() = default;

AmeliaPamBackend::AmeliaPamBackend(const PamApi& api) : api_(api) {}

AmeliaPamBackend::~AmeliaPamBackend() = default;

bool AmeliaPamBackend::Authenticate(const std::string& username,
                                    const std::string& password) {
  conversation_ = std::make_unique<ConversationState>();
  conversation_->username = username;
  conversation_->secret = password;
  conversation_->secret_available = !password.empty();

  bool success = false;
  if (!username.empty() && !password.empty()) {
    struct pam_conv conversation{PamConversation, conversation_.get()};
    pam_handle_t* handle = nullptr;
    int result = api_.start(kServiceName, conversation_->username.c_str(),
                            &conversation, &handle);
    if (result == PAM_SUCCESS) {
      result = api_.authenticate(handle, 0);
      if (result == PAM_SUCCESS) {
        result = api_.acct_mgmt(handle, 0);
      }
      api_.end(handle, result);
    }
    success = result == PAM_SUCCESS;
  }

  conversation_->secret_prompts = 0;
  conversation_->secret_available = false;
  SecureZeroString(&conversation_->secret);
  return success;
}

}
