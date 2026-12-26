// One signed request to Amazon, as an HTTPS outcall by one node.
//
// It is never repeated here. When a connection fails, the network's own code
// can send the same request once more, which nothing in a canister can prevent.

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "ic_api.h"
#include "ic_async.h"

namespace aws {

struct Request {
  std::string service;       // ses or sqs
  std::string method{"GET"}; // GET, POST, PUT or DELETE
  std::string path{"/"};     // only characters that need no encoding
  std::map<std::string, std::string> headers; // besides the signature's own
  std::string body;
  std::string key_id; // empty: the key in use
  uint64_t max_response_bytes{8'192};
};

struct Answer {
  enum class Kind {
    NotMade,  // the request certainly never left
    Unclear,  // it may have reached Amazon, and nobody knows with what result
    Answered, // Amazon's answer is below
  };
  Kind kind{Kind::NotMade};
  uint64_t status{0};
  std::string error;   // Amazon's name for it, such as MessageRejected
  std::string message; // can name a mail address: never into the log
  std::string body;
};

IC_Task<Answer> call(Request request);

#ifdef MAIL_SENDER_TEST_HOOKS
// Where the tests' own server stands in for Amazon, such as
// http://localhost:8000; empty for the real one
void set_test_server(const std::string &url);
std::string test_server();
#endif

} // namespace aws
