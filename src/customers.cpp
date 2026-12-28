#include "customers.h"

#include <algorithm>

#include "database.h"
#include "settings.h"

using database::Query;

namespace customers {

namespace {

const char *const k_columns = "SELECT canister, since_ns, trusted, per_day, "
                              "people, stopped FROM customers ";

Customer read(Query &query) {
  Customer c;
  c.canister = query.text(0);
  c.since_ns = query.integer(1);
  c.trusted = query.integer(2) != 0;
  c.per_day = static_cast<uint64_t>(query.integer(3));
  c.people = static_cast<uint64_t>(query.integer(4));
  c.stopped = query.text(5);
  return c;
}

} // namespace

std::optional<Customer> find(const std::string &canister) {
  const std::string sql = std::string(k_columns) + "WHERE canister = ?";
  Query query(sql.c_str(), canister);
  if (!query.next()) return std::nullopt;
  return read(query);
}

std::vector<Customer> list() {
  std::vector<Customer> out;
  const std::string sql =
      std::string(k_columns) + "ORDER BY since_ns, canister";
  Query query(sql.c_str());
  while (query.next())
    out.push_back(read(query));
  return out;
}

void put(const std::string &canister, bool trusted, uint64_t per_day) {
  database::run("INSERT INTO customers(canister, since_ns, trusted, per_day) "
                "VALUES(?, ?, ?, ?) ON CONFLICT(canister) DO UPDATE SET "
                "trusted = excluded.trusted, per_day = excluded.per_day",
                canister, database::now(), trusted, per_day);
}

bool remove(const std::string &canister) {
  return database::run("DELETE FROM customers WHERE canister = ?", canister) !=
         0;
}

void set_people(const std::string &canister, uint64_t people) {
  database::run("UPDATE customers SET people = ? WHERE canister = ?",
                std::min<uint64_t>(people, 1'000'000), canister);
}

bool stop(const std::string &canister, const std::string &why) {
  return database::run("UPDATE customers SET stopped = ? WHERE canister = ?",
                       why, canister) != 0;
}

uint64_t limit(const Customer &customer) {
  if (customer.per_day != 0) return customer.per_day;
  const Settings s = settings::get();
  const bool first =
      !customer.trusted &&
      database::now() - customer.since_ns <
          static_cast<int64_t>(s.first_days) * database::k_day_ns;
  return first ? std::min(s.first_most,
                          s.first_base + s.first_per_person * customer.people)
               : std::min(s.most, s.base + s.per_person * customer.people);
}

// A mail that Amazon refused counts too: it costs us the same. One that Amazon
// did not take yet comes again and counts then; k_most_in_vain caps those.
uint64_t used(const std::string &canister) {
  return static_cast<uint64_t>(database::number(
      "SELECT COALESCE(SUM(recipients), 0) FROM mails WHERE canister = ? AND "
      "created_ns > ?",
      canister, database::now() - database::k_day_ns));
}

uint64_t total_limit() {
  const Settings s = settings::get();
  const auto quota =
      static_cast<uint64_t>(database::get_number("account.quota"));
  return quota == 0 ? s.total_per_day
                    : std::min(s.total_per_day, quota * s.total_percent / 100);
}

uint64_t total_used() {
  return static_cast<uint64_t>(
      database::number("SELECT COALESCE(SUM(recipients), 0) FROM mails WHERE "
                       "created_ns > ?",
                       database::now() - database::k_day_ns));
}

} // namespace customers
