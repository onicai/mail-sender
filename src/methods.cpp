// The controllers' methods and the canister's entry points. Each checks its own
// caller: the inspection of a call runs on one node, and not for a call from
// another canister.

#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "alarms.h"
#include "api.h"
#include "customers.h"
#include "database.h"
#include "domains.h"
#include "gate.h"
#include "ic_api.h"
#include "ic_async.h"
#include "keys.h"
#include "reports.h"
#include "ses.h"
#include "settings.h"
#include "site.h"
#include "version.h"

using database::Query;

namespace {

void require_controller(IC_API &ic_api) {
  if (!ic_api.is_controller(ic_api.get_caller()))
    IC_API::trap("controllers only");
}

void refuse(const std::string &why) {
  if (!why.empty()) IC_API::trap(why);
}

CandidTypeNat64 nat(int64_t value) {
  return CandidTypeNat64{static_cast<uint64_t>(value)};
}

struct Page {
  int64_t before;
  int64_t limit;
};

Page read_page(IC_API &ic_api) {
  std::optional<uint64_t> before;
  uint64_t limit = 0;
  CandidTypeRecord r;
  r.append("before", CandidTypeOptNat64{&before});
  r.append("limit", CandidTypeNat64{&limit});
  ic_api.from_wire(r);
  const auto most = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
  return {static_cast<int64_t>(std::min(before.value_or(most), most)),
          static_cast<int64_t>(std::clamp<uint64_t>(limit, 1, 100))};
}

CandidTypeRecord key_value(const keys::Info &key, bool due) {
  CandidTypeRecord r;
  r.append("access_key_id", CandidTypeText{key.id});
  r.append("added_ns", nat(key.added_ns));
  r.append("used", CandidTypeBool{key.used});
  r.append("due", CandidTypeBool{due});
  return r;
}

CandidTypeRecord customer_value(const Customer &c, uint64_t used,
                                uint64_t limit) {
  CandidTypeRecord r;
  r.append("canister", CandidTypePrincipal{c.canister});
  r.append("since_ns", nat(c.since_ns));
  r.append("by_hand", CandidTypeBool{c.by_hand});
  r.append("dropped", CandidTypeBool{customers::dropped(c)});
  r.append("trusted", CandidTypeBool{c.trusted});
  r.append("per_day", CandidTypeNat64{c.per_day});
  r.append("people", CandidTypeNat64{c.people});
  r.append("stopped", CandidTypeText{c.stopped});
  r.append("recipients_today", CandidTypeNat64{used});
  r.append("limit_today", CandidTypeNat64{limit});
  return r;
}

CandidTypeRecord mail_value(int64_t id, const std::string &canister,
                            const std::string &outbox_id, int64_t created_ns,
                            int64_t size, int64_t recipients,
                            const std::string &state) {
  CandidTypeRecord r;
  r.append("id", nat(id));
  r.append("canister", CandidTypePrincipal{canister});
  r.append("outbox_id", CandidTypeText{outbox_id});
  r.append("created_ns", nat(created_ns));
  r.append("size", nat(size));
  r.append("recipients", nat(recipients));
  r.append("state", CandidTypeText{state});
  return r;
}

CandidTypeRecord domain_value(const std::string &name, const std::string &state,
                              const std::string &problem, int64_t alive_ns,
                              int64_t looked_ns, int64_t next_ns) {
  CandidTypeRecord r;
  r.append("name", CandidTypeText{name});
  r.append("state", CandidTypeText{state});
  r.append("problem", CandidTypeText{problem});
  r.append("alive_ns", nat(alive_ns));
  r.append("looked_ns", nat(looked_ns));
  r.append("next_ns", nat(next_ns));
  return r;
}

CandidTypeRecord line_value(int64_t id, int64_t at_ns,
                            const std::string &what) {
  CandidTypeRecord r;
  r.append("id", nat(id));
  r.append("at_ns", nat(at_ns));
  r.append("what", CandidTypeText{what});
  return r;
}

// Any valid principal, for the type of an empty vec
const char *const k_nobody = "aaaaa-aa";

// Tries the key, uses it when it works, and replies what happened
IC_Task<std::string> try_key(std::string id) {
  const std::optional<int64_t> tried = keys::serial(id);
  const std::string problem = co_await gate::ask(id);
  // Removed meanwhile, or handed in again with another secret
  if (!tried || keys::serial(id) != tried) co_return "The key is gone again.";
  if (!problem.empty() && keys::used(id))
    co_return "This key is in use, and stays so. " +
        (problem == gate::k_no_answer
             ? std::string("Only this try failed: " + problem + ".")
             : "No mail can go out with it: " + problem + ".");
  if (!problem.empty())
    co_return "The key is kept, but it is not used: " + problem +
        ". Try test_key later, or remove it with remove_key.";
  keys::use(id);
  gate::open();
  database::log("the key " + keys::short_id(id) + " is in use");
  co_return "The key works and is in use.";
}

IC_Async set_key_async() {
  IC_API ic_api(CanisterUpdate{"set_key"}, false);
  require_controller(ic_api);
  std::string id;
  {
    std::string secret;
    CandidTypeRecord r;
    r.append("access_key_id", CandidTypeText{&id});
    r.append("secret_access_key", CandidTypeText{&secret});
    ic_api.from_wire(r);
    refuse(keys::add(id, secret));
  }
  database::log("the key " + keys::short_id(id) + " was handed in");
  const std::string result = co_await try_key(id);
  ic_api.to_wire(CandidTypeText{result});
}

IC_Async test_key_async() {
  IC_API ic_api(CanisterUpdate{"test_key"}, false);
  require_controller(ic_api);
  std::string id;
  ic_api.from_wire(CandidTypeText{&id});
  if (!keys::known(id)) IC_API::trap("there is no such key");
  const std::string result = co_await try_key(id);
  ic_api.to_wire(CandidTypeText{result});
}

// Each in a message of its own, so that a trap in one stops no other
void start_timers() {
  const auto minute = static_cast<uint64_t>(60 * database::k_second_ns);
  IC_API::set_timer_recurring(minute, [] { domains::work(); });
  IC_API::set_timer_recurring(minute, [] { reports::read_queue(); });
  IC_API::set_timer_recurring(minute, [] { reports::bring(); });
  IC_API::set_timer_recurring(minute, [] { alarms::send(); });
  IC_API::set_timer_recurring(10 * minute, [] { alarms::look(); });
}

CandidTypeRecord settings_reader(Settings &s) {
  CandidTypeRecord r;
  for (const auto &[name, value] : settings::texts(s))
    r.append(name, CandidTypeText{value});
  for (const auto &[name, value] : settings::numbers(s))
    r.append(name, CandidTypeNat64{value});
  return r;
}

} // namespace

void canister_init() {
  IC_API ic_api(CanisterInit{std::string(__func__)}, false);
  ic_api.from_wire();
  database::open();
  start_timers();
}

void canister_post_upgrade() {
  IC_API ic_api(CanisterPostUpgrade{std::string(__func__)}, false);
  database::open();
  database::log(std::string("upgraded to ") + k_version);
  start_timers();
}

void canister_inspect_message() {
  IC_API ic_api(CanisterInspectMessage{std::string(__func__)}, false);
  // Before a call costs anything. A mail server is a canister, and its calls
  // don't come through here.
#ifdef MAIL_SENDER_TEST_HOOKS
  if (customers::find(ic_api.get_caller().get_text())) {
    ic_api.accept_message();
    return;
  }
#endif
  require_controller(ic_api);
  ic_api.accept_message();
}

void set_key() { set_key_async(); }
void test_key() { test_key_async(); }

void remove_key() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::string id;
  ic_api.from_wire(CandidTypeText{&id});
  if (!keys::remove(id)) IC_API::trap("there is no such key");
  database::log("the key " + keys::short_id(id) + " was removed");
  ic_api.to_wire();
}

void set_settings() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  Settings s;
  ic_api.from_wire(settings_reader(s));
  const Settings before = settings::get();
  const bool other_region = s.region != before.region;
  refuse(settings::set(s));
  if (other_region || s.account != before.account ||
      s.configuration_set != before.configuration_set)
    domains::look_again(other_region || s.account != before.account);
  if (s.manager != before.manager) customers::other_manager();
  if (other_region) {
    // What Amazon allows us is another number there: no mail before it is asked
    database::set_number("account.quota", 0);
    database::set_number("account.asked_ns", 0);
    database::set_text("account.review", "");
    gate::close("Amazon was not asked yet in " + s.region);
  }
  database::log("new settings");
  ic_api.to_wire();
}

void set_customer() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::string canister;
  bool trusted = false;
  uint64_t per_day = 0;
  CandidTypeRecord r;
  r.append("trusted", CandidTypeBool{&trusted});
  r.append("per_day", CandidTypeNat64{&per_day});
  CandidArgs args;
  args.append(CandidTypePrincipal{&canister});
  args.append(r);
  ic_api.from_wire(args);
  if (per_day > 1'000'000) IC_API::trap("per_day is more than 1000000");
  customers::put(canister, trusted, per_day);
  database::log(canister + " was set by hand: " +
                (trusted ? "trusted, " : "not trusted, ") +
                std::to_string(per_day) + " a day");
  ic_api.to_wire();
}

void remove_customer() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::string canister;
  ic_api.from_wire(CandidTypePrincipal{&canister});
  if (!customers::remove(canister)) IC_API::trap("there is no such customer");
  database::log(canister + " was removed");
  ic_api.to_wire();
}

void stop_sending() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::optional<std::string> canister;
  std::string why;
  CandidArgs args;
  args.append(CandidTypeOptPrincipal{&canister});
  args.append(CandidTypeText{&why});
  ic_api.from_wire(args);
  if (why.empty() || why.size() > 200)
    IC_API::trap("say why, in up to 200 characters");
  if (!canister) gate::stop(why);
  else if (!customers::stop(*canister, why))
    IC_API::trap("there is no such customer");
  database::log(canister.value_or("everybody") + " is stopped: " + why);
  ic_api.to_wire();
}

void allow_sending() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::optional<std::string> canister;
  ic_api.from_wire(CandidTypeOptPrincipal{&canister});
  if (!canister) gate::stop("");
  else if (!customers::stop(*canister, ""))
    IC_API::trap("there is no such customer");
  database::log(canister.value_or("everybody") + " may send again");
  ic_api.to_wire();
}

void get_settings() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  require_controller(ic_api);
  ic_api.from_wire();
  Settings s = settings::get();
  CandidTypeRecord r;
  for (const auto &[name, value] : settings::texts(s))
    r.append(name, CandidTypeText{*value});
  for (const auto &[name, value] : settings::numbers(s))
    r.append(name, CandidTypeNat64{*value});
  ic_api.to_wire(r);
}

void status() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  require_controller(ic_api);
  ic_api.from_wire();
  const int64_t now = database::now();
  const int64_t key_ns =
      static_cast<int64_t>(settings::get().key_days) * database::k_day_ns;
  std::vector<CandidType> known;
  for (const keys::Info &key : keys::list())
    known.push_back(key_value(key, now - key.added_ns >= key_ns));
  const int64_t asked_ns = database::get_number("account.asked_ns");
  std::optional<bool> sandbox;
  if (asked_ns != 0) sandbox = database::get_number("account.sandbox") != 0;

  CandidTypeRecord r;
  r.append("version", CandidTypeText{std::string(k_version)});
  r.append("stopped", CandidTypeText{gate::stopped()});
  r.append("waiting", CandidTypeText{gate::closed()});
  r.append("trouble", CandidTypeText{database::get_text("mails.trouble")});
  r.append("keys", CandidTypeVecOf(key_value({"", 0, false}, false), known));
  r.append("sandbox", CandidTypeOptBool{sandbox});
  r.append("review", CandidTypeText{database::get_text("account.review")});
  r.append("asked_ns", nat(asked_ns));
  r.append("recipients_today", CandidTypeNat64{customers::total_used()});
  r.append("limit_today", CandidTypeNat64{customers::total_limit()});
  r.append("in_doubt",
           nat(database::number("SELECT COUNT(*) FROM mails WHERE state = "
                                "'open' AND created_ns > ?",
                                now - 7 * database::k_day_ns)));
  r.append("twice", nat(reports::twice()));
  r.append("unreported", nat(reports::unreported()));
  r.append("queue_read_ns", nat(database::get_number("queue.read_ns")));
  r.append("reports_waiting",
           nat(database::number("SELECT COUNT(*) FROM reports")));
  r.append("cycles", CandidTypeNat{ic_api.get_canister_self_cycle_balance()});
  r.append("memory_bytes", nat(db::stable_memory_bytes()));
  ic_api.to_wire(r);
}

void customers_list() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  require_controller(ic_api);
  ic_api.from_wire();
  std::vector<CandidType> values;
  for (const Customer &c : customers::list())
    values.push_back(
        customer_value(c, customers::used(c.canister), customers::limit(c)));
  Customer nobody;
  nobody.canister = k_nobody;
  ic_api.to_wire(CandidTypeVecOf(customer_value(nobody, 0, 0), values));
}

void domains_list() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  require_controller(ic_api);
  std::string canister;
  ic_api.from_wire(CandidTypePrincipal{&canister});
  std::vector<CandidType> values;
  Query row("SELECT name, state, problem, alive_ns, looked_ns, next_ns FROM "
            "domains WHERE canister = ? ORDER BY name",
            canister);
  while (row.next())
    values.push_back(domain_value(row.text(0), row.text(1), row.text(2),
                                  row.integer(3), row.integer(4),
                                  row.integer(5)));
  ic_api.to_wire(CandidTypeVecOf(domain_value("", "", "", 0, 0, 0), values));
}

void mails_list() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  require_controller(ic_api);
  const Page page = read_page(ic_api);
  std::vector<CandidType> values;
  Query row("SELECT id, canister, outbox_id, created_ns, size, recipients, "
            "state FROM mails WHERE id < ? ORDER BY id DESC LIMIT ?",
            page.before, page.limit);
  while (row.next())
    values.push_back(mail_value(row.integer(0), row.text(1), row.text(2),
                                row.integer(3), row.integer(4), row.integer(5),
                                row.text(6)));
  ic_api.to_wire(
      CandidTypeVecOf(mail_value(0, k_nobody, "", 0, 0, 0, ""), values));
}

void log_lines() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  require_controller(ic_api);
  const Page page = read_page(ic_api);
  std::vector<CandidType> values;
  Query row("SELECT id, at_ns, what FROM log WHERE id < ? "
            "ORDER BY id DESC LIMIT ?",
            page.before, page.limit);
  while (row.next())
    values.push_back(line_value(row.integer(0), row.integer(1), row.text(2)));
  ic_api.to_wire(CandidTypeVecOf(line_value(0, 0, ""), values));
}

// The nodes compare what this leaves of an answer, and take what they agree on
void agree() {
  IC_API ic_api(CanisterQuery{std::string(__func__)}, false);
  IC_HttpTransformArgs args;
  ic_api.from_wire(args);
  const std::string about(args.context.begin(), args.context.end());
  ic_api.to_wire(about == "file" ? site::agreed(args.response)
                                 : ses::agreed(args.response));
}
