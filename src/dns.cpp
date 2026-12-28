#include "dns.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

#include "outcall.h"

namespace dns {

namespace {

const size_t k_max_name = 253; // in characters
const size_t k_max_label = 63;
// Two operators
const std::array<const char *, 2> k_resolvers = {
    "https://cloudflare-dns.com/dns-query", "https://dns.quad9.net/dns-query"};
const uint64_t k_max_bytes = 8192; // of a response, its headers included

uint16_t read16(const std::vector<uint8_t> &message, size_t at) {
  return static_cast<uint16_t>(message[at] << 8 | message[at + 1]);
}

// The name at `at` in lower case, and moves `at` past it (RFC 1035 4.1.4). Null
// when it is broken.
std::optional<std::string> name_at(const std::vector<uint8_t> &message,
                                   size_t &at) {
  std::string name;
  size_t from = at;
  bool jumped = false;
  // Each step is a label or a jump, so a loop of jumps ends too
  for (int steps = 0; steps < 128 && from < message.size(); ++steps) {
    const uint8_t length = message[from];
    if ((length & 0xc0) == 0xc0) {
      if (from + 2 > message.size()) return std::nullopt;
      if (!jumped) at = from + 2;
      jumped = true;
      from = read16(message, from) & 0x3fffU;
      continue;
    }
    if (length == 0) {
      if (!jumped) at = from + 1;
      return name;
    }
    if (length > k_max_label || from + 1 + length > message.size())
      return std::nullopt;
    if (!name.empty()) name += '.';
    for (size_t i = from + 1; i <= from + length; ++i) {
      char c = static_cast<char>(message[i]);
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      // It is only compared; nothing strange gets any further
      const bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                         c == '-' || c == '_';
      name += plain ? c : '?';
    }
    if (name.size() > k_max_name) return std::nullopt;
    from += 1 + length;
  }
  return std::nullopt;
}

// One record's data, from `at`, as text; null when it is broken
std::optional<std::string> value_at(const std::vector<uint8_t> &message,
                                    size_t at, size_t length, uint16_t type) {
  const size_t end = at + length;
  if (type == k_txt) {
    std::string text;
    while (at < end) {
      const size_t part = message[at];
      if (at + 1 + part > end) return std::nullopt;
      for (size_t i = at + 1; i <= at + part; ++i)
        text += static_cast<char>(message[i]);
      at += 1 + part;
    }
    return text;
  }
  std::string before;
  if (type == k_mx) {
    if (length < 3) return std::nullopt;
    before = std::to_string(read16(message, at)) + " ";
    at += 2;
  }
  const std::optional<std::string> name = name_at(message, at);
  if (!name || at != end) return std::nullopt;
  return before + *name;
}

} // namespace

std::string query(const std::string &name, uint16_t type) {
  // Id 0 (RFC 8484 4.1), recursion desired, one question in the class IN
  std::vector<uint8_t> message = {0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0};
  size_t at = 0;
  while (at <= name.size()) {
    const size_t end = std::min(name.find('.', at), name.size());
    message.push_back(static_cast<uint8_t>(end - at));
    message.insert(message.end(),
                   name.begin() + static_cast<std::ptrdiff_t>(at),
                   name.begin() + static_cast<std::ptrdiff_t>(end));
    at = end + 1;
  }
  message.insert(message.end(), {0, 0, static_cast<uint8_t>(type), 0, 1});
  static const char *const digits =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  for (size_t i = 0; i < message.size(); i += 3) {
    const size_t n = std::min<size_t>(3, message.size() - i);
    uint32_t bits = static_cast<uint32_t>(message[i]) << 16;
    if (n > 1) bits |= static_cast<uint32_t>(message[i + 1]) << 8;
    if (n > 2) bits |= message[i + 2];
    for (size_t j = 0; j <= n; ++j)
      out.push_back(digits[(bits >> (18 - 6 * j)) & 0x3f]);
  }
  return out;
}

std::optional<std::vector<std::string>>
read(uint64_t http_status, const std::vector<uint8_t> &message, uint16_t type) {
  if (http_status != 200 || message.size() < 12) return std::nullopt;
  const uint16_t flags = read16(message, 2);
  // A response, not cut short (RFC 1035 4.1.1)
  if ((flags & 0x8000) == 0 || (flags & 0x0200) != 0) return std::nullopt;
  const uint16_t rcode = flags & 0x000f;
  std::vector<std::string> values;
  if (rcode == 3) return values; // the name does not exist
  if (rcode != 0) return std::nullopt;
  size_t at = 12;
  for (uint16_t q = read16(message, 4); q > 0; --q) {
    if (!name_at(message, at) || at + 4 > message.size()) return std::nullopt;
    at += 4;
  }
  for (uint16_t a = read16(message, 6); a > 0; --a) {
    if (!name_at(message, at) || at + 10 > message.size()) return std::nullopt;
    const uint16_t found = read16(message, at);
    const uint16_t klass = read16(message, at + 2);
    const uint16_t length = read16(message, at + 8);
    at += 10;
    if (at + length > message.size()) return std::nullopt;
    if (found == type && klass == 1) {
      const std::optional<std::string> value =
          value_at(message, at, length, type);
      if (!value) return std::nullopt;
      values.push_back(*value);
    }
    at += length;
  }
  return values;
}

IC_Task<std::optional<std::vector<std::string>>> look(std::string name,
                                                      uint16_t type) {
  for (const char *resolver : k_resolvers) {
    IC_HttpOutcallRequest request;
    request.url = std::string(resolver) + "?dns=" + query(name, type);
    request.headers = {{"accept", "application/dns-message"}};
    request.max_response_bytes = k_max_bytes;
    request.is_replicated = false;
    outcall::Result result = co_await outcall::perform(std::move(request));
    if (!result) continue;
    const uint64_t status =
        result->status > 999 ? 0 : static_cast<uint64_t>(result->status);
    std::optional<std::vector<std::string>> values =
        read(status, result->body, type);
    if (values) co_return values;
  }
  co_return std::nullopt;
}

} // namespace dns
