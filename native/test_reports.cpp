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
const std::string k_account =
    R"({"SendingEnabled":true,"ProductionAccessEnabled":true,)"
    R"("EnforcementStatus":"HEALTHY","SendQuota":{"Max24HourSend":100000}})";

int g_clock = 0;
int g_outbox = 50'000;

struct Amazon {
  std::vector<std::string> queue;
  bool queue_answers = true;
  bool queue_deletes = true;
  std::string message_id = "0100-a";
  int send_status = 200;
  int alarm_status = 200;
  int account_status = 200;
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
    } else if (!g_amazon.queue_deletes) {
      text = R"({"Successful":[],"Failed":[{"Id":"0"}]})";
    } else {
      const size_t n = std::min<size_t>(g_amazon.queue.size(), 10);
      g_amazon.removed += static_cast<int>(n);
      g_amazon.queue.erase(g_amazon.queue.begin(),
                           g_amazon.queue.begin() + static_cast<long>(n));
    }
  } else if (request.url.find("/v2/email/account") != std::string::npos) {
    out.status = static_cast<__uint128_t>(g_amazon.account_status);
    text = R"({"SendingEnabled":true,"ProductionAccessEnabled":true,)"
           R"("EnforcementStatus":")" +
           g_amazon.review + R"(","SendQuota":{"Max24HourSend":100000}})";
  } else if (body.find(FROM) != std::string::npos) {
    out.status = static_cast<__uint128_t>(g_amazon.alarm_status);
    g_amazon.alarms.push_back(body);
  } else {
    out.status = static_cast<__uint128_t>(g_amazon.send_status);
    text = R"({"MessageId":")" + g_amazon.message_id + "\"}";
  }
  out.body.assign(text.begin(), text.end());
  return out;
}

bool alarmed(const std::string &text) {
  return std::any_of(
      g_amazon.alarms.begin(), g_amazon.alarms.end(),
      [&](const auto &one) { return one.find(text) != std::string::npos; });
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

std::string mail_of(const std::string &outbox_id, int people = 1) {
  std::string to;
  for (int i = 0; i < people; ++i)
    to += "\"p" + std::to_string(i) + "@there.example\"; ";
  return "(record { outboxId = \"" + outbox_id +
         "\"; fromUsername = \"alice\"; to = vec { " + to +
         " }; cc = vec {}; bcc = vec {}; subject = \"s\"; htmlBody = \"h\"; "
         "attachments = vec {}; domain = opt \"reports.example\"; people = "
         "null })";
}

Sent send(const std::string &test, int people = 1) {
  Sent out;
  out.outbox_id = std::to_string(++g_outbox);
  out.amazon_id = g_amazon.message_id = "0100-" + out.outbox_id;
  out.reply =
      CALL(test, relaySend, mail_of(out.outbox_id, people), MAIL_SERVER);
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

std::string complaint(const Sent &mail, const std::string &feedback,
                      const std::string &more = "") {
  return event(mail, "Complaint",
               R"(,"complaint":{"feedbackId":")" + feedback + "\"" + more +
                   R"(,"complainedRecipients":[{"emailAddress":)"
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
    const std::string test =
        "a full mailbox is a bounce, also without a status";
    const Sent mail = send(test);
    g_amazon.queue = {bounce(mail, "f4b", "Transient", "MailboxFull", "")};
    server_takes(mock_ic);
    work(test);
    expect(test, told(mock_ic), mail.outbox_id);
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
    // In Candid its length stands before it: nothing hangs on to it
    expect(test, report, "\x05" + mail.outbox_id);
    work(test);
    check(test, alarmed("refused"), "no alarm");
    expect(test, CALL(test, relaySend, mail_of(mail.outbox_id), MAIL_SERVER),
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
    work(test);
    check(test, alarmed("went out twice"), "no alarm");
  }
  {
    const std::string test =
        "it left, the answer said later, and it came again";
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    g_amazon.send_status = 200;
    g_amazon.message_id = "0100-again";
    expect(test, CALL(test, relaySend, mail_of(mail.outbox_id), MAIL_SERVER),
           "variant { sent }");
    g_amazon.queue = {event(mail, "Send")};
    work(test);
    expect(test, told(mock_ic), mail.outbox_id);
    expect(test, now(test), "twice = 2");
    g_amazon.queue = {event(mail, "Delivery")};
    work(test);
    check(test, told(mock_ic).empty(), "it was told again");
  }
  int went = 2;
  for (const std::string second : {"is not sent", "is sent", "is in doubt"}) {
    const std::string test =
        "a report on the first try while the second is open, which " + second;
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    g_amazon.send_status = 200;
    // The answer to the second try comes only with drain()
    outcall::set_answerer(nullptr);
    if (second == "is sent") amazon_says(200, R"({"MessageId":"0100-second"})");
    else if (second == "is not sent")
      amazon_says(429, "{}", "TooManyRequestsException");
    else amazon_says(500, "{}", "InternalFailure");
    mock_ic.set_auto_drain(false);
    const auto call = mock_ic.start_call(
        test, relaySend, encoded(test, "relaySend", mail_of(mail.outbox_id)),
        MAIL_SERVER);
    outcall::set_answerer(answer);
    g_amazon.queue = {event(mail, "Send")};
    work(test);
    expect(test, now(test), "twice = " + std::to_string(went));
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
    expect(test, decoded(test, "relaySend", mock_ic.reply_hex(call)),
           "{ sent }");
    if (second == "is sent") ++went;
    expect(test, now(test), "twice = " + std::to_string(went));
    // It stays sent
    g_amazon.message_id = "0100-third";
    expect(test, CALL(test, relaySend, mail_of(mail.outbox_id), MAIL_SERVER),
           "variant { sent }");
    expect(test, now(test), "twice = " + std::to_string(went));
  }
  CALL("the gate opens", test_key, "(\"" + KEY_ID + "\")");
  {
    const std::string test = "two tries left, though both answers said later";
    g_amazon.send_status = 429;
    const Sent one = send(test);
    CALL(test, relaySend, mail_of(one.outbox_id), MAIL_SERVER);
    g_amazon.send_status = 200;
    Sent two = one;
    two.id = std::to_string(std::stoll(one.id) + 1);
    two.amazon_id = "0100-two";
    g_amazon.queue = {event(one, "Send"), event(two, "Send")};
    work(test);
    expect(test, now(test), "twice = " + std::to_string(++went));
  }
  {
    const std::string test = "the first try left, a report refuses the second";
    g_amazon.send_status = 429;
    const Sent one = send(test);
    CALL(test, relaySend, mail_of(one.outbox_id), MAIL_SERVER);
    g_amazon.send_status = 200;
    Sent two = one;
    two.id = std::to_string(std::stoll(one.id) + 1);
    g_amazon.queue = {
        event(one, "Send"),
        event(two, "Reject", R"(,"reject":{"reason":"Bad content"})")};
    server_takes(mock_ic);
    work(test);
    check(test, told(mock_ic).find("rejected") == std::string::npos,
          "the mail server hears of a refusal");
    expect(test, CALL(test, relaySend, mail_of(one.outbox_id), MAIL_SERVER),
           "{ sent }");
  }
  {
    const std::string test = "a report on the first try while the second waits";
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    g_amazon.send_status = 500;
    send(test); // so that the next one waits for the question
    g_amazon.send_status = 200;
    later(test, 61);
    outcall::set_answerer(nullptr);
    amazon_says(200, k_account);
    mock_ic.set_auto_drain(false);
    const auto call = mock_ic.start_call(
        test, relaySend, encoded(test, "relaySend", mail_of(mail.outbox_id)),
        MAIL_SERVER);
    outcall::set_answerer(answer);
    check(test, mock_ic.pending_calls() == 1, "it does not wait");
    g_amazon.queue = {event(mail, "Send")};
    CALL(test, dev_work, "()");
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
    expect(test, decoded(test, "relaySend", mock_ic.reply_hex(call)),
           "{ sent }");
    expect(test, now(test), "waiting = \"\"");
    expect(test, now(test), "twice = " + std::to_string(went));
  }
  {
    const std::string test = "Amazon took it, said later, and then refused it";
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    g_amazon.send_status = 200;
    g_amazon.queue = {
        event(mail, "Send"),
        event(mail, "Reject", R"(,"reject":{"reason":"Bad content"})")};
    work(test);
    expect(test, CALL(test, relaySend, mail_of(mail.outbox_id), MAIL_SERVER),
           "Bad content");
  }
  for (const bool leaves : {false, true}) {
    const std::string test =
        std::string("Amazon refuses the first try, the second is ") +
        (leaves ? "sent" : "in doubt");
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    outcall::set_answerer(nullptr);
    if (leaves) amazon_says(200, R"({"MessageId":"0100-second"})");
    else amazon_says(500, "{}", "InternalFailure");
    mock_ic.set_auto_drain(false);
    const auto call = mock_ic.start_call(
        test, relaySend, encoded(test, "relaySend", mail_of(mail.outbox_id)),
        MAIL_SERVER);
    outcall::set_answerer(answer);
    g_amazon.send_status = 200;
    g_amazon.queue = {
        event(mail, "Reject", R"(,"reject":{"reason":"Bad content"})")};
    CALL(test, dev_work, "()");
    expect(test, now(test), "reports_waiting = 0"); // it can still leave
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
    expect(test, decoded(test, "relaySend", mock_ic.reply_hex(call)),
           leaves ? "{ sent }" : "sending");
    CALL(test, test_key, "(\"" + KEY_ID + "\")");
  }
  {
    const std::string test = "the first try left, Amazon refuses the second";
    g_amazon.send_status = 429;
    const Sent mail = send(test);
    outcall::set_answerer(nullptr);
    amazon_says(400, "{}", "MessageRejected");
    mock_ic.set_auto_drain(false);
    const auto call = mock_ic.start_call(
        test, relaySend, encoded(test, "relaySend", mail_of(mail.outbox_id)),
        MAIL_SERVER);
    outcall::set_answerer(answer);
    g_amazon.send_status = 200;
    g_amazon.queue = {event(mail, "Send")};
    CALL(test, dev_work, "()");
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
    expect(test, decoded(test, "relaySend", mock_ic.reply_hex(call)),
           "{ sent }");
    expect(test, now(test), "twice = " + std::to_string(went));
  }
  {
    const std::string test = "a mail without a report raises an alarm";
    send(test);
    later(test, 7200);
    work(test);
    work(test);
    check(test, alarmed("no report"), "no alarm");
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
  std::vector<Sent> old;
  {
    const std::string test = "five hard bounces pause a customer";
    fresh(test);
    for (int i = 0; i < 6; ++i)
      old.push_back(send(test));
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
    for (int i = 0; i < 3; ++i)
      work(test);
    check(test, alarmed(MAIL_SERVER + " is paused"), "no alarm");
  }
  {
    const std::string test = "once allowed again, the old ones don't count";
    later(test, 1);
    CALL(test, allow_sending, who);
    later(test, 1);
    g_amazon.queue = {bounce(send(test), "g6")};
    // Mail from before, whose bounces come late
    for (const Sent &mail : old)
      g_amazon.queue.push_back(bounce(mail, "late"));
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
    g_amazon.queue = {
        complaint(send(test), "c3", R"(,"complaintFeedbackType":"not-spam")"),
        complaint(send(test), "c4",
                  R"(,"complaintSubType":"OnAccountSuppressionList")")};
    work(test);
    expect(test, send(test).reply, "variant { sent }");
    g_amazon.queue = {complaint(send(test), "c2")};
    work(test);
    expect(test, send(test).reply, "marked its mail as spam");
  }
  {
    const std::string test = "a second pause on the same day is an alarm too";
    for (int i = 0; i < 6; ++i)
      work(test);
    check(test, alarmed("2 complaints"), "no first alarm");
    g_amazon.alarms.clear();
    CALL(test, allow_sending, who);
    later(test, 1);
    g_amazon.queue = {complaint(send(test), "c5"), complaint(send(test), "c6")};
    for (int i = 0; i < 6; ++i)
      work(test);
    check(test, alarmed("2 complaints"), "no second alarm");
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

void test_queue_and_account(MockIC &mock_ic) {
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
    later(test, k_day);
    work(test);
  }
  {
    const std::string test = "a controller hears of a review first";
    for (int i = 0; i < 4; ++i)
      work(test); // sends what still waits
    g_amazon.alarms.clear();
    g_amazon.review = "PROBATION";
    CALL(test, test_key, "(\"" + KEY_ID + "\")");
    work(test);
    work(test);
    check(test, alarmed("PROBATION"), "no alarm");
    g_amazon.review = "HEALTHY";
  }
  {
    const std::string test = "too many questions close nothing";
    g_amazon.account_status = 429;
    later(test, 3700);
    work(test);
    expect(test, now(test), "waiting = \"\"");
    g_amazon.account_status = 200;
  }
  CALL("a ready domain", dev_domain,
       "(principal \"" + MAIL_SERVER + "\", \"reports.example\", \"ready\")");
  {
    const std::string test = "after trouble it asks, also without new mail";
    g_amazon.send_status = 500;
    expect(test, send(test).reply, "sending");
    g_amazon.send_status = 200;
    expect_not(test, now(test), "waiting = \"\"");
    work(test);
    expect(test, now(test), "waiting = \"\"");
  }
  {
    const std::string test = "an answer from before the trouble opens nothing";
    later(test, 3700);
    // One answer for all, and only with drain(): it says that the account is
    // well, and as an answer to a mail it makes no sense
    outcall::set_answerer(nullptr);
    amazon_says(200, k_account);
    const std::string args =
        encoded(test, "relaySend", mail_of(std::to_string(++g_outbox)));
    mock_ic.set_auto_drain(false);
    mock_ic.start_call(test, relaySend, args, MAIL_SERVER);
    CALL(test, dev_work, "()"); // the hourly question
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
    outcall::set_answerer(answer);
    expect(test, now(test), "waiting = \"no clear answer to mail");
    work(test);
    expect(test, now(test), "waiting = \"\"");
  }
  {
    const std::string test = "a queue that can't be read raises an alarm";
    g_amazon.queue_answers = false;
    work(test);
    later(test, 3700);
    for (int i = 0; i < 4; ++i)
      work(test);
    check(test, alarmed("reports can't be read"), "no alarm");
    g_amazon.queue_answers = true;
  }
  {
    const std::string test = "messages that can't be deleted raise an alarm";
    g_amazon.queue_deletes = false;
    g_amazon.queue = {"{}"};
    work(test);
    g_amazon.queue.clear(); // Amazon hides it for a while
    work(test);
    g_amazon.queue = {"{}"};
    later(test, 3700);
    for (int i = 0; i < 6; ++i)
      work(test);
    check(test, alarmed("reports can't be deleted"), "no alarm");
    g_amazon.queue_deletes = true;
    work(test);
    check(test, g_amazon.queue.empty(), "it is still there");
  }
  {
    const std::string test = "an alarm that Amazon refuses is sent later";
    later(test, 2 * k_day);
    g_amazon.alarms.clear();
    g_amazon.alarm_status = 400;
    for (int i = 0; i < 4; ++i)
      work(test);
    check(test, !g_amazon.alarms.empty(), "no alarm to test with");
    const std::string refused =
        g_amazon.alarms.empty() ? "?" : g_amazon.alarms.front();
    g_amazon.alarms.clear();
    g_amazon.alarm_status = 200;
    later(test, 3700);
    for (int i = 0; i < 4; ++i)
      work(test);
    check(test, alarmed(refused), "it is lost");
  }
  {
    const std::string test = "an alarm is sent after four days of trouble too";
    later(test, 2 * k_day);
    g_amazon.alarm_status = 400;
    g_amazon.review = "PROBATION";
    later(test, 3700);
    work(test);
    work(test);
    g_amazon.review = "HEALTHY";
    for (int i = 0; i < 4; ++i) {
      later(test, k_day);
      work(test);
    }
    g_amazon.alarms.clear();
    g_amazon.alarm_status = 200;
    later(test, 3700); // it was refused a moment ago
    for (int i = 0; i < 10; ++i)
      work(test);
    check(test, alarmed("PROBATION"), "it is lost");
    check(test, alarmed("hours old"), "it does not say how old it is");
    const auto same = std::count_if(
        g_amazon.alarms.begin(), g_amazon.alarms.end(), [](const auto &one) {
          return one.find("trillion cycles") != std::string::npos;
        });
    check(test, same == 1 || same == 2, "one alarm came for each day");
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
  // Past the time in a report below; the mock's clock starts near 1970
  later(test, 20'600 * k_day);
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
  test_queue_and_account(mock_ic);
  outcall::set_answerer(nullptr);
}
