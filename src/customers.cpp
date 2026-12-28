#include "customers.h"

#include <algorithm>
#include <map>

#include "database.h"
#include "ic_api.h"
#include "settings.h"

using database::Query;

namespace customers {

namespace {

const char *const k_columns = "SELECT canister, since_ns, trusted, per_day, "
                              "people, stopped, by_hand, checked_ns, "
                              "forgiven_ns FROM customers ";

Customer read(Query &query) {
  Customer c;
  c.canister = query.text(0);
  c.since_ns = query.integer(1);
  c.trusted = query.integer(2) != 0;
  c.per_day = static_cast<uint64_t>(query.integer(3));
  c.people = static_cast<uint64_t>(query.integer(4));
  c.stopped = query.text(5);
  c.by_hand = query.integer(6) != 0;
  c.checked_ns = query.integer(7);
  c.forgiven_ns = query.integer(8);
  return c;
}

const int64_t k_hour_ns = 3600 * database::k_second_ns;
// The manager is asked again after a day. Without an answer it goes on for two
// more days.
const int64_t k_check_ns = database::k_day_ns;
const int64_t k_patience_ns = 3 * database::k_day_ns;
// A mail waits for it, and "later" has to come within a minute
// Clearly less than what is too slow for a mail that waits, in mails.cpp
const uint32_t k_wait_seconds = 10;

// Whom the manager does not know, and until when we don't ask again
std::map<std::string, int64_t> g_strangers;
const size_t k_most_strangers = 1000;

// After a question without an answer
int64_t g_silent_until = 0;
const int64_t k_silence_ns = 300 * database::k_second_ns;

// Questions about somebody unknown or known that wait for an answer
int g_questions = 0;
const int k_most_questions = 50;

// Answers can come in another order than the questions: when the question of
// the last answer was asked, with a number, as several can have the same time.
// Only for those with an open question.
using When = std::pair<int64_t, uint64_t>;
struct Open {
  int questions = 0;
  When answered;
};
uint64_t g_number = 0;
std::map<std::string, Open> g_open;

class Asked {
public:
  explicit Asked(std::string canister) : m_canister(std::move(canister)) {
    ++g_questions;
    ++g_open[m_canister].questions;
  }
  ~Asked() {
    --g_questions;
    if (--g_open[m_canister].questions == 0) g_open.erase(m_canister);
  }
  Asked(const Asked &) = delete;
  Asked &operator=(const Asked &) = delete;

private:
  std::string m_canister;
};

Admitted without_manager(const std::optional<Customer> &c) {
  return c && database::now() - c->checked_ns < k_patience_ns
             ? Admitted::Yes
             : Admitted::Unclear;
}

// Null without an answer
IC_Task<std::optional<bool>> manager_knows(std::string manager,
                                           std::string canister) {
  IC_CallResult<IC_CallReply> reply =
      co_await IC_Call::bounded_wait(CandidTypePrincipal{manager}, "deployment")
          .with_arg(CandidTypePrincipal{canister})
          .change_timeout(k_wait_seconds);
  if (!reply) co_return std::nullopt;
  // The deployment that the canister is a part of. Only its backend sends mail.
  bool known = false;
  std::string backend;
  std::optional<uint64_t> ended_ns;
  reply->decode(CandidTypeVecOf(
      [&]() -> CandidType {
        backend = "";
        ended_ns.reset();
        CandidTypeRecord r;
        r.append("canister", CandidTypePrincipal{&backend});
        r.append("ended_ns", CandidTypeOptNat64{&ended_ns});
        return r;
      },
      [&]() { known = known || (backend == canister && !ended_ns); }));
  co_return known;
}

} // namespace

IC_Task<Admitted> admit(std::string canister) {
  std::optional<Customer> c = find(canister);
  if (c && c->by_hand) co_return Admitted::Yes;
  const std::string manager = settings::get().manager;
  if (manager.empty()) co_return Admitted::No;
  if (c && database::now() - c->checked_ns < k_check_ns)
    co_return Admitted::Yes;
  const auto stranger = g_strangers.find(canister);
  const bool unknown = !c || dropped(*c);
  if (unknown && stranger != g_strangers.end() &&
      database::now() < stranger->second)
    co_return Admitted::No;
  // It gave no answer a moment ago: nobody waits for it again
  if (database::now() < g_silent_until) co_return without_manager(c);

  // So that nobody can fill the memory with mails that wait, or the queue to
  // the manager
  if (g_questions >= k_most_questions) co_return without_manager(c);
  const Asked counted(canister);
  const When asked{database::now(), ++g_number};
  const std::optional<bool> known = co_await manager_knows(manager, canister);
  c = find(canister); // a controller or a second call can have changed it
  if (c && c->by_hand) co_return Admitted::Yes;
  // The answer of another manager says nothing
  if (settings::get().manager != manager) co_return Admitted::Unclear;
  const int64_t now = database::now();
  if (!known) {
    g_silent_until = now + k_silence_ns;
    co_return without_manager(c);
  }
  When &answered = g_open[canister].answered;
  // The answer to a later question holds
  if (asked < answered)
    co_return c && !dropped(*c) ? Admitted::Yes : Admitted::No;
  answered = asked;
  if (*known) {
    if (!c) database::log(canister + " is new, by the manager");
    database::run("INSERT INTO customers(canister, since_ns, trusted, per_day, "
                  "by_hand, checked_ns) VALUES(?1, ?2, 0, 0, 0, ?2) "
                  "ON CONFLICT(canister) DO UPDATE SET checked_ns = "
                  "excluded.checked_ns",
                  canister, now);
    co_return Admitted::Yes;
  }
  // It stays here, so that a stop holds when the manager has it again
  if (c && !dropped(*c)) {
    database::run("UPDATE customers SET checked_ns = 0 WHERE canister = ?",
                  canister);
    database::log(canister + " may not send: the manager does not have it");
  }
  if (g_strangers.size() >= k_most_strangers) g_strangers.clear();
  g_strangers[canister] = now + k_hour_ns;
  co_return Admitted::No;
}

bool dropped(const Customer &customer) {
  return !customer.by_hand &&
         (customer.checked_ns == 0 || settings::get().manager.empty());
}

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

void other_manager() {
  g_strangers.clear();
  g_silent_until = 0;
  // Without an answer they go on for two more days, as always
  database::run("UPDATE customers SET checked_ns = min(checked_ns, ?) WHERE "
                "checked_ns <> 0",
                database::now() - k_check_ns);
}

void put(const std::string &canister, bool trusted, uint64_t per_day) {
  database::run("INSERT INTO customers(canister, since_ns, trusted, per_day, "
                "by_hand, checked_ns) VALUES(?, ?, ?, ?, 1, 0) "
                "ON CONFLICT(canister) DO UPDATE SET trusted = "
                "excluded.trusted, per_day = excluded.per_day, by_hand = "
                "by_hand OR checked_ns = 0 OR ?",
                canister, database::now(), trusted, per_day,
                settings::get().manager.empty());
  g_strangers.erase(canister);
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
  return database::run("UPDATE customers SET stopped = ?1, forgiven_ns = CASE "
                       "WHEN ?1 = '' THEN ?2 ELSE forgiven_ns END "
                       "WHERE canister = ?3",
                       why, database::now(), canister) != 0;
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
