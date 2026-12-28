// The one place where this canister calls out over HTTPS

#pragma once

#include <functional>
#include <optional>
#include <string>

#include "ic_api.h"
#include "ic_async.h"

namespace outcall {

using Result = IC_CallResult<IC_HttpOutcallResponse>;

// `request` as it is, but for the address in a test
IC_Task<Result> perform(IC_HttpOutcallRequest request);

#ifdef MAIL_SENDER_TEST_HOOKS
// Where the tests' own server stands in for every other one, such as
// http://localhost:8000; empty for the real ones
void set_test_server(const std::string &url);
std::string test_server();
// The native tests answer themselves; null stands for no answer
using Answerer =
    std::function<std::optional<IC_HttpOutcallResponse>(IC_HttpOutcallRequest)>;
void set_answerer(Answerer answerer);
#endif

} // namespace outcall
