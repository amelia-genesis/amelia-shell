#ifndef ASH_AMELIA_SHELL_AMELIA_POLKIT_AGENT_H_
#define ASH_AMELIA_SHELL_AMELIA_POLKIT_AGENT_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "ash/amelia_shell/amelia_polkit_helper.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "dbus/exported_object.h"
#include "ui/views/widget/widget_observer.h"

namespace dbus {
class Bus;
class MethodCall;
class ObjectProxy;
class Response;
class Signal;
}

namespace views {
class Widget;
class WidgetDelegate;
}

namespace ash::amelia {

class PolkitDialogView;

struct PolkitIdentity {
  std::string username;
  std::string display_name;
  uint32_t uid = 0;
};

class AmeliaPolkitAgent final : public views::WidgetObserver {
 public:
  AmeliaPolkitAgent();
  AmeliaPolkitAgent(const AmeliaPolkitAgent&) = delete;
  AmeliaPolkitAgent& operator=(const AmeliaPolkitAgent&) = delete;
  ~AmeliaPolkitAgent() override;

  void Start(scoped_refptr<dbus::Bus> system_bus);
  void Stop();
  void SetLocked(bool locked);

  void OnWidgetDestroying(views::Widget* widget) override;

 private:
  enum class RequestOutcome {
    kAuthenticated,
    kCancelled,
    kFailed,
  };

  struct PendingRequest;

  void OnMethodExported(const std::string& interface_name,
                        const std::string& method_name,
                        bool success);
  void OnSignalConnected(const std::string& interface_name,
                         const std::string& signal_name,
                         bool success);
  void OnNameOwnerChanged(dbus::Signal* signal);
  void RegisterWithAuthority();
  void UnregisterWithAuthority();
  void OnRegisterResponse(dbus::Response* response);
  void OnLogindSessionResolved(dbus::Response* response);
  void OnLogindSessionIdLoaded(dbus::Response* response);
  void OnBeginAuthentication(dbus::MethodCall* method_call,
                             dbus::ExportedObject::ResponseSender sender);
  void OnCancelAuthentication(dbus::MethodCall* method_call,
                              dbus::ExportedObject::ResponseSender sender);

  void ProcessNextRequest();
  void StartHelperForCurrentIdentity();
  void OnHelperPrompt(uint64_t session_serial,
                      bool echo_on,
                      std::string prompt);
  void OnHelperMessage(uint64_t session_serial,
                       bool is_error,
                       std::string message);
  void OnHelperComplete(uint64_t session_serial,
                        PolkitHelperResult result,
                        std::string error_detail);

  void SubmitPassword(std::string password);
  void SelectIdentity(size_t index);
  void CancelActiveRequest(const std::string& reason);
  void CancelActiveRequestIfCookieMatches(const std::string& cookie,
                                          const std::string& reason);
  void CloseActiveDialog();
  void FinishActiveRequest(RequestOutcome outcome, const std::string& reason);

  scoped_refptr<dbus::Bus> system_bus_;
  raw_ptr<dbus::ExportedObject> exported_object_ = nullptr;
  raw_ptr<dbus::ObjectProxy> authority_proxy_ = nullptr;
  int exported_methods_count_ = 0;
  bool registered_ = false;
  bool stopping_ = false;
  bool locked_ = false;
  bool closing_dialog_ = false;
  bool resolving_session_ = false;
  std::string resolved_session_id_;

  std::deque<std::unique_ptr<PendingRequest>> queue_;
  std::unique_ptr<PendingRequest> active_request_;
  std::unique_ptr<AmeliaPolkitHelperSession> helper_session_;
  uint64_t session_serial_ = 0;
  size_t selected_identity_index_ = 0;
  int attempts_remaining_ = 3;
  bool awaiting_prompt_ = false;

  std::unique_ptr<views::WidgetDelegate> dialog_delegate_;
  std::unique_ptr<views::Widget> dialog_widget_;
  raw_ptr<PolkitDialogView> dialog_view_ = nullptr;
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      dialog_widget_observation_{this};

  base::WeakPtrFactory<AmeliaPolkitAgent> weak_factory_{this};
};

}

#endif
