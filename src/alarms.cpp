#include "alarms.h"

#include <utility>
#include <vector>

#include "aws.h"
#include "database.h"
#include "gate.h"
#include "ic0.h"
#include "ic_api.h"
#include "json.h"
#include "keys.h"
#include "settings.h"

using database::get_number;
using database::get_text;
using database::k_day_ns;
using database::k_second_ns;
using database::now;
using database::Query;

namespace alarms {

namespace {
const int64_t k_hour_ns = 3600 * k_second_ns;
const int64_t k_patience_ns = 10 * 60 * k_second_ns;
const int64_t k_wait_ns = 7 * k_day_ns;
const int64_t k_keep_ns = 90 * k_day_ns;
} // namespace

void raise(const std::string &kind, const std::string &text) {
  if (database::number("SELECT COUNT(*) FROM alarms WHERE kind = ? AND at_ns > "
                       "?",
                       kind, now() - k_day_ns) != 0)
    return;
  database::run("DELETE FROM alarms WHERE at_ns < ?", now() - k_keep_ns);
  // The same one from a day before that still waits: one mail is enough
  database::run("DELETE FROM alarms WHERE kind = ? AND sent = 0", kind);
  database::run("INSERT INTO alarms(at_ns, kind, what) VALUES(?, ?, ?)", now(),
                kind, text);
  database::log("alarm: " + text);
}

void paused(const Customer &customer, const std::string &text) {
  raise("paused " + customer.canister + " " +
            std::to_string(customer.forgiven_ns),
        text);
}

IC_Async send() {
  const Settings s = settings::get();
  if (s.alarm_from.empty() || s.alarm_to.empty() || !gate::closed().empty())
    co_return;
  int64_t id = 0;
  std::string text;
  {
    // One that waited for a week is in the log only
    Query query(
        "SELECT id, what, at_ns FROM alarms WHERE sent = 0 AND at_ns > ? "
        "AND next_ns <= ? ORDER BY id LIMIT 1",
        now() - k_wait_ns, now());
    if (!query.next()) co_return;
    id = query.integer(0);
    text = query.text(1);
    const int64_t hours = (now() - query.integer(2)) / k_hour_ns;
    if (hours >= 24)
      text += " This alarm is " + std::to_string(hours) + " hours old.";
  }
  // Before the call: never twice, also when the answer gets lost
  database::run("UPDATE alarms SET sent = 1 WHERE id = ?", id);
  aws::Request request;
  request.service = "ses";
  request.method = "POST";
  request.path = "/v2/email/outbound-emails";
  request.headers["content-type"] = "application/json";
  request.body =
      "{\"FromEmailAddress\":" + json::quote(s.alarm_from) +
      ",\"Destination\":{\"ToAddresses\":[" + json::quote(s.alarm_to) +
      "]},\"Content\":{\"Simple\":{\"Subject\":{\"Data\":\"Alarm of the "
      "sending canister\"},\"Body\":{\"Text\":{\"Charset\":\"UTF-8\","
      "\"Data\":" +
      json::quote(text) + "}}}}}";
  const aws::Answer answer = co_await aws::call(std::move(request));
  const bool taken =
      answer.kind == aws::Answer::Kind::Answered && answer.status < 300;
  // Certainly not sent: again later, as what is wrong can be put right
  if (!taken && answer.kind != aws::Answer::Kind::Unclear)
    database::run("UPDATE alarms SET sent = 0, next_ns = ? WHERE id = ?",
                  now() + k_hour_ns, id);
  if (!taken)
    database::log("the mail for alarm " + std::to_string(id) +
                  " failed: HTTP " + std::to_string(answer.status) + " " +
                  answer.error);
}

IC_Async look() {
  const Settings s = settings::get();
  __uint128_t cycles = 0;
  ic0_canister_cycle_balance128(reinterpret_cast<uintptr_t>(&cycles));
  if (cycles < static_cast<__uint128_t>(s.low_cycles_t) * 1'000'000'000'000)
    raise("cycles", "The sending canister has less than " +
                        std::to_string(s.low_cycles_t) +
                        " trillion cycles left.");
  bool in_use = false;
  for (const keys::Info &key : keys::list()) {
    in_use = in_use || key.used;
    if (key.used &&
        now() - key.added_ns >= static_cast<int64_t>(s.key_days) * k_day_ns)
      raise("key", "The key to Amazon is " + std::to_string(s.key_days) +
                       " days old. Hand in a new one.");
  }
  const std::string closed = gate::closed();
  if (!closed.empty() && now() - get_number("gate.closed_ns") > k_patience_ns)
    raise("waiting", "Sending waited for more than 10 minutes: " + closed +
                         ". As this mail got out, it goes on.");
  // Also when no mail comes that would ask
  const bool due = closed.empty()
                       ? now() - get_number("account.asked_ns") >= k_hour_ns &&
                             now() - get_number("account.tried_ns") >= k_hour_ns
                       : gate::ask_due();
  if (in_use && due) {
    database::set_number("account.tried_ns", now());
    const std::string problem = co_await gate::ask("");
    // No answer to this question holds up no mail
    if (!problem.empty() && problem != gate::k_no_answer) {
      gate::close(problem);
      raise("account", "Sending stopped: " + problem +
                           ". As this mail got out, it goes on.");
    }
  }
  // Whoever heard of it first
  const std::string review = get_text("account.review");
  if (review == get_text("alarms.review")) co_return;
  database::set_text("alarms.review", review);
  if (!review.empty() && review != "HEALTHY")
    raise("review " + review, "Amazon's judgement of our account is now " +
                                  review +
                                  ". Look into the account at Amazon.");
}

} // namespace alarms
