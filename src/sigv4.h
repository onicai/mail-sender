// Amazon's signature of a request, Signature Version 4:
// https://docs.aws.amazon.com/IAM/latest/UserGuide/reference_sigv-create-signed-request.html

#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>

namespace sigv4 {

std::array<uint8_t, 32> hmac_sha256(const std::string &key,
                                    const std::string &data);

// 20150830T123600Z
std::string timestamp(int64_t ns);

struct Request {
  std::string method;
  std::string path;  // as it goes in the URL: only characters that need no
                     // encoding, and a slash
  std::string query; // sorted and encoded, or empty
  // Every header that is signed, by its lower-case name: host and x-amz-date
  // at least
  std::map<std::string, std::string> headers;
  std::string payload_sha256; // hex
};

struct Scope {
  std::string region;
  std::string service;
};

// The value of the Authorization header. The secret goes in and only a
// signature comes out.
std::string authorization(const Request &request, const Scope &scope,
                          const std::string &key_id, const std::string &secret);

} // namespace sigv4
