#include "ash/amelia_shell/amelia_pam_backend.h"

#include <security/pam_appl.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

struct FakePamSession {
  std::string service_name;
  std::string user;
  struct pam_conv conv {};
  int authenticate_result = PAM_SUCCESS;
  int acct_mgmt_result = PAM_SUCCESS;
  int end_status = -1;
  int start_calls = 0;
  int authenticate_calls = 0;
  int acct_mgmt_calls = 0;
  int end_calls = 0;
  int conversation_result = PAM_SUCCESS;
  std::vector<int> prompt_styles;
  std::vector<std::string> answers;
};

FakePamSession* g_session = nullptr;

int DriveConversation(FakePamSession* session) {
  if (session->prompt_styles.empty()) {
    return PAM_SUCCESS;
  }
  std::vector<struct pam_message> storage(session->prompt_styles.size());
  std::vector<const struct pam_message*> messages(session->prompt_styles.size());
  for (size_t i = 0; i < session->prompt_styles.size(); ++i) {
    storage[i].msg_style = session->prompt_styles[i];
    storage[i].msg = "";
    messages[i] = &storage[i];
  }
  struct pam_response* responses = nullptr;
  const int result =
      session->conv.conv(static_cast<int>(session->prompt_styles.size()),
                         messages.data(), &responses, session->conv.appdata_ptr);
  if (result == PAM_SUCCESS && responses) {
    for (size_t i = 0; i < session->prompt_styles.size(); ++i) {
      session->answers.push_back(responses[i].resp ? responses[i].resp : "");
    }
  }
  if (responses) {
    for (size_t i = 0; i < session->prompt_styles.size(); ++i) {
      std::free(responses[i].resp);
    }
    std::free(responses);
  }
  return result;
}

int FakeStart(const char* service_name,
              const char* user,
              const struct pam_conv* conversation,
              pam_handle_t** pamh) {
  FakePamSession* session = g_session;
  if (!session || !conversation || !pamh) {
    return PAM_SYSTEM_ERR;
  }
  ++session->start_calls;
  session->service_name = service_name ? service_name : "";
  session->user = user ? user : "";
  session->conv = *conversation;
  *pamh = reinterpret_cast<pam_handle_t*>(session);
  return PAM_SUCCESS;
}

int FakeAuthenticate(pam_handle_t* pamh, int) {
  auto* session = reinterpret_cast<FakePamSession*>(pamh);
  if (!session) {
    return PAM_SYSTEM_ERR;
  }
  ++session->authenticate_calls;
  session->conversation_result = DriveConversation(session);
  if (session->conversation_result != PAM_SUCCESS) {
    return session->conversation_result;
  }
  return session->authenticate_result;
}

int FakeAcctMgmt(pam_handle_t* pamh, int) {
  auto* session = reinterpret_cast<FakePamSession*>(pamh);
  if (!session) {
    return PAM_SYSTEM_ERR;
  }
  ++session->acct_mgmt_calls;
  return session->acct_mgmt_result;
}

int FakeEnd(pam_handle_t* pamh, int status) {
  auto* session = reinterpret_cast<FakePamSession*>(pamh);
  if (!session) {
    return PAM_SYSTEM_ERR;
  }
  ++session->end_calls;
  session->end_status = status;
  return PAM_SUCCESS;
}

PamApi FakeApi() {
  PamApi api;
  api.start = &FakeStart;
  api.authenticate = &FakeAuthenticate;
  api.acct_mgmt = &FakeAcctMgmt;
  api.end = &FakeEnd;
  return api;
}

}

TEST(AmeliaPamBackendTest, AccountFailureRejectsUnlock) {
  FakePamSession session;
  session.prompt_styles = {PAM_PROMPT_ECHO_OFF};
  session.acct_mgmt_result = PAM_ACCT_EXPIRED;
  g_session = &session;

  auto backend = base::MakeRefCounted<AmeliaPamBackend>(FakeApi());
  EXPECT_FALSE(backend->Authenticate("amelia", "correct horse"));
  g_session = nullptr;

  EXPECT_EQ(session.service_name, "amelia-shell");
  EXPECT_EQ(session.user, "amelia");
  EXPECT_EQ(session.start_calls, 1);
  EXPECT_EQ(session.authenticate_calls, 1);
  EXPECT_EQ(session.acct_mgmt_calls, 1);
  EXPECT_EQ(session.end_calls, 1);
  ASSERT_EQ(session.answers.size(), 1u);
  EXPECT_EQ(session.answers[0], "correct horse");
}

TEST(AmeliaPamBackendTest, BackendErrorRejectsUnlock) {
  FakePamSession session;
  session.prompt_styles = {PAM_PROMPT_ECHO_OFF};
  session.authenticate_result = PAM_AUTH_ERR;
  g_session = &session;

  auto backend = base::MakeRefCounted<AmeliaPamBackend>(FakeApi());
  EXPECT_FALSE(backend->Authenticate("amelia", "hunter2"));
  g_session = nullptr;

  EXPECT_EQ(session.authenticate_calls, 1);
  EXPECT_EQ(session.acct_mgmt_calls, 0);
  EXPECT_EQ(session.end_calls, 1);
  EXPECT_EQ(session.end_status, PAM_AUTH_ERR);
}

TEST(AmeliaPamBackendTest, UnsupportedSecondSecretPromptRejects) {
  FakePamSession session;
  session.prompt_styles = {PAM_PROMPT_ECHO_OFF, PAM_PROMPT_ECHO_OFF};
  g_session = &session;

  auto backend = base::MakeRefCounted<AmeliaPamBackend>(FakeApi());
  EXPECT_FALSE(backend->Authenticate("amelia", "hunter2"));
  g_session = nullptr;

  EXPECT_EQ(session.conversation_result, PAM_CONV_ERR);
  EXPECT_TRUE(session.answers.empty());
  EXPECT_EQ(session.acct_mgmt_calls, 0);
  EXPECT_EQ(session.end_calls, 1);
}

TEST(AmeliaPamBackendTest, UnsupportedPromptStyleRejects) {
  FakePamSession session;
  session.prompt_styles = {PAM_PROMPT_ECHO_OFF, PAM_BINARY_PROMPT};
  g_session = &session;

  auto backend = base::MakeRefCounted<AmeliaPamBackend>(FakeApi());
  EXPECT_FALSE(backend->Authenticate("amelia", "hunter2"));
  g_session = nullptr;

  EXPECT_EQ(session.conversation_result, PAM_CONV_ERR);
  EXPECT_TRUE(session.answers.empty());
  EXPECT_EQ(session.acct_mgmt_calls, 0);
  EXPECT_EQ(session.end_calls, 1);
}

TEST(AmeliaPamBackendTest, SecretsAreCleared) {
  FakePamSession session;
  session.prompt_styles = {PAM_PROMPT_ECHO_OFF};
  g_session = &session;

  auto backend = base::MakeRefCounted<AmeliaPamBackend>(FakeApi());
  EXPECT_TRUE(backend->Authenticate("amelia", "s3cr3t"));
  g_session = nullptr;

  ASSERT_EQ(session.answers.size(), 1u);
  EXPECT_EQ(session.answers[0], "s3cr3t");

  struct pam_message message;
  message.msg_style = PAM_PROMPT_ECHO_OFF;
  message.msg = "";
  const struct pam_message* messages[1] = {&message};
  struct pam_response* responses = nullptr;
  const int result =
      session.conv.conv(1, messages, &responses, session.conv.appdata_ptr);
  EXPECT_EQ(result, PAM_CONV_ERR);
  EXPECT_EQ(responses, nullptr);
}

}
