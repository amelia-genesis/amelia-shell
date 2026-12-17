#ifndef ASH_AMELIA_SHELL_AMELIA_PAM_BACKEND_H_
#define ASH_AMELIA_SHELL_AMELIA_PAM_BACKEND_H_

#include <security/pam_appl.h>

#include <memory>
#include <string>

#include "base/memory/ref_counted.h"

namespace ash::amelia {

struct PamApi {
  int (*start)(const char* service_name, const char* user,
               const struct pam_conv* conversation, pam_handle_t** pamh) =
      &pam_start;
  int (*authenticate)(pam_handle_t* pamh, int flags) = &pam_authenticate;
  int (*acct_mgmt)(pam_handle_t* pamh, int flags) = &pam_acct_mgmt;
  int (*end)(pam_handle_t* pamh, int status) = &pam_end;
};

class AmeliaPamBackend : public base::RefCountedThreadSafe<AmeliaPamBackend> {
 public:
  AmeliaPamBackend();
  explicit AmeliaPamBackend(const PamApi& api);

  AmeliaPamBackend(const AmeliaPamBackend&) = delete;
  AmeliaPamBackend& operator=(const AmeliaPamBackend&) = delete;

  bool Authenticate(const std::string& username, const std::string& password);

 private:
  friend class base::RefCountedThreadSafe<AmeliaPamBackend>;
  ~AmeliaPamBackend();

  struct ConversationState;

  static int PamConversation(int count,
                             const struct pam_message** messages,
                             struct pam_response** responses,
                             void* context);

  const PamApi api_;
  std::unique_ptr<ConversationState> conversation_;
};

}

#endif
