#include "aws.h"

#include <algorithm>
#include <utility>

#include "database.h"
#include "json.h"
#include "keys.h"
#include "settings.h"
#include "sha256.h"
#include "sigv4.h"

namespace aws {

namespace {

#ifdef MAIL_SENDER_TEST_HOOKS
std::string g_test_server;
#endif

// The addresses that also answer over IPv6, where the network's first try
// normally works
std::string server(const std::string &service, const std::string &region) {
#ifdef MAIL_SENDER_TEST_HOOKS
  if (!g_test_server.empty()) return g_test_server;
#endif
  return "https://" + std::string(service == "ses" ? "email" : service) + "." +
         region + ".api.aws";
}

IC_HttpMethod http_method(const std::string &method) {
  if (method == "POST") return IC_HttpMethod::Post;
  if (method == "PUT") return IC_HttpMethod::Put;
  if (method == "DELETE") return IC_HttpMethod::Delete;
  return IC_HttpMethod::Get;
}

std::string lower(std::string text) {
  for (char &c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return text;
}

// The error's name, which stands in a header as Name:http://... or in the body
// as something#Name
std::string error_name(const IC_HttpOutcallResponse &response,
                       const json::Value &body) {
  std::string name;
  for (const IC_HeaderField &header : response.headers) {
    if (lower(header.name) == "x-amzn-errortype") name = header.value;
  }
  if (name.empty()) name = body["__type"].text;
  if (name.empty()) name = body["code"].text;
  name = name.substr(0, name.find(':'));
  const size_t hash = name.find('#');
  if (hash != std::string::npos) name = name.substr(hash + 1);
  // It goes into the log: a name, or nothing
  const bool plain = std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.';
  });
  return plain && name.size() <= 64 ? name : "";
}

} // namespace

#ifdef MAIL_SENDER_TEST_HOOKS
void set_test_server(const std::string &url) { g_test_server = url; }
std::string test_server() { return g_test_server; }
#endif

IC_Task<Answer> call(Request request) {
  const std::string region = settings::get().region;
  const std::string base = server(request.service, region);

  sigv4::Request to_sign;
  to_sign.method = request.method;
  to_sign.path = request.path;
  to_sign.headers = request.headers;
  to_sign.headers["host"] = base.substr(base.find("//") + 2);
  to_sign.headers["x-amz-date"] = sigv4::timestamp(database::now());
  to_sign.payload_sha256 =
      sha256_hex(reinterpret_cast<const uint8_t *>(request.body.data()),
                 request.body.size());

  Answer answer;
  const std::optional<std::string> signature =
      keys::sign(to_sign, {region, request.service}, request.key_id);
  if (!signature) co_return answer;

  IC_HttpOutcallRequest outcall;
  outcall.url = base + request.path;
  outcall.method = http_method(request.method);
  for (const auto &[name, value] : to_sign.headers) {
    // The network sets it from the url
    if (name != "host") outcall.headers.push_back({name, value});
  }
  outcall.headers.push_back({"authorization", *signature});
  if (!request.body.empty())
    outcall.body.emplace(request.body.begin(), request.body.end());
  request.body = {}; // up to 2 MB, copied for the call
  outcall.max_response_bytes = request.max_response_bytes;
  outcall.is_replicated = false;
  outcall.pricing_version = 2;

  IC_CallResult<IC_HttpOutcallResponse> result =
      co_await IC_Management::http_request(std::move(outcall));
  if (!result) {
    // The IC refuses some outcalls before they start, but the same reject codes
    // stand for an answer that came and was lost, such as one that is too large
    if (result.error().kind == IC_CallError::Kind::CallRejected)
      answer.kind = Answer::Kind::Unclear;
    co_return answer;
  }
  answer.kind = Answer::Kind::Answered;
  answer.status =
      result->status > 999 ? 0 : static_cast<uint64_t>(result->status);
  answer.body.assign(result->body.begin(), result->body.end());
  if (answer.status >= 400) {
    const json::Value body = json::parse(answer.body).value_or(json::Value{});
    answer.error = error_name(*result, body);
    answer.message = body["message"].text.empty() ? body["Message"].text
                                                  : body["message"].text;
  }
  // No answer of Amazon's own: from something in between, or none at all
  if (answer.status < 200 || answer.status >= 500 || answer.status == 408 ||
      (answer.status >= 300 && answer.status < 400))
    answer.kind = Answer::Kind::Unclear;
  co_return answer;
}

} // namespace aws
