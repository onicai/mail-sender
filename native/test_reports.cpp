// Amazon's reports: the examples of its documentation, cut to what is read

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "api.h"
#include "json.h"
#include "outcall.h"
#include "support.h"

using namespace native;

namespace {

const std::string MAIL_SERVER = "rkp4c-7iaaa-aaaaa-aaaca-cai";
const std::string FROM = "alarms@ours.example";
const int k_day = 86'400;

int g_clock = 0;
int g_outbox = 50'000;

struct Amazon {
  std::vector<std::string> queue;
  bool queue_answers = true;
  std::string message_id = "0100-a";
  int send_status = 200;
  std::string review = "HEALTHY";
  std::vector<std::string> alarms;
  int removed = 0;
  int read = 0;
};
Amazon g_amazon;

std::optional<IC_HttpOutcallResponse>
answer(const IC_HttpOutcallRequest &request) {
  const std::string body =
      request.body ? std::string(request.body->begin(), request.body->end())
                   : "";
  IC_HttpOutcallResponse out;
  out.status = 200;
  std::string text = "{}";
  if (request.url == "https://sqs.us-east-2.api.aws/") {
    if (!g_amazon.queue_answers) return std::nullopt;
    const bool receive = std::any_of(
        request.headers.begin(), request.headers.end(), [](const auto &h) {
          return h.name == "x-amz-target" &&
                 h.value == "AmazonSQS.ReceiveMessage";
        });
    if (receive) {
      ++g_amazon.read;
      std::string list;
      for (size_t i = 0; i < g_amazon.queue.size() && i < 10; ++i)
        list += (i > 0 ? "," : "") + std::string("{\"ReceiptHandle\":\"r") +
                std::to_string(i) +
                "\",\"Body\":" + json::quote(g_amazon.queue[i]) + "}";
      text = "{\"Messages\":[" + list + "]}";
    } else {
      const size_t n = std::min<size_t>(g_amazon.queue.size(), 10);
      g_amazon.removed += static_cast<int>(n);
      g_amazon.queue.erase(g_amazon.queue.begin(),
                           g_amazon.queue.begin() + static_cast<long>(n));
    }
  } else if (request.url.find("/v2/email/account") != std::string::npos) {
    text = R"({"SendingEnabled":true,"ProductionAccessEnabled":true,)"
           R"("EnforcementStatus":")" +
           g_amazon.review + R"(","SendQuota":{"Max24HourSend":100000}})";
  } else if (body.find(FROM) != std::string::npos) {
    g_amazon.alarms.push_back(body);
  } else {
    out.status = static_cast<__uint128_t>(g_amazon.send_status);
    text = R"({"MessageId":")" + g_amazon.message_id + "\"}";
  }
  out.body.assign(text.begin(), text.end());
  return out;
}

void later(const std::string &test, int seconds) {
  g_clock += seconds;
  CALL(test, dev_clock, "(" + std::to_string(g_clock) + ")");
}

struct Sent {
  std::string outbox_id;
  std::string id; // ours, in the tag
  std::string amazon_id;
  std::string reply;
};

Sent send(const std::string &test, int people = 1) {
  Sent out;
  out.outbox_id = std::to_string(++g_outbox);
  out.amazon_id = g_amazon.message_id = "0100-" + out.outbox_id;
  std::string to;
  for (int i = 0; i < people; ++i)
    to += "\"p" + std::to_string(i) + "@there.example\"; ";
  out.reply = CALL(test, relaySend,
                   "(record { outboxId = \"" + out.outbox_id +
                       "\"; fromUsername = \"alice\"; to = vec { " + to +
                       " }; cc = vec {}; bcc = vec {}; subject = \"s\"; "
                       "htmlBody = \"h\"; attachments = vec {}; domain = opt "
                       "\"reports.example\"; people = null })",
                   MAIL_SERVER);
  const std::string all = native::call(test, mails_list, "mails",
                                       "(record { before = null; limit = 1 })");
  const size_t at = all.find(" id = ") + 6;
  out.id = all.substr(at, all.find(" :", at) - at);
  out.id.erase(std::remove(out.id.begin(), out.id.end(), '_'), out.id.end());
  return out;
}

std::string event(const Sent &mail, const std::string &type,
                  const std::string &rest = "") {
  return R"({"eventType":")" + type + R"(","mail":{"messageId":")" +
         mail.amazon_id + R"(","tags":{"mail":[")" + mail.id +
         R"("],"deployment":[")" + MAIL_SERVER + R"("]}})" + rest + "}";
}

std::string bounce(const Sent &mail, const std::string &feedback,
                   const std::string &type = "Permanent",
                   const std::string &sub_type = "General",
                   const std::string &status = R"(,"status":"5.1.1")") {
  return event(
      mail, "Bounce",
      R"(,"bounce":{"feedbackId":")" + feedback + R"(","bounceType":")" + type +
          R"(","bounceSubType":")" + sub_type +
          R"(","bouncedRecipients":[{"emailAddress":"p0@there.example")" +
          status +
          R"(,"diagnosticCode":"smtp; 550 <p0@there.example> unknown"}]})");
}

std::string complaint(const Sent &mail, const std::string &feedback) {
  return event(mail, "Complaint",
               R"(,"complaint":{"feedbackId":")" + feedback +
                   R"(","complainedRecipients":[{"emailAddress":)"
                   R"("p0@there.example"}]})");
}

void work(const std::string &test) {
  later(test, 61);
  CALL(test, dev_work, "()");
}

// The mail server takes all reports but those at these positions
void server_takes(MockIC &mock_ic, const std::vector<uint64_t> &again = {}) {
  CandidArgs args;
  args.append(CandidTypeVecNat64{again});
  mock_ic.expect_call(MAIL_SERVER, "relay_report",
                      MockIC::MockResponse::reply(
                          CandidSerialize(args).get_B().as_hex_string()));
}

std::string told(MockIC &mock_ic) {
  const std::string hex =
      mock_ic.last_call_arg_hex(MAIL_SERVER, "relay_report");
  std::string out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2)
    out += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
  return out;
}

std::string now(const std::string &test) { return CALL(test, status, "()"); }

void test_the_ways_in(MockIC &mock_ic) {
  server_takes(mock_ic);
  {
    const std::string test = "a normal delivery is told to nobody";
    const Sent mail = send(test);
    expect(test, mail.reply, "variant { sent }");
    g_amazon.queue = {event(mail, "Send"), event(mail, "Delivery")};
    work(test);
    check(test, g_amazon.queue.empty(), "the queue is not empty");
    check(test, told(mock_ic).empty(), "the mail server heard of it");
    expect(test, now(test), "twice = 0");
  }
  for (const bool sns : {true, false}) {
    const std::string test =
        std::string("a bounce inside ") + (sns ? "SNS" : "EventBridge");
    const Sent mail = send(test);
    const std::string report = bounce(mail, sns ? "f1" : "f2");
    g_amazon.queue = {
        sns ? "{\"Type\":\"Notification\",\"Message\":" + json::quote(report) +
                  "}"
            : "{\"source\":\"aws.ses\",\"detail\":" + report + "}"};
    work(test);
    const std::string heard = told(mock_ic);
    expect(test, heard, mail.outbox_id);
    expect(test, heard, "bounced");
    expect(test, heard, "p0@there.example");
    expect(test, heard, "550 (address) unknown");
    expect(test, now(test), "reports_waiting = 0");
  }
  {
    const std::string test = "the same report twice is told once";
    const Sent mail = send(test);
    g_amazon.queue = {bounce(mail, "f3"), bounce(mail, "f3")};
    server_takes(mock_ic, {0});
    work(test);
    expect(test, now(test), "reports_waiting = 1");
    server_takes(mock_ic);
    later(test, 600);
    work(test);
    expect(test, now(test), "reports_waiting = 0");
  }
  {
    const std::string test = "a report has the time of the event";
    const Sent mail = send(test);
    std::string report = bounce(mail, "f5b");
    const std::string field = "\"bounceType\"";
    report.insert(report.find(field),
                  "\"timestamp\":\"2020-01-02T03:04:05.678Z\",");
    g_amazon.queue = {report};
    server_takes(mock_ic);
    work(test);
    // The nanoseconds, as Candid has a nat64: the lowest byte first
    std::string at;
    for (uint64_t ns = 1577934245678000000ULL, i = 0; i < 8; ++i, ns >>= 8)
      at += static_cast<char>(ns & 0xff);
    check(test, told(mock_ic).find(at) != std::string::npos, "another time");
    expect(test, now(test), "reports_waiting = 0");
  }
  {
    const std::string test = "an automatic reply is no bounce";
    g_amazon.queue = {bounce(send(test), "f4", "Transient", "General", "")};
    work(test);
    expect(test, now(test), "reports_waiting = 0");
  }
  {
    const std::string test = "messages that are no report of ours";
    Sent other = send(test);
    other.id = "999999";
    g_amazon.queue = {"no json",
                      "{}",
                      "[1]",
                      "{\"Message\":\"x\"}",
                      event(other, "Send"),
                      "{\"eventType\":\"Send\"}"};
    work(test);
    check(test, g_amazon.queue.empty(), "they stay in the queue");
  }
  {
    const std::string test = "Amazon refuses a mail that it took";
    const Sent mail = send(test);
    g_amazon.queue = {
        event(mail, "Reject", R"(,"reject":{"reason":"Bad content"})"),
        event(mail, "Send")};
    work(test);
    expect(test, told(mock_ic), "Bad content");
    expect_not(test, now(test), "contradiction");
    const std::string log = native::call(
        test, log_lines, "log", "(record { before = null; limit = 20 })");
    expect_not(test, log, "its answer said no");
  }
}

void test_doubt_and_twice(MockIC &mock_ic) {
  server_takes(mock_ic);
  {
    const std::string test = "a mail in doubt did leave";
    g_amazon.send_status = 500;
    const Sent mail = send(test);
    expect(test, mail.reply, "sending");
    g_amazon.send_status = 200;
    g_amazon.queue = {event(mail, "Send")};
    work(test);
    expect(test, told(mock_ic), "sent");
    CALL(test, test_key, "(\"" + KEY_ID + "\")");
  }
  {
    const std::string test = "a mail left, but its answer said later";
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    expect(test, mail.reply, "later");
    g_amazon.send_status = 200;
    g_amazon.queue = {event(mail, "Send")};
    work(test);
    const std::string report = told(mock_ic);
    expect(test, report, "sent");
    expect(test, report, "\"" + mail.outbox_id + "\"");
    check(test, !g_amazon.alarms.empty(), "no alarm");
    expect(test, g_amazon.alarms.back(), "refused");
    expect(test,
           CALL(test, relaySend,
                "(record { outboxId = \"" + mail.outbox_id +
                    "\"; fromUsername = \"alice\"; to = vec { "
                    "\"p0@there.example\" }; cc = vec {}; bcc = vec {}; "
                    "subject = \"s\"; htmlBody = \"h\"; attachments = vec {}; "
                    "domain = opt \"reports.example\"; people = null })",
                MAIL_SERVER),
           "variant { sent }");
  }
  {
    const std::string test = "a mail that went twice is counted";
    Sent mail = send(test);
    std::vector<std::string> both = {event(mail, "Send")};
    mail.amazon_id = "0100-other";
    both.push_back(event(mail, "Send"));
    both.push_back(event(mail, "Delivery"));
    g_amazon.queue = both;
    work(test);
    expect(test, now(test), "twice = 1");
    check(test, !g_amazon.alarms.empty(), "no alarm");
    expect(test, g_amazon.alarms.back(), "went out twice");
  }
  {
    const std::string test = "a mail without a report raises an alarm";
    send(test);
    later(test, 7200);
    work(test);
    expect(test, g_amazon.alarms.back(), "no report");
  }
}

void test_pausing(MockIC &mock_ic) {
  server_takes(mock_ic);
  const std::string who = "(opt principal \"" + MAIL_SERVER + "\")";
  const auto fresh = [&](const std::string &test) {
    later(test, 8 * k_day);
    CALL(test, dev_domain,
         "(principal \"" + MAIL_SERVER + "\", \"reports.example\", \"ready\")");
    CALL(test, allow_sending, who);
  };
  {
    const std::string test = "five hard bounces pause a customer";
    fresh(test);
    for (int i = 0; i < 4; ++i)
      g_amazon.queue.push_back(bounce(send(test), "g" + std::to_string(i)));
    // Amazon knew this one, and a full mailbox: neither counts
    g_amazon.queue.push_back(
        bounce(send(test), "g8", "Permanent", "OnAccountSuppressionList"));
    g_amazon.queue.push_back(bounce(send(test), "g9", "Transient",
                                    "MailboxFull", R"(,"status":"4.2.2")"));
    work(test);
    expect(test, send(test).reply, "variant { sent }");
    g_amazon.queue = {bounce(send(test), "g5")};
    work(test);
    const std::string reply = send(test).reply;
    expect(test, reply, "later");
    expect(test, reply, "too many of its mails came back");
    expect(test, g_amazon.alarms.back(), MAIL_SERVER);
  }
  {
    const std::string test = "once allowed again, the old ones don't count";
    later(test, 1);
    CALL(test, allow_sending, who);
    later(test, 1);
    g_amazon.queue = {bounce(send(test), "g6")};
    work(test);
    expect(test, send(test).reply, "variant { sent }");
  }
  {
    const std::string test = "a few bounces in much mail pause nobody";
    fresh(test);
    for (int i = 0; i < 4; ++i)
      send(test, 50);
    for (int i = 0; i < 6; ++i)
      g_amazon.queue.push_back(bounce(send(test), "h" + std::to_string(i)));
    work(test);
    expect(test, send(test).reply, "variant { sent }");
  }
  {
    const std::string test = "two complaints pause a customer";
    fresh(test);
    g_amazon.queue = {complaint(send(test), "c1")};
    work(test);
    expect(test, told(mock_ic), "complained");
    g_amazon.queue = {complaint(send(test), "c2")};
    work(test);
    expect(test, send(test).reply, "marked its mail as spam");
    fresh(test);
  }
}

void test_bringing(MockIC &mock_ic) {
  const auto waiting = [](const std::string &test, const std::string &n) {
    expect(test, now(test), "reports_waiting = " + n + " :");
  };
  const std::string test = "a mail server that takes no reports";
  mock_ic.expect_call(MAIL_SERVER, "relay_report",
                      MockIC::MockResponse::reject(5, "busy: an upgrade"));
  g_amazon.queue = {bounce(send(test), "k1")};
  work(test);
  waiting(test, "1");
  const Sent quiet = send(test);
  CALL(test, dev_work, "()");
  check(test, told(mock_ic).empty(), "tried again too early");
  later(test, 8 * k_day);
  CALL(test, dev_work, "()");
  waiting(test, "0");
}

void test_queue_and_account() {
  {
    const std::string test = "without mail the queue is read every 10 minutes";
    later(test, 2 * k_day);
    CALL(test, dev_work, "()");
    const int read = g_amazon.read;
    work(test);
    check(test, g_amazon.read == read, "read too early");
    later(test, 600);
    work(test);
    check(test, g_amazon.read == read + 1, "not read");
  }
  {
    const std::string test = "Amazon reviews the account";
    g_amazon.review = "PROBATION";
    later(test, 3700);
    work(test);
    const std::string all = native::call(
        test, log_lines, "log", "(record { before = null; limit = 20 })");
    expect(test, all, "PROBATION");
    g_amazon.review = "HEALTHY";
  }
  {
    const std::string test = "the key is due";
    later(test, 90 * k_day);
    work(test);
    work(test);
    work(test);
    expect(test, now(test), "due = true");
    check(test,
          std::any_of(g_amazon.alarms.begin(), g_amazon.alarms.end(),
                      [](const std::string &alarm) {
                        return alarm.find("Hand in a new one") !=
                               std::string::npos;
                      }),
          "no alarm");
  }
}

} // namespace

void test_reports(MockIC &mock_ic) {
  outcall::set_answerer(answer);
  const std::string test = "a customer with reports";
  later(test, 1000 * k_day);
  CALL(test, set_customer,
       "(principal \"" + MAIL_SERVER +
           "\", record { trusted = true; per_day = 100_000 })");
  CALL(test, dev_domain,
       "(principal \"" + MAIL_SERVER + "\", \"reports.example\", \"ready\")");
  std::string s = CALL(test, get_settings, "()");
  for (const auto &[name, value] :
       std::vector<std::pair<std::string, std::string>>{
           {"queue", "reports"},
           {"alarm_from", FROM},
           {"alarm_to", "us@elsewhere.example"}}) {
    const std::string empty = name + " = \"\"";
    s.replace(s.find(empty), empty.size(), name + " = \"" + value + "\"");
  }
  CALL(test, set_settings, s);
  CALL(test, test_key, "(\"" + KEY_ID + "\")");
  test_the_ways_in(mock_ic);
  test_doubt_and_twice(mock_ic);
  test_pausing(mock_ic);
  test_bringing(mock_ic);
  test_queue_and_account();
  outcall::set_answerer(nullptr);
}
