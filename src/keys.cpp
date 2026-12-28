#include "keys.h"

#include <algorithm>

#include "database.h"

namespace keys {

namespace {

const int64_t k_most_keys = 2;

bool made_of(const std::string &text, const char *extra) {
  return std::all_of(text.begin(), text.end(), [&](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c != '\0' && std::string(extra).find(c) != std::string::npos);
  });
}

} // namespace

std::vector<Info> list() {
  std::vector<Info> out;
  database::Query query(
      "SELECT id, added_ns, used FROM keys ORDER BY added_ns");
  while (query.next())
    out.push_back({query.text(0), query.integer(1), query.integer(2) != 0});
  return out;
}

std::string add(const std::string &id, const std::string &secret) {
  if (id.size() < 16 || id.size() > 128 || !made_of(id, ""))
    return "the access key id is not one of Amazon's";
  if (secret.size() < 30 || secret.size() > 128 ||
      !made_of(secret, "abcdefghijklmnopqrstuvwxyz+/="))
    return "the secret access key is not one of Amazon's";
  if (known(id))
    return "this key is here already: try it with test_key, or remove it first";
  if (database::number("SELECT COUNT(*) FROM keys") >= k_most_keys)
    return "there are two keys already: remove one first";
  const int64_t serial = database::get_number("keys.serial") + 1;
  database::set_number("keys.serial", serial);
  database::run(
      "INSERT INTO keys(id, secret, added_ns, serial) VALUES(?, ?, ?, ?)", id,
      secret, database::now(), serial);
  return "";
}

bool known(const std::string &id) {
  return database::number("SELECT COUNT(*) FROM keys WHERE id = ?", id) != 0;
}

std::optional<int64_t> serial(const std::string &id) {
  database::Query query("SELECT serial FROM keys WHERE id = ?", id);
  if (!query.next()) return std::nullopt;
  return query.integer(0);
}

bool used(const std::string &id) {
  return database::number("SELECT COUNT(*) FROM keys WHERE id = ? AND used = 1",
                          id) != 0;
}

std::string in_use() {
  database::Query query("SELECT id FROM keys WHERE used = 1");
  return query.next() ? query.text(0) : "";
}

void use(const std::string &id) {
  database::run("UPDATE keys SET used = (id = ?)", id);
}

bool remove(const std::string &id) {
  return database::run("DELETE FROM keys WHERE id = ?", id) != 0;
}

std::string short_id(const std::string &id) {
  return "..." + id.substr(id.size() - std::min<size_t>(4, id.size()));
}

std::optional<std::string> sign(const sigv4::Request &request,
                                const sigv4::Scope &scope,
                                const std::string &id) {
  database::Query query(
      "SELECT id, secret FROM keys "
      "WHERE CASE WHEN ?1 = '' THEN used = 1 ELSE id = ?1 END",
      id);
  if (!query.next()) return std::nullopt;
  return sigv4::authorization(request, scope, query.text(0), query.text(1));
}

} // namespace keys
