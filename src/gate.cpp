#include "gate.h"

#include <algorithm>

#include "aws.h"
#include "database.h"
#include "json.h"
#include "keys.h"
#include "settings.h"

using database::get_number;
using database::get_text;
using database::k_second_ns;
using database::now;
using database::set_number;
using database::set_text;

namespace gate {

const char *const k_no_answer = "Amazon gives no clear answer";

namespace {
const int64_t k_first_wait_ns = 60 * k_second_ns;
const int64_t k_longest_wait_ns = 3600 * k_second_ns;

// Each time that something was wrong, also when it is closed already
int g_closings = 0;

void wait_longer() {
  const int64_t wait = std::clamp(2 * get_number("gate.wait_ns"),
                                  k_first_wait_ns, k_longest_wait_ns);
  set_number("gate.wait_ns", wait);
  set_number("gate.ask_ns", now() + wait);
}
} // namespace

void stop(const std::string &why) { set_text("gate.stopped", why); }
std::string stopped() { return get_text("gate.stopped"); }

void close(const std::string &why) {
  ++g_closings;
  if (!closed().empty()) return;
  set_text("gate.closed", why);
  set_number("gate.closed_ns", now());
  set_number("gate.wait_ns", 0);
  wait_longer();
  database::log("sending waits: " + why);
}

std::string closed() { return get_text("gate.closed"); }

void open() {
  if (closed().empty()) return;
  set_text("gate.closed", "");
  database::log("sending goes on");
}

bool ask_due() {
  return !closed().empty() && now() >= get_number("gate.ask_ns");
}

IC_Task<std::string> ask(std::string key_id) {
  // Before the call, so that nobody else asks meanwhile
  if (key_id.empty()) wait_longer();
  aws::Request request;
  request.service = "ses";
  request.path = "/v2/email/account";
  request.key_id = key_id;
  // The answer has the whole text of our request for production access
  request.max_response_bytes = 32'768;
  const std::string region = settings::get().region;
  const std::string signer = key_id.empty() ? keys::in_use() : key_id;
  const std::optional<int64_t> serial = keys::serial(signer);
  const int closings = g_closings;
  const aws::Answer answer = co_await aws::call(std::move(request));
  // About the wrong region, as the settings changed meanwhile
  if (settings::get().region != region) co_return k_no_answer;

  if (answer.kind == aws::Answer::Kind::NotMade)
    co_return "there is no key, or too few cycles for a call";
  if (answer.kind == aws::Answer::Kind::Unclear) co_return k_no_answer;
  // About a key that is gone, or that another one replaced: it can be another
  // account's
  if (keys::serial(signer) != serial || (key_id.empty() && !keys::used(signer)))
    co_return k_no_answer;
  // Too many questions: that says nothing about the account
  if (answer.status == 429 || answer.error == "ThrottlingException" ||
      answer.error == "TooManyRequestsException" ||
      answer.error == "LimitExceededException")
    co_return k_no_answer;
  if (answer.status != 200)
    co_return "Amazon refuses our key: HTTP " + std::to_string(answer.status) +
        " " + answer.error;
  const json::Value body = json::parse(answer.body).value_or(json::Value{});
  if (body["SendingEnabled"].kind != json::Value::Kind::Bool)
    co_return k_no_answer;
  const std::string review = body["EnforcementStatus"].text;
  const std::string why = !body["SendingEnabled"].yes || review == "SHUTDOWN"
                              ? "Amazon has stopped our account"
                              : "";
  // A key that is only tried, and will not be used, changes nothing
  if (!why.empty() && !keys::used(signer)) co_return why;
  const double quota = body["SendQuota"]["Max24HourSend"].number;
  set_number("account.quota",
             static_cast<int64_t>(std::clamp(quota, 0.0, 1e12)));
  set_number("account.sandbox", body["ProductionAccessEnabled"].yes ? 0 : 1);
  set_text("account.review",
           review == "HEALTHY" || review == "PROBATION" || review == "SHUTDOWN"
               ? review
               : "");
  set_number("account.asked_ns", now());
  if (!why.empty()) {
    close(why);
    co_return why;
  }
  if (key_id.empty()) {
    // Something went wrong after the question: it needs one of its own
    if (g_closings != closings) co_return k_no_answer;
    open();
  }
  co_return "";
}

} // namespace gate
