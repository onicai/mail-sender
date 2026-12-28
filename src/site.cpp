#include "site.h"

#include <utility>

#include "outcall.h"

namespace site {

namespace {
const uint64_t k_max_bytes = 16'384; // most of it for a website's headers
const size_t k_max_id = 63;          // of a canister's id, in characters
} // namespace

std::string file_url(const std::string &domain) {
  return "https://" + domain + "/.well-known/ic-smtp-canister-id";
}

IC_Task<Named> read(std::string domain) {
  IC_HttpOutcallRequest request;
  request.url = file_url(domain);
  request.max_response_bytes = k_max_bytes;
  request.transform_method = "agree";
  const std::string context = "file";
  request.transform_context.assign(context.begin(), context.end());
  request.is_replicated = true;
  outcall::Result result = co_await outcall::perform(std::move(request));
  Named out;
  if (!result) co_return out;
  // Again, as a test's answer did not pass the transform
  const IC_HttpOutcallResponse answer = agreed(*result);
  out.answered = answer.status == 200 || answer.status == 404;
  if (answer.status == 200)
    out.canister.assign(answer.body.begin(), answer.body.end());
  co_return out;
}

IC_HttpOutcallResponse agreed(const IC_HttpOutcallResponse &response) {
  IC_HttpOutcallResponse out;
  // Busy, broken, or not willing to talk to a canister: that says nothing
  out.status = 502;
  if (response.status >= 500 || response.status == 429 ||
      response.status == 403 || response.status == 408)
    return out;
  out.status = 404;
  std::string text(response.body.begin(), response.body.end());
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.pop_back();
  if (response.status != 200 || text.empty() || text.size() > k_max_id ||
      text.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") !=
          std::string::npos)
    return out;
  out.status = 200;
  out.body.assign(text.begin(), text.end());
  return out;
}

} // namespace site
