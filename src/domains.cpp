#include "domains.h"

#include <algorithm>
#include <map>
#include <optional>
#include <utility>

#include "api.h"
#include "customers.h"
#include "database.h"
#include "dns.h"
#include "ic_api.h"
#include "names.h"
#include "ses.h"
#include "settings.h"
#include "site.h"

using database::k_day_ns;
using database::k_second_ns;
using database::now;
using database::Query;

namespace domains {

namespace {

// A mail server that asks again sooner hears the last result
const int64_t k_apart_ns = 60 * k_second_ns;
// Something gave no answer: again after this
const int64_t k_again_ns = 3600 * k_second_ns;
// A website that can't be read, or a record that is gone, stops a domain that
// was fine after this
const int64_t k_patience_ns = 3 * k_day_ns;
// A domain that nobody asked about, and that was not ready, is forgotten
const int64_t k_forget_ns = 30 * k_day_ns;
// A round that runs longer trapped on the way
const int64_t k_stuck_ns = 15 * 60 * k_second_ns;
const int k_most_in_a_round = 20;
const int64_t k_most_domains = 5; // of one customer
// Its records have longer names: Amazon's token and ._domainkey. come before it
const size_t k_longest_name = 200;
const int64_t k_new_a_day = 5; // places at Amazon, for one customer

// Each costs about ten calls out. A mail server that waits for its records asks
// 144 times on the first day.
const int64_t k_most_looks_a_day = 200;

int64_t g_running_since = 0;

// What each mail server had today. An upgrade forgets it.
struct Today {
  int64_t day{0};
  std::map<std::string, int64_t> looks;
  std::map<std::string, int64_t> made; // places at Amazon
};
Today g_today;

Today &today() {
  const int64_t day = now() / k_day_ns;
  if (g_today.day != day) g_today = Today{day, {}, {}};
  return g_today;
}

struct Domain {
  std::string name;
  std::string canister;
  std::string state;
  std::string problem;
  int64_t proved_ns{0};  // when the file last named this mail server
  int64_t records_ns{0}; // when the DKIM records were last there
  std::string placed;    // the ses::where() where it may send
};

// The place of a domain at Amazon, whoever sends for it
struct Place {
  std::vector<std::string> tokens; // empty until Amazon gave them
  std::string zone;
  std::string found; // one 0 or 1 for each of records()
};

std::string joined(const std::vector<std::string> &texts) {
  std::string out;
  for (const std::string &text : texts)
    out += (out.empty() ? "" : " ") + text;
  return out;
}

std::vector<std::string> split(const std::string &text) {
  std::vector<std::string> out;
  size_t at = 0;
  while (at < text.size()) {
    const size_t end = std::min(text.find(' ', at), text.size());
    out.push_back(text.substr(at, end - at));
    at = end + 1;
  }
  return out;
}

std::optional<Domain> find(const std::string &name,
                           const std::string &canister) {
  Query query("SELECT state, problem, proved_ns, records_ns, placed FROM "
              "domains WHERE name = ? AND canister = ?",
              name, canister);
  if (!query.next()) return std::nullopt;
  return Domain{name,          canister,         query.text(0),
                query.text(1), query.integer(2), query.integer(3),
                query.text(4)};
}

Place place(const std::string &name) {
  Query query("SELECT tokens, zone, found FROM places WHERE name = ?", name);
  if (!query.next()) return {};
  return {split(query.text(0)), query.text(1), query.text(2)};
}

std::vector<Record> records(const std::string &name, const Place &place) {
  std::vector<Record> out;
  if (place.tokens.empty()) return out;
  for (const std::string &token : place.tokens)
    out.push_back({token + "._domainkey." + name, "CNAME",
                   token + "." + place.zone, true, false});
  out.push_back(
      {"bounces." + name, "MX", "10 " + ses::bounce_host(), false, false});
  out.push_back({"bounces." + name, "TXT", "v=spf1 include:amazonses.com ~all",
                 false, false});
  out.push_back({"_dmarc." + name, "TXT", "v=DMARC1; p=none", false, false});
  for (size_t i = 0; i < out.size() && i < place.found.size(); ++i)
    out[i].found = place.found[i] == '1';
  return out;
}

// Whether what the DNS has is good enough for the record
bool fits(const Record &record, const std::vector<std::string> &values) {
  return std::any_of(
      values.begin(), values.end(), [&](const std::string &value) {
        // Their own rules for forged mail stay
        if (record.value.rfind("v=DMARC1", 0) == 0)
          return value.rfind("v=DMARC1", 0) == 0;
        // The priority of the only mail host means nothing
        if (record.kind == "MX")
          return value.substr(value.find(' ') + 1) ==
                 record.value.substr(record.value.find(' ') + 1);
        if (record.value.rfind("v=spf1", 0) == 0)
          return value.rfind("v=spf1", 0) == 0 &&
                 ((value + " ").find(" include:amazonses.com ") !=
                      std::string::npos ||
                  (value + " ").find(" +include:amazonses.com ") !=
                      std::string::npos);
        return value == record.value;
      });
}

// Looks for each record. One that nobody answers for stays as it was.
IC_Task<std::string> look_for(std::vector<Record> wanted) {
  std::string found;
  for (const Record &record : wanted) {
    const uint16_t type = record.kind == "CNAME" ? dns::k_cname
                          : record.kind == "MX"  ? dns::k_mx
                                                 : dns::k_txt;
    const std::optional<std::vector<std::string>> values =
        co_await dns::look(record.name, type);
    found += (values ? fits(record, *values) : record.found) ? '1' : '0';
  }
  co_return found;
}

// Makes the domain's place at Amazon. Replies what went wrong, or empty.
IC_Task<std::string> make_place(std::string name, std::string canister) {
  if (database::run("INSERT OR IGNORE INTO places(name) VALUES(?)", name) !=
          0 &&
      ++today().made[canister] > k_new_a_day) {
    database::run("DELETE FROM places WHERE name = ?", name);
    co_return "This mail server asked for too many domains today. Try again "
              "tomorrow.";
  }
  const std::string trouble =
      "The mail provider did not take the domain yet. We try again.";
  const std::string region = settings::get().region;
  const std::string account = settings::get().account;
  const std::string made = co_await ses::make_identity(name);
  if (!made.empty()) {
    database::log("no place at Amazon for " + name + ": " + made);
    co_return trouble;
  }
  const std::optional<ses::Identity> identity = co_await ses::read_tokens(name);
  if (!identity || settings::get().region != region ||
      settings::get().account != account)
    co_return trouble;
  database::run("UPDATE places SET tokens = ?, zone = ? WHERE name = ?",
                joined(identity->tokens), identity->zone, name);
  co_return "";
}

// So that it is made again
void forget_place(const std::string &name) {
  database::run("UPDATE places SET tokens = '', zone = '', found = '' WHERE "
                "name = ?",
                name);
  database::run("UPDATE domains SET placed = '', records_ns = 0 WHERE name = ?",
                name);
}

void save(const Domain &d, int64_t next_ns) {
  const bool was = database::number("SELECT COUNT(*) FROM domains WHERE name = "
                                    "? AND canister = ? AND state = 'ready'",
                                    d.name, d.canister) != 0;
  const bool is = d.state == "ready";
  database::run("UPDATE domains SET state = ?, problem = ?, proved_ns = ?, "
                "records_ns = ?, placed = ?, looked_ns = ?, next_ns = ? "
                "WHERE name = ? AND canister = ?",
                d.state, d.problem, d.proved_ns, d.records_ns, d.placed, now(),
                next_ns, d.name, d.canister);
  if (is)
    database::run("UPDATE domains SET alive_ns = ?, worked = 1 WHERE name = ? "
                  "AND canister = ?",
                  now(), d.name, d.canister);
  if (was != is)
    database::log(d.canister + (is ? " may send for " : " may not send for ") +
                  d.name + (is ? "" : ": " + d.state));
}

// What decides where the domains are, also when a part of it is missing
std::string setup() {
  const Settings s = settings::get();
  return s.region + " " + s.account + " " + s.configuration_set;
}

// Where Amazon checks the records
std::string account() {
  const Settings s = settings::get();
  return s.region + " " + s.account;
}

// After a look that gave up: in an hour, or as early as somebody wanted
void look_sooner(const std::string &name, const std::string &canister) {
  database::run("UPDATE domains SET next_ns = min(next_ns, ?) WHERE name = ? "
                "AND canister = ?",
                now() + k_again_ns, name, canister);
}

// Takes the domain from all mail servers but its owner. The state of `looking`
// is saved at the end of its look.
void only_for(const std::string &owner, const std::string &name,
              const std::string &looking) {
  database::run(
      "UPDATE domains SET proved_ns = 0, worked = 0, "
      "problem = CASE WHEN state = 'ready' AND canister <> ?3 THEN "
      "'The domain names another mail server now.' ELSE problem END, "
      "state = CASE WHEN state = 'ready' AND canister <> ?3 THEN 'website' "
      "ELSE state END, next_ns = CASE WHEN state = 'ready' THEN "
      "min(next_ns, ?4) ELSE next_ns END WHERE name = ?1 AND canister <> ?2",
      name, owner, looking, now() + k_again_ns);
  // The owner does not wait for its daily look, and one that lost the domain by
  // a mistake is back soon
  database::run("UPDATE domains SET next_ns = min(next_ns, ?) WHERE name = ? "
                "AND canister = ? AND state <> 'ready'",
                now() + k_again_ns, name, owner);
}

// `round` is when the round began: a later one can be running by the end
IC_Task<void> look(std::string name, std::string canister, int64_t round) {
  const std::string before = setup();
  const std::string account_before = account();
  // A day later even when this traps; and it is not picked again meanwhile
  database::run(
      "UPDATE domains SET next_ns = ? WHERE name = ? AND canister = ?",
      now() + k_day_ns, name, canister);
  const customers::Admitted admitted = co_await customers::admit(canister);
  std::optional<Domain> d = find(name, canister);
  if (!d) co_return;
  if (g_running_since != round) {
    look_sooner(name, canister);
    co_return;
  }
  if (admitted == customers::Admitted::No) {
    d->state = "refused";
    d->problem = "This mail server is not one of those that may send this way.";
    save(*d, now() + k_day_ns);
    co_return;
  }

  std::string trouble;
  if (place(name).tokens.empty()) trouble = co_await make_place(name, canister);

  const site::Named named = co_await site::read(name);
  const bool ours = named.answered && named.canister == canister;
  const bool named_other = named.answered && !ours && !named.canister.empty();
  // At once: only one mail server gets the domain's mail
  if (g_running_since == round && (ours || named_other))
    only_for(named.canister, name, canister);

  bool verified = false;
  const std::vector<Record> wanted = records(name, place(name));
  if (!wanted.empty()) {
    const std::string found = co_await look_for(wanted);
    const std::optional<ses::Identity> identity =
        co_await ses::read_verified(name);
    if (g_running_since != round) {
      look_sooner(name, canister);
      co_return;
    }
    database::run("UPDATE places SET found = ? WHERE name = ?", found, name);
    // Without an answer, what was known holds: k_patience_ns ends it
    d = find(name, canister);
    if (!d) co_return;
    verified = identity ? identity->verified : d->records_ns != 0;
    bool there = true;
    for (size_t i = 0; i < wanted.size(); ++i)
      there = there && (found[i] == '1' || !wanted[i].needed);
    if (identity && !identity->verified) d->records_ns = 0;
    else if (identity && there) d->records_ns = now();
    if (!identity) trouble = "The mail provider gave no answer. We try again.";
    if (identity && identity->gone) {
      forget_place(name);
      d->placed = "";
      trouble = "The mail provider lost the domain. We set it up again.";
    }
  }

  const std::string placed = ses::where();
  const std::string set = settings::get().configuration_set;
  if (ours && verified && (placed.empty() || d->placed != placed)) {
    if (placed.empty()) {
      trouble = "Sending is not set up yet at our side.";
    } else {
      database::run("INSERT OR IGNORE INTO tenants(canister) VALUES(?)",
                    canister);
      database::run("INSERT OR IGNORE INTO uses(name, canister) VALUES(?, ?)",
                    name, canister);
      std::string problem = co_await ses::make_tenant(canister);
      if (problem.empty())
        problem = co_await ses::let_send(canister, name, set);
      if (problem.empty()) {
        d->placed = placed;
      } else {
        database::log("Amazon does not let " + canister + " send for " + name +
                      " yet: " + problem);
        trouble = "The mail provider did not take the domain yet. We try "
                  "again.";
      }
    }
  }

  // What it read can be old by now
  if (g_running_since != round) {
    look_sooner(name, canister);
    co_return;
  }
  if (ours) d->proved_ns = now();
  if (named_other) d->proved_ns = 0;

  // What Amazon found was perhaps in the account that we left
  if (account() != account_before) d->records_ns = 0;

  // Perhaps by a mistake: it is looked at again soon
  const bool lost = named_other && d->state == "ready";
  const bool proved = now() - d->proved_ns < k_patience_ns;
  const bool there = verified && now() - d->records_ns < k_patience_ns;
  d->problem = "";
  if (place(name).tokens.empty()) {
    d->state = "preparing";
    d->problem = trouble;
  } else if (!proved) {
    d->state = "website";
    d->problem = site::file_url(name) +
                 (named_other      ? " names another mail server."
                  : named.answered ? " does not name this mail server yet."
                                   : " could not be read.");
  } else if (!there) {
    d->state = "records";
    const std::string found = place(name).found;
    d->problem = found.rfind("111", 0) == 0
                     ? "The records are there. The mail provider still checks "
                       "them, which can take some hours."
                     : "";
  } else if (placed.empty() || d->placed != placed) {
    d->state = "preparing";
    d->problem = trouble;
  } else {
    d->state = "ready";
  }
  const bool unclear = lost || !trouble.empty() || !named.answered;
  // At once when a controller changed it meanwhile
  save(*d, setup() != before ? 0 : now() + (unclear ? k_again_ns : k_day_ns));
}

// Ends what let_send began, for every tenant. Replies what went wrong, or empty.
IC_Task<std::string> end_uses(std::string name) {
  std::vector<std::string> tenants;
  {
    Query query("SELECT canister FROM uses WHERE name = ?", name);
    while (query.next())
      tenants.push_back(query.text(0));
  }
  for (const std::string &tenant : tenants) {
    const std::string problem = co_await ses::let_send_no_more(tenant, name);
    if (!problem.empty()) co_return problem;
    database::run("DELETE FROM uses WHERE name = ? AND canister = ?", name,
                  tenant);
    // One that came back meanwhile
    database::run("UPDATE domains SET placed = '', next_ns = 0 WHERE name = ? "
                  "AND canister = ?",
                  name, tenant);
  }
  co_return "";
}

// Removes one place or tenant that no domain needs any more
IC_Task<void> clean_up() {
  database::run("DELETE FROM domains WHERE alive_ns < ? AND state <> 'ready'",
                now() - k_forget_ns);
  std::string name, tenant;
  {
    Query query("SELECT name FROM places WHERE retry_ns < ? AND NOT EXISTS "
                "(SELECT 1 FROM domains d WHERE d.name = places.name) LIMIT 1",
                now());
    if (query.next()) name = query.text(0);
  }
  if (!name.empty()) {
    database::run("UPDATE places SET retry_ns = ? WHERE name = ?",
                  now() + k_day_ns, name);
    std::string problem = co_await end_uses(name);
    if (problem.empty()) problem = co_await ses::delete_identity(name);
    database::log(problem.empty()
                      ? "the place of " + name + " at Amazon is gone"
                      : "Amazon did not delete " + name + ": " + problem);
    // A domain that came back meanwhile gets a new place
    if (problem.empty()) {
      database::run("DELETE FROM places WHERE name = ?", name);
      database::run("UPDATE domains SET placed = '', next_ns = 0 WHERE name = "
                    "?",
                    name);
    }
  }
  {
    Query query("SELECT canister FROM tenants WHERE retry_ns < ? AND NOT EXISTS"
                " (SELECT 1 FROM domains d WHERE d.canister = tenants.canister)"
                " LIMIT 1",
                now());
    if (query.next()) tenant = query.text(0);
  }
  if (tenant.empty()) co_return;
  database::run("UPDATE tenants SET retry_ns = ? WHERE canister = ?",
                now() + k_day_ns, tenant);
  const std::string problem = co_await ses::delete_tenant(tenant);
  if (!problem.empty()) co_return;
  database::run("DELETE FROM tenants WHERE canister = ?", tenant);
  database::run("DELETE FROM uses WHERE canister = ?", tenant);
  // One that came back meanwhile starts from the beginning
  database::run("UPDATE domains SET placed = '', next_ns = 0 WHERE canister = "
                "?",
                tenant);
}

} // namespace

IC_Async work() {
  if (g_running_since != 0 && now() - g_running_since < k_stuck_ns) co_return;
  const int64_t mine = g_running_since = now();
  for (int i = 0; i < k_most_in_a_round; ++i) {
    std::string name, canister;
    {
      Query query("SELECT name, canister FROM domains WHERE next_ns <= ? "
                  "ORDER BY next_ns LIMIT 1",
                  now());
      if (!query.next()) break;
      name = query.text(0);
      canister = query.text(1);
    }
    co_await look(name, canister, mine);
    // It took too long, and another round began
    if (g_running_since != mine) co_return;
  }
  co_await clean_up();
  if (g_running_since == mine) g_running_since = 0;
}

namespace {

// Remembers that the mail server wants the domain, and has it looked at soon.
// Replies why not, or empty.
std::string want(const std::string &name, const std::string &canister) {
  if (!find(name, canister)) {
    if (database::number("SELECT COUNT(*) FROM domains WHERE canister = ?",
                         canister) >= k_most_domains &&
        // Never one that worked, and has only a problem now. One whose website
        // names the server goes last: it can be ready soon.
        database::run("DELETE FROM domains WHERE canister = ?1 AND name = "
                      "(SELECT name FROM domains WHERE canister = ?1 AND "
                      "worked = 0 ORDER BY proved_ns <> 0, alive_ns LIMIT 1)",
                      canister) == 0)
      return "This mail server sends for too many domains already.";
    // The first look comes below, if there is one left today
    database::run("INSERT INTO domains(name, canister, state, next_ns) "
                  "VALUES(?, ?, 'preparing', ?)",
                  name, canister, now() + k_day_ns);
  }
  database::run("UPDATE domains SET alive_ns = ? WHERE name = ? AND canister = "
                "?",
                now(), name, canister);
  if (database::number("SELECT COUNT(*) FROM domains WHERE name = ? AND "
                       "canister = ? AND asked_ns <= ?",
                       name, canister, now() - k_apart_ns) != 0 &&
      ++today().looks[canister] <= k_most_looks_a_day) {
    database::run("UPDATE domains SET asked_ns = ?, next_ns = 0 WHERE name = ? "
                  "AND canister = ?",
                  now(), name, canister);
    IC_API::set_timer(0, [] { work(); });
  }
  return "";
}

IC_Task<Report> report(std::string name, std::string canister) {
  const std::string stranger =
      "This mail server is not one of those that may send this way.";
  if (!names::valid_domain(name))
    co_return Report{"refused", "The name of the domain is not valid.", {}};
  if (name.size() > k_longest_name)
    co_return Report{"refused", "The name of the domain is too long.", {}};
  const customers::Admitted admitted = co_await customers::admit(canister);
  if (admitted == customers::Admitted::No)
    co_return Report{"refused", stranger, {}};
  if (admitted == customers::Admitted::Unclear)
    co_return Report{"preparing",
                     "It is not clear yet whether this mail server may send "
                     "this way. We try again.",
                     {}};
  const std::string refused = want(name, canister);
  if (!refused.empty()) co_return Report{"refused", refused, {}};
  const Domain d = find(name, canister).value_or(Domain{});
  Report out{d.state, d.problem, records(name, place(name))};
  if (d.state == "ready" && !ready(name, canister)) out.state = "preparing";
  const std::optional<Customer> customer = customers::find(canister);
  if (customer && !customer->stopped.empty()) {
    out.state = "paused";
    out.problem =
        "Sending is paused for this mail server: " + customer->stopped;
  }
  co_return out;
}

CandidTypeRecord record_value(const Record &record) {
  CandidTypeRecord r;
  r.append("name", CandidTypeText{record.name});
  r.append("kind", CandidTypeText{record.kind});
  r.append("value", CandidTypeText{record.value});
  r.append("needed", CandidTypeBool{record.needed});
  r.append("found", CandidTypeBool{record.found});
  return r;
}

IC_Async relay_domain_async() {
  IC_API ic_api(CanisterUpdate{"relayDomain"}, false);
  std::string name;
  CandidTypeRecord argument;
  argument.append("domain", CandidTypeText{&name});
  ic_api.from_wire(argument);
  const Report found = co_await report(name, ic_api.get_caller().get_text());
  std::vector<CandidType> values;
  for (const Record &record : found.records)
    values.push_back(record_value(record));
  CandidTypeRecord r;
  r.append("ready", CandidTypeBool{found.state == "ready"});
  r.append("state", CandidTypeText{found.state});
  r.append("problem", CandidTypeText{found.problem});
  r.append("records", CandidTypeVecOf(record_value(Record{}), values));
  ic_api.to_wire(r);
}

} // namespace

bool ready(const std::string &name, const std::string &canister) {
  // The time counts too: nothing goes out for a domain whose daily look did not
  // happen
  return database::number("SELECT COUNT(*) FROM domains WHERE name = ? AND "
                          "canister = ? AND state = 'ready' AND "
                          "min(proved_ns, records_ns) > ? "
                          "AND placed = ? AND placed <> ''",
                          name, canister, now() - k_patience_ns - k_day_ns,
                          ses::where()) != 0;
}

void look_again(bool other_place) {
  if (other_place) {
    database::run("UPDATE places SET tokens = '', zone = '', found = ''");
    database::run("UPDATE domains SET placed = '', records_ns = 0");
  }
  database::run("UPDATE domains SET next_ns = 0");
}

void start() {
  g_running_since = 0;
  IC_API::set_timer_recurring(60 * static_cast<uint64_t>(k_second_ns),
                              [] { work(); });
}

} // namespace domains

void relayDomain() { domains::relay_domain_async(); }
