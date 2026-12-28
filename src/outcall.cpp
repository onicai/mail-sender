#include "outcall.h"

#include <utility>

namespace outcall {

#ifdef MAIL_SENDER_TEST_HOOKS
namespace {
std::string g_test_server;
Answerer g_answerer;
} // namespace

void set_test_server(const std::string &url) { g_test_server = url; }
std::string test_server() { return g_test_server; }
void set_answerer(Answerer answerer) { g_answerer = std::move(answerer); }
#endif

IC_Task<Result> perform(IC_HttpOutcallRequest request) {
#ifdef MAIL_SENDER_TEST_HOOKS
  if (g_answerer) {
    std::optional<IC_HttpOutcallResponse> answer =
        g_answerer(std::move(request));
    if (answer) co_return Result(std::move(*answer));
    IC_CallError silent;
    silent.kind = IC_CallError::Kind::CallRejected;
    silent.reject_code = IC_RejectCode::SysTransient;
    co_return Result(std::move(silent));
  }
  // https://a.example/b becomes http://localhost:8000/a.example/b
  const std::string https = "https://";
  if (!g_test_server.empty() && request.url.rfind(https, 0) == 0)
    request.url = g_test_server + "/" + request.url.substr(https.size());
#endif
  request.pricing_version = 2;
  co_return co_await IC_Management::http_request(std::move(request));
}

} // namespace outcall
