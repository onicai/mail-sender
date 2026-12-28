// relaySend: each answer that Amazon can give, the limits and the stops

#include <functional>
#include <vector>

#include "api.h"
#include "support.h"

using namespace native;

namespace {

const char *const k_account =
    R"({"SendingEnabled":true,"ProductionAccessEnabled":true,)"
    R"("EnforcementStatus":"HEALTHY","SendQuota":{"Max24HourSend":100000}})";
const std::string k_who = "principal \"" + CUSTOMER + "\"";

struct Mail {
  std::string id = "1";
  std::string from = "alice";
  std::string to = "\"bob.secret@there.example\"";
  std::string bcc;
  std::string subject = "a private subject";
  std::string html = "<p>private words</p>";
  std::string attachments;
  std::string domain = "opt \"mail.example\"";
  std::string people = "null";

  std::string args() const {
    return "(record { outboxId = \"" + id + "\"; fromUsername = \"" + from +
           "\"; to = vec { " + to + " }; cc = vec {}; bcc = vec { " + bcc +
           " }; subject = \"" + subject + "\"; htmlBody = \"" + html +
           "\"; attachments = vec { " + attachments + " }; domain = " + domain +
           "; people = " + people + " })";
  }
};

int g_next = 100;

Mail numbered() {
  Mail mail;
  mail.id = std::to_string(++g_next);
  return mail;
}

std::string send(const std::string &test, const Mail &mail,
                 const std::string &caller = CUSTOMER) {
  return CALL(test, relaySend, mail.args(), caller);
}

std::string recipients(int count) {
  std::string out;
  for (int i = 0; i < count; ++i)
    out += "\"r" + std::to_string(i) + "@there.example\"; ";
  return out;
}

void sent_ok() { amazon_says(200, R"({"MessageId":"0100abc-1"})"); }

// Lets the gate ask Amazon again, and open
void open_gate(const std::string &test) {
  amazon_says(200, k_account);
  CALL(test, test_key, "(\"" + KEY_ID + "\")");
  expect(test, CALL(test, status, "()"), "waiting = \"\"");
}

std::string lines(const std::string &test) {
  return native::call(test, log_lines, "log",
                      "(record { before = null; limit = 100 })");
}

void test_refused_at_once() {
  struct Refused {
    const char *why;
    Mail mail;
  };
  std::vector<Refused> all;
  const auto refused = [&](const char *why) -> Mail & {
    all.push_back({why, numbered()});
    return all.back().mail;
  };
  refused("needs an update").domain = "null";
  refused("number of the mail").id = "a/b";
  refused("s address is not valid").domain = "opt \"Mail.example\"";
  refused("s address is not valid").from = "a@b.example";
  refused("no recipient").to = "";
  refused("more than 50").to = recipients(51);
  Mail &second = refused("recipient 2 is not valid");
  second.bcc = "\"a@b.example\\r\\nBcc: c@d.example\"";
  refused("line break").subject = "a\\r\\nBcc: c@d.example";
  refused("too long").subject = std::string(2001, 's');
  refused("name of an attachment").attachments =
      "record { filename = \"\"; base64 = \"YQ==\" }";
  refused("is empty").attachments =
      "record { filename = \"a\"; base64 = \"\" }";
  // Could end the JSON text that it is copied into
  refused("is damaged").attachments =
      "record { filename = \"a\"; base64 = \"YQ\\\"}\" }";
  refused("too large").html = std::string(1'990'000, 'x');
  sent_ok();
  for (const Refused &r : all) {
    const std::string test = std::string("refused at once: ") + r.why;
    const std::string reply = send(test, r.mail);
    expect(test, reply, "rejected");
    expect(test, reply, r.why);
    check(test, !asked_amazon(), "it went to Amazon");
  }
  const std::string test = "a stranger is refused";
  expect(test, send(test, numbered(), STRANGER), "rejected");
  check(test, !asked_amazon(), "it went to Amazon");
}

void test_answers() {
  {
    const std::string test = "a mail that Amazon takes is sent, once";
    sent_ok();
    Mail mail = numbered();
    mail.bcc = "\"hidden@there.example\"";
    mail.attachments = "record { filename = \"a \\\"b\\\".pdf\"; base64 = "
                       "\"YWJj\" }";
    expect(test, send(test, mail), "variant { sent }");
    const std::string request = last_request();
    expect(test, request,
           "https://email.us-east-2.api.aws/v2/email/outbound-emails");
    expect(test, request, R"("FromEmailAddress":"alice@mail.example")");
    expect(test, request, R"("ToAddresses":["bob.secret@there.example"])");
    expect(test, request, R"("BccAddresses":["hidden@there.example"])");
    expect(test, request, R"("FileName":"a \"b\".pdf")");
    expect(test, request, R"("RawContent":"YWJj")");
    expect(test, request, R"({"Name":"deployment","Value":")" + CUSTOMER);
    expect_not(test, request, SECRET);
    expect(test, send(test, mail), "variant { sent }");
    check(test, !asked_amazon(), "a second send");
  }
  {
    const std::string test = "a mail that Amazon refuses is rejected for good";
    amazon_says(400, R"({"message":"Unsupported file type for bob@b.example"})",
                "BadRequestException");
    const Mail mail = numbered();
    const std::string reply = send(test, mail);
    expect(test, reply, "Unsupported file type for (address)");
    sent_ok();
    expect(test, send(test, mail), "rejected");
    check(test, !asked_amazon(), "a second send");
  }
  for (const char *error : {"TooManyRequestsException",
                            "LimitExceededException", "ThrottlingException"}) {
    const std::string test = std::string("later, and then sent: ") + error;
    amazon_says(std::string(error) == "TooManyRequestsException" ? 429 : 400,
                "{}", error);
    const Mail mail = numbered();
    expect(test, send(test, mail), "too busy");
    sent_ok();
    expect(test, send(test, mail), "variant { sent }");
  }
  for (const auto &[code, error] : std::vector<std::pair<int, std::string>>{
           {403, "SignatureDoesNotMatch"},
           {403, "UnrecognizedClientException"},
           {400, "SendingPausedException"},
           {400, "AccountSuspendedException"}}) {
    const std::string test = "our own fault makes all mail wait: " + error;
    amazon_says(code, "{}", error);
    const Mail mail = numbered();
    expect(test, send(test, mail), "later");
    expect(test, CALL(test, status, "()"), "waiting = \"HTTP");
    sent_ok();
    expect(test, send(test, mail), "later");
    check(test, !asked_amazon(), "it went to Amazon");
    open_gate(test);
    sent_ok();
    expect(test, send(test, mail), "variant { sent }");
  }
  for (const auto &[code, error] :
       std::vector<std::pair<int, std::string>>{{403, "AccessDeniedException"},
                                                {404, "NotFoundException"},
                                                {418, ""}}) {
    const std::string test =
        "a strange answer holds up only its mail: " + error;
    amazon_says(code, "{}", error);
    const Mail mail = numbered();
    expect(test, send(test, mail), "later");
    expect(test, CALL(test, status, "()"),
           "trouble = \"HTTP " + std::to_string(code));
    sent_ok();
    expect(test, send(test, numbered()), "variant { sent }");
    expect(test, CALL(test, status, "()"), "trouble = \"\"");
    expect(test, send(test, mail), "variant { sent }");
  }
  {
    const std::string test =
        "a mail of the size that a mail server lets through";
    sent_ok();
    Mail mail = numbered();
    // Each line break is two bytes there, and here
    std::string lines;
    for (int i = 0; i < 970'000; ++i)
      lines += "\\n";
    mail.html = lines;
    expect(test, send(test, mail), "variant { sent }");
  }
}

void test_doubt() {
  const auto doubtful = [](const std::string &test) {
    const Mail mail = numbered();
    expect(test, send(test, mail), "sending");
    sent_ok();
    expect(test, send(test, mail), "sending");
    check(test, !asked_amazon(), "a second send");
    const Mail other = numbered();
    expect(test, send(test, other), "later");
    check(test, !asked_amazon(), "the gate is open");
    CALL(test, dev_clock, "(3_540)");
    expect(test, send(test, mail), "sending");
    CALL(test, dev_clock, "(3_660)");
    expect(test, send(test, mail), "unknown");
    CALL(test, dev_clock, "(0)");
    open_gate(test);
    sent_ok();
    expect(test, send(test, mail), "sending");
    check(test, !asked_amazon(), "a second send");
    expect(test, send(test, other), "variant { sent }");
  };
  amazon_is_silent();
  doubtful("no answer leaves the mail in doubt");
  amazon_says(500, "{}", "InternalFailure");
  doubtful("an error at Amazon leaves the mail in doubt");
  amazon_says(200, "<html>");
  doubtful("an answer that makes no sense leaves the mail in doubt");
  {
    const std::string test = "the gate asks Amazon by itself after a minute";
    amazon_is_silent();
    send(test, numbered());
    CALL(test, dev_clock, "(61)");
    const Mail mail = numbered();
    // Still silent: the question sends nothing, so the mail can wait
    expect(test, send(test, mail), "later");
    expect(test, last_request(), "/v2/email/account");
    CALL(test, dev_clock, "(120)");
    expect(test, send(test, mail), "later");
    check(test, !asked_amazon(), "it asked again too early");
    open_gate(test);
    CALL(test, dev_clock, "(0)");
  }
}

// The mail server waits a minute for the first answer
void test_slow_question(MockIC &mock_ic) {
  const std::string test = "after a slow answer about the account a mail waits";
  amazon_is_silent();
  send(test, numbered());
  CALL(test, dev_clock, "(61)");
  amazon_says(200, k_account);
  const Mail mail = numbered();
  const std::string args = encoded(test, "relaySend", mail.args());
  mock_ic.set_auto_drain(false);
  const auto call = mock_ic.start_call(test, relaySend, args, CUSTOMER);
  CALL(test, dev_clock, "(90)");
  mock_ic.drain();
  mock_ic.set_auto_drain(true);
  expect(test, decoded(test, "relaySend", mock_ic.reply_hex(call)), "later");
  expect(test, last_request(), "/v2/email/account"); // nothing was sent
  sent_ok();
  expect(test, send(test, mail), "variant { sent }");
  CALL(test, dev_clock, "(0)");
}

void test_answer_about_an_old_key(MockIC &mock_ic) {
  const std::string test = "an answer about a key that is gone changes nothing";
  amazon_is_silent();
  send(test, numbered());
  CALL(test, dev_clock, "(61)");
  amazon_says(200, R"({"SendingEnabled":true,)"
                   R"("SendQuota":{"Max24HourSend":10}})");
  const std::string args = encoded(test, "relaySend", numbered().args());
  mock_ic.set_auto_drain(false);
  const auto call = mock_ic.start_call(test, relaySend, args, CUSTOMER);
  CALL(test, remove_key, "(\"" + KEY_ID + "\")");
  mock_ic.drain();
  mock_ic.set_auto_drain(true);
  expect(test, decoded(test, "relaySend", mock_ic.reply_hex(call)), "later");
  const std::string now = CALL(test, status, "()");
  expect(test, now, "limit_today = 5_000");
  expect(test, now, "waiting = \"no clear answer");
  amazon_says(200, k_account);
  CALL(test, set_key,
       "(record { access_key_id = \"" + KEY_ID + "\"; secret_access_key = \"" +
           SECRET + "\" })");
  CALL(test, dev_clock, "(0)");
}

void test_changes_under_way(MockIC &mock_ic) {
  const auto during = [&](const std::string &test, const Mail &mail,
                          const std::function<void()> &change) {
    const std::string args = encoded(test, "relaySend", mail.args());
    mock_ic.set_auto_drain(false);
    const auto call = mock_ic.start_call(test, relaySend, args, CUSTOMER);
    change();
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
    return decoded(test, "relaySend", mock_ic.reply_hex(call));
  };
  const auto per_day = [](const std::string &test, const std::string &n) {
    CALL(test, set_customer,
         "(" + k_who + ", record { trusted = true; per_day = " + n + " })");
  };
  {
    const std::string test = "a refusal of a key that is gone stops nobody";
    amazon_says(403, "{}", "UnrecognizedClientException");
    expect(test,
           during(test, numbered(),
                  [&] { CALL(test, remove_key, "(\"" + KEY_ID + "\")"); }),
           "later");
    expect(test, CALL(test, status, "()"), "waiting = \"\"");
    amazon_says(200, k_account);
    CALL(test, set_key,
         "(record { access_key_id = \"" + KEY_ID +
             "\"; secret_access_key = \"" + SECRET + "\" })");
  }
  {
    const std::string test = "a lower limit holds for a mail that waits";
    sent_ok();
    send(test, numbered());
    amazon_is_silent();
    send(test, numbered());
    CALL(test, dev_clock, "(61)");
    amazon_says(200, k_account);
    expect(test, during(test, numbered(), [&] { per_day(test, "1"); }),
           "limit of 1 recipients");
    per_day(test, "100_000");
    CALL(test, dev_clock, "(0)");
  }
}

void test_overlap(MockIC &mock_ic) {
  const std::string test = "a second call while the first is open";
  sent_ok();
  const std::string args = encoded(test, "relaySend", numbered().args());
  mock_ic.set_auto_drain(false);
  const auto first = mock_ic.start_call(test, relaySend, args, CUSTOMER);
  const auto second = mock_ic.start_call(test, relaySend, args, CUSTOMER);
  check(test, mock_ic.pending_calls() == 1, "two sends");
  expect(test, decoded(test, "relaySend", mock_ic.reply_hex(second)),
         "sending");
  mock_ic.drain();
  expect(test, decoded(test, "relaySend", mock_ic.reply_hex(first)), "sent");
  mock_ic.set_auto_drain(true);
}

void test_stops() {
  sent_ok();
  const auto waits = [](const std::string &test, const std::string &why) {
    expect(test, send(test, numbered()), why);
    check(test, !asked_amazon(), "it went to Amazon");
  };
  const auto goes = [](const std::string &test) {
    expect(test, send(test, numbered()), "variant { sent }");
  };
  {
    const std::string test = "the emergency stop for all";
    CALL(test, stop_sending, "(null, \"a test\")");
    waits(test, "stopped for all");
    CALL(test, allow_sending, "(null)");
    goes(test);
  }
  {
    const std::string test = "the emergency stop for one";
    CALL(test, stop_sending, "(opt " + k_who + ", \"too many bounces\")");
    waits(test, "too many bounces");
    CALL(test, allow_sending, "(opt " + k_who + ")");
    goes(test);
  }
  {
    const std::string test = "a domain that is not this customer's";
    Mail mail = numbered();
    mail.domain = "opt \"other.example\"";
    expect(test, send(test, mail), "not ready");
    check(test, !asked_amazon(), "it went to Amazon");
    CALL(test, dev_domain,
         "(principal \"" + STRANGER + "\", \"other.example\", \"ready\")");
    expect(test, send(test, mail), "not ready");
    CALL(test, dev_domain, "(" + k_who + ", \"other.example\", \"records\")");
    expect(test, send(test, mail), "not ready");
  }
  {
    const std::string test = "without a key everything waits";
    CALL(test, remove_key, "(\"" + KEY_ID + "\")");
    waits(test, "later");
    amazon_says(200, k_account);
    CALL(test, set_key,
         "(record { access_key_id = \"" + KEY_ID +
             "\"; secret_access_key = \"" + SECRET + "\" })");
    sent_ok();
    goes(test);
  }
}

void test_limits() {
  const auto set = [](const std::string &test, const std::string &changes) {
    std::string s = CALL(test, get_settings, "()");
    size_t at = 0;
    while (at < changes.size()) {
      const size_t end = changes.find(';', at);
      const std::string change = changes.substr(at, end - at);
      const std::string name = change.substr(0, change.find('='));
      const size_t from = s.find(" " + name + " = ") + name.size() + 4;
      s.replace(from, s.find(" :", from) - from,
                change.substr(change.find('=') + 1));
      at = end + 1;
    }
    CALL(test, set_settings, s);
  };
  const auto limit_is = [](const std::string &test, const std::string &n) {
    expect(test, native::call(test, customers_list, "customers", "()"),
           "limit_today = " + n + " :");
  };
  const auto people = [](const std::string &test, int n) {
    Mail mail = numbered();
    mail.people = "opt " + std::to_string(n);
    send(test, mail);
  };
  sent_ok();
  const std::string by_hand = "(" + k_who + ", record { trusted = ";
  {
    const std::string test = "the limit of the first days, and the later one";
    CALL(test, set_customer, by_hand + "false; per_day = 0 })");
    limit_is(test, "100");
    people(test, 10);
    limit_is(test, "300");
    people(test, 1'000'000'000);
    limit_is(test, "500");
    people(test, 10);
    CALL(test, dev_clock, "(1_209_660)"); // 14 days and a minute
    limit_is(test, "400");
    CALL(test, dev_clock, "(0)");
    CALL(test, set_customer, by_hand + "true; per_day = 0 })");
    limit_is(test, "400");
    people(test, 1'000);
    limit_is(test, "1_500");
    CALL(test, set_customer, by_hand + "true; per_day = 77 })");
    limit_is(test, "77");
  }
  {
    const std::string test = "the numbers of the limit are settings";
    CALL(test, set_customer, by_hand + "false; per_day = 0 })");
    set(test, "first_base=5;first_per_person=2;first_most=500;");
    people(test, 10);
    limit_is(test, "25");
    set(test, "first_base=100;first_per_person=20;");
  }
  {
    const std::string test = "a mail over the limit waits a day at most";
    // A new day, on which nothing was sent yet
    CALL(test, dev_clock, "(100_000)");
    CALL(test, set_customer, by_hand + "true; per_day = 60 })");
    Mail mail = numbered();
    mail.to = recipients(50);
    expect(test, send(test, mail), "variant { sent }");
    mail = numbered();
    mail.to = recipients(11);
    expect(test, send(test, mail), "limit of 60 recipients");
    check(test, !asked_amazon(), "it went to Amazon");
    Mail fits = numbered();
    fits.to = recipients(10);
    expect(test, send(test, fits), "variant { sent }");
    CALL(test, dev_clock, "(186_500)");
    expect(test, send(test, mail), "variant { sent }");
  }
  {
    const std::string test = "a mail that Amazon refused counts too";
    CALL(test, set_customer, by_hand + "true; per_day = 20 })");
    amazon_says(400, "{}", "MessageRejected");
    Mail mail = numbered();
    mail.to = recipients(5);
    expect(test, send(test, mail), "rejected");
    sent_ok();
    mail = numbered();
    mail.to = recipients(5);
    expect(test, send(test, mail), "limit of 20 recipients");
    CALL(test, set_customer, by_hand + "true; per_day = 60 })");
  }
  {
    const std::string test = "a customer whose mails Amazon never takes";
    CALL(test, set_customer, by_hand + "true; per_day = 1_000 })");
    amazon_says(400, "{}", "MailFromDomainNotVerifiedException");
    const Mail mail = numbered();
    for (int i = 0; i < 50; ++i)
      expect(test, send(test, mail), "does not know the domain");
    sent_ok();
    expect(test, send(test, mail), "did not take too many");
    check(test, !asked_amazon(), "it went to Amazon");
    CALL(test, dev_clock, "(190_200)"); // an hour later
    expect(test, send(test, mail), "variant { sent }");
    CALL(test, set_customer, by_hand + "true; per_day = 60 })");
  }
  {
    const std::string test = "the limit of all together";
    set(test, "total_per_day=20;");
    Mail mail = numbered();
    mail.to = recipients(10);
    expect(test, send(test, mail), "all mail servers together");
    set(test, "total_per_day=5000;");
    expect(test, send(test, mail), "variant { sent }");
  }
  {
    const std::string test = "a lower quota, heard while the mail is under way";
    amazon_is_silent();
    send(test, numbered());
    CALL(test, dev_clock, "(190_300)");
    // The same answer stands for the account and for a send
    amazon_says(200, R"({"SendingEnabled":true,"MessageId":"0100abc-1",)"
                     R"("SendQuota":{"Max24HourSend":10}})");
    const Mail mail = numbered();
    expect(test, send(test, mail), "all mail servers together");
    expect(test, last_request(), "/v2/email/account");
    amazon_says(200, k_account);
    CALL(test, test_key, "(\"" + KEY_ID + "\")");
    sent_ok();
    expect(test, send(test, mail), "variant { sent }");
    CALL(test, dev_clock, "(0)");
  }
}

} // namespace

void test_mails(MockIC &mock_ic) {
  {
    const std::string test = "a customer and its domain";
    CALL(test, set_customer,
         "(" + k_who +
             ", record { trusted = true; "
             "per_day = 100_000 })");
    std::string s = CALL(test, get_settings, "()");
    for (const auto &[empty, value] :
         {std::pair<std::string, std::string>{"account = \"", "123456789012"},
          {"configuration_set = \"", "customers"}})
      s.insert(s.find(empty) + empty.size(), value);
    CALL(test, set_settings, s);
    CALL(test, dev_domain, "(" + k_who + ", \"mail.example\", \"ready\")");
  }
  test_refused_at_once();
  test_answers();
  test_doubt();
  test_slow_question(mock_ic);
  test_answer_about_an_old_key(mock_ic);
  test_changes_under_way(mock_ic);
  test_overlap(mock_ic);
  test_stops();
  test_limits();
  {
    const std::string test = "no address, subject, content or secret comes out";
    native::call(test, mails_list, "mails",
                 "(record { before = null; limit = 100 })");
    CALL(test, status, "()");
    native::call(test, customers_list, "customers", "()");
    const std::string log = lines(test);
    expect(test, log, "sending waits");
    for (const std::string &secret :
         {SECRET, std::string("bob.secret"), std::string("hidden@"),
          std::string("a private subject"), std::string("private words"),
          std::string("YWJj"), std::string("there.example")})
      expect_not(test, everything_said(), secret);
  }
}
