// DNS as a canister can ask it: over HTTPS (RFC 8484), as queries of the wire
// format of RFC 1035. One node asks, so an answer is good enough to tell an
// admin which record is missing, and proves nothing by itself. The answers are
// hostile input: nothing here traps.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ic_api.h"
#include "ic_async.h"

namespace dns {

const uint16_t k_cname = 5;
const uint16_t k_mx = 15;
const uint16_t k_txt = 16;

// The query for the records of a name, in base64url without padding as RFC 8484
// 4.1 sends it. The name: labels of up to 63 characters, 253 in all.
std::string query(const std::string &name, uint16_t type);

// The records of that type in a response: names in lower case, an MX as
// "10 mail.example.com", a TXT with its parts joined. Empty when there are none,
// null when the response is no clear answer.
std::optional<std::vector<std::string>>
read(uint64_t http_status, const std::vector<uint8_t> &message, uint16_t type);

// What the first resolver says, or the second one when the first has no answer
IC_Task<std::optional<std::vector<std::string>>> look(std::string name,
                                                      uint16_t type);

} // namespace dns
