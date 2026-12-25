#ifndef ASH_AMELIA_SHELL_AMELIA_POLKIT_HELPER_H_
#define ASH_AMELIA_SHELL_AMELIA_POLKIT_HELPER_H_

#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/time/time.h"

namespace ash::amelia {

struct AmeliaPolkitHelperConfig {
  std::string socket_path = "/run/polkit/agent-helper.socket";
  std::vector<std::string> helper_paths = {
      "/usr/lib/polkit-1/polkit-agent-helper-1",
      "/usr/libexec/polkit-agent-helper-1",
  };
  base::TimeDelta timeout = base::Seconds(120);
};

enum class PolkitHelperMessageType {
  kPromptEchoOff,
  kPromptEchoOn,
  kErrorMsg,
  kTextInfo,
  kSuccess,
  kFailure,
  kUnknown,
};

enum class PolkitHelperResult {
  kAuthenticated,
  kAuthFailed,
  kTimedOut,
  kHelperError,
};

struct PolkitHelperMessage {
  PolkitHelperMessageType type = PolkitHelperMessageType::kUnknown;
  std::string text;
};

PolkitHelperMessage ParsePolkitHelperLine(std::string_view line);

void SecureZeroString(std::string* value);

std::string FindPolkitHelperBinary(const std::vector<std::string>& candidates);

class AmeliaPolkitHelperSession {
 public:
  using PromptCallback =
      base::RepeatingCallback<void(bool echo_on, std::string prompt)>;
  using MessageCallback =
      base::RepeatingCallback<void(bool is_error, std::string message)>;
  using CompleteCallback =
      base::OnceCallback<void(PolkitHelperResult result,
                              std::string error_detail)>;

  explicit AmeliaPolkitHelperSession(AmeliaPolkitHelperConfig config = {});
  AmeliaPolkitHelperSession(const AmeliaPolkitHelperSession&) = delete;
  AmeliaPolkitHelperSession& operator=(const AmeliaPolkitHelperSession&) =
      delete;
  ~AmeliaPolkitHelperSession();

  void Start(std::string username,
             std::string cookie,
             PromptCallback on_prompt,
             MessageCallback on_message,
             CompleteCallback on_complete);
  void SubmitResponse(std::string response);
  void Cancel();

 private:
  struct State;

  AmeliaPolkitHelperConfig config_;
  scoped_refptr<State> state_;
};

}

#endif
