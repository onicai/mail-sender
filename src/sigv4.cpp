#include "sigv4.h"

#include <algorithm>

#include "sha256.h"

namespace sigv4 {

namespace {

std::string sha256_text(const std::string &text) {
  return sha256_hex(reinterpret_cast<const uint8_t *>(text.data()),
                    text.size());
}

std::string bytes(const std::array<uint8_t, 32> &hash) {
  return {hash.begin(), hash.end()};
}

std::string hex(const std::array<uint8_t, 32> &hash) {
  static const char *const digits = "0123456789abcdef";
  std::string out;
  for (const uint8_t byte : hash) {
    out += digits[byte >> 4];
    out += digits[byte & 0xf];
  }
  return out;
}

std::string padded(int64_t value, size_t width) {
  std::string out = std::to_string(value);
  return std::string(width - std::min(width, out.size()), '0') + out;
}

} // namespace

std::array<uint8_t, 32> hmac_sha256(const std::string &key,
                                    const std::string &data) {
  const size_t k_block = 64;
  std::string block =
      key.size() > k_block
          ? bytes(sha256(reinterpret_cast<const uint8_t *>(key.data()),
                         key.size()))
          : key;
  block.resize(k_block, '\0');
  std::string inner = block;
  std::string outer = block;
  for (char &c : inner)
    c = static_cast<char>(c ^ 0x36);
  for (char &c : outer)
    c = static_cast<char>(c ^ 0x5c);
  inner += data;
  outer += bytes(
      sha256(reinterpret_cast<const uint8_t *>(inner.data()), inner.size()));
  return sha256(reinterpret_cast<const uint8_t *>(outer.data()), outer.size());
}

std::string timestamp(int64_t ns) {
  const int64_t seconds = ns / 1'000'000'000;
  const int64_t day = seconds / 86'400;
  const int64_t rest = seconds % 86'400;
  // The day as a date, for days since 1970 (Howard Hinnant's civil_from_days)
  const int64_t z = day + 719'468;
  const int64_t era = z / 146'097;
  const int64_t doe = z - era * 146'097;
  const int64_t yoe = (doe - doe / 1460 + doe / 36'524 - doe / 146'096) / 365;
  const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const int64_t mp = (5 * doy + 2) / 153;
  const int64_t d = doy - (153 * mp + 2) / 5 + 1;
  const int64_t m = mp < 10 ? mp + 3 : mp - 9;
  const int64_t y = yoe + era * 400 + (m <= 2 ? 1 : 0);
  return padded(y, 4) + padded(m, 2) + padded(d, 2) + "T" +
         padded(rest / 3600, 2) + padded(rest / 60 % 60, 2) +
         padded(rest % 60, 2) + "Z";
}

std::string authorization(const Request &request, const Scope &scope,
                          const std::string &key_id,
                          const std::string &secret) {
  std::string names;
  std::string canonical =
      request.method + "\n" + request.path + "\n" + request.query + "\n";
  for (const auto &[name, value] : request.headers) {
    canonical += name + ":" + value + "\n";
    if (!names.empty()) names += ";";
    names += name;
  }
  canonical += "\n" + names + "\n" + request.payload_sha256;

  const std::string at = request.headers.at("x-amz-date");
  const std::string date = at.substr(0, 8);
  const std::string whole_scope =
      date + "/" + scope.region + "/" + scope.service + "/aws4_request";
  const std::string to_sign = "AWS4-HMAC-SHA256\n" + at + "\n" + whole_scope +
                              "\n" + sha256_text(canonical);

  std::string key = bytes(hmac_sha256("AWS4" + secret, date));
  key = bytes(hmac_sha256(key, scope.region));
  key = bytes(hmac_sha256(key, scope.service));
  key = bytes(hmac_sha256(key, "aws4_request"));
  return "AWS4-HMAC-SHA256 Credential=" + key_id + "/" + whole_scope +
         ", SignedHeaders=" + names +
         ", Signature=" + hex(hmac_sha256(key, to_sign));
}

} // namespace sigv4
