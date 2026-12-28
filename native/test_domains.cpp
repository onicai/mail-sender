// relayDomain and the daily look: who may send for which domain, against a
// pretend Amazon, DNS and website, and a pretend manager

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "api.h"
#include "dns.h"
#include "domains.h"
#include "outcall.h"
#include "ses.h"
#include "settings.h"
#include "site.h"
#include "support.h"

using namespace native;

namespace {

const std::string FIRST = CUSTOMER;
const std::string SECOND = "rrkah-fqaaa-aaaaa-aaaaq-cai";
const std::string MANAGER = "ryjl3-tyaaa-aaaaa-aaaba-cai";
const std::string NAME = "shop.example";
const int k_day = 86'400;

std::vector<uint8_t> bytes(const std::string &text) {
  return {text.begin(), text.end()};
}

void add_name(std::vector<uint8_t> &out, const std::string &name) {
  size_t at = 0;
  while (at < name.size()) {
    const size_t end = std::min(name.find('.', at), name.size());
    out.push_back(static_cast<uint8_t>(end - at));
    for (size_t i = at; i < end; ++i)
      out.push_back(static_cast<uint8_t>(name[i]));
    at = end + 1;
  }
  out.push_back(0);
}

void add16(std::vector<uint8_t> &out, size_t value) {
  out.push_back(static_cast<uint8_t>(value >> 8));
  out.push_back(static_cast<uint8_t>(value & 0xff));
}

// A DNS response with these records of the name ""
std::vector<uint8_t> dns_message(uint16_t type,
                                 const std::vector<std::string> &values) {
  std::vector<uint8_t> out = {0, 0, 0x81, 0x80,
                              0, 0, 0,    static_cast<uint8_t>(values.size()),
                              0, 0, 0,    0};
  for (const std::string &value : values) {
    std::vector<uint8_t> data;
    if (type == dns::k_txt) {
      data.push_back(static_cast<uint8_t>(value.size()));
      for (const char c : value)
        data.push_back(static_cast<uint8_t>(c));
    } else if (type == dns::k_mx) {
      add16(data, 10);
      add_name(data, value);
    } else {
      add_name(data, value);
    }
    out.push_back(0);
    add16(out, type);
    add16(out, 1);
    out.insert(out.end(), {0, 0, 0, 60});
    add16(out, data.size());
    out.insert(out.end(), data.begin(), data.end());
  }
  return out;
}

// Everything outside
struct World {
  std::map<std::string, std::string> files; // of a website; "" for no answer
  std::map<std::pair<std::string, uint16_t>, std::vector<std::string>> records;
  bool dns_answers = true;
  bool amazon_answers = true;
  bool says_verified = true; // it answers whether a domain is verified
  bool paused = false;       // Amazon takes no mail
  bool cannot_look = false;  // Amazon's own trouble with the DNS
  std::set<std::string> identities, tenants, verified, paused_tenants;
  std::set<std::pair<std::string, std::string>> uses;  // tenant and domain
  std::set<std::pair<std::string, std::string>> ended; // uses taken away
  std::string moves;      // to this account, while it is asked about a customer
  bool was_ready = false; // FIRST could send while Amazon was asked
  std::vector<std::string> asked; // "POST /v2/... {...}", and the urls

  void dkim(const std::string &name) {
    for (const std::string token : {"tokenone", "tokentwo", "tokenthree"})
      records[{token + "._domainkey." + name, dns::k_cname}] = {
          token + ".dkim.amazonses.com"};
  }

  long times(const std::string &part) const {
    return std::count_if(asked.begin(), asked.end(), [&](const auto &line) {
      return line.find(part) != std::string::npos;
    });
  }
};

World g_world;

IC_HttpOutcallResponse says(uint64_t status, const std::vector<uint8_t> &body) {
  IC_HttpOutcallResponse out;
  out.status = status;
  out.body = body;
  return out;
}

IC_HttpOutcallResponse error(uint64_t status, const std::string &name) {
  IC_HttpOutcallResponse out = says(status, bytes("{}"));
  out.headers.push_back({"x-amzn-ErrorType", name});
  return out;
}

IC_HttpOutcallResponse amazon(const std::string &method,
                              const std::string &path,
                              const std::string &body) {
  const auto field = [&](const std::string &name) {
    const std::string key = "\"" + name + "\":\"";
    const size_t at = body.find(key);
    if (at == std::string::npos) return std::string();
    const size_t from = at + key.size();
    return body.substr(from, body.find('"', from) - from);
  };
  const std::string identities = "/v2/email/identities";
  if (path == "/v2/email/account")
    return says(200, bytes(R"({"SendingEnabled":true,)"
                           R"("ProductionAccessEnabled":true,)"
                           R"("EnforcementStatus":"HEALTHY",)"
                           R"("SendQuota":{"Max24HourSend":100000}})"));
  if (path == "/v2/email/outbound-emails" &&
      (g_world.paused || g_world.paused_tenants.contains(field("TenantName"))))
    return error(400, "SendingPausedException");
  if (path == "/v2/email/tenants/get" && !g_world.moves.empty()) {
    Settings s = settings::get();
    s.account = g_world.moves;
    settings::set(s);
  }
  if (path == "/v2/email/tenants/get")
    return says(
        200,
        bytes(R"({"Tenant":{"SendingStatus":")" +
              std::string(g_world.paused_tenants.contains(field("TenantName"))
                              ? "DISABLED"
                              : "ENABLED") +
              "\"}}"));
  if (path == "/v2/email/outbound-emails")
    return says(200, bytes(R"({"MessageId":"0100-1"})"));
  if (method == "POST" && path == identities) {
    if (!g_world.identities.insert(field("EmailIdentity")).second)
      return error(400, "AlreadyExistsException");
    return says(200, bytes("{}"));
  }
  if (path == "/v2/email/tenants") {
    if (!g_world.tenants.insert(field("TenantName")).second)
      return error(400, "AlreadyExistsException");
    return says(200, bytes("{}"));
  }
  const std::string resource = field("ResourceArn");
  const size_t slash = resource.find(":identity/");
  if (path == "/v2/email/tenants/resources/delete") {
    g_world.uses.erase({field("TenantName"), resource.substr(slash + 10)});
    g_world.ended.insert({field("TenantName"), resource.substr(slash + 10)});
    return says(200, bytes("{}"));
  }
  if (path == "/v2/email/tenants/resources" && slash != std::string::npos)
    g_world.uses.insert({field("TenantName"), resource.substr(slash + 10)});
  if (path == "/v2/email/tenants/delete") {
    g_world.tenants.erase(field("TenantName"));
    std::erase_if(g_world.uses, [&](const auto &use) {
      return use.first == field("TenantName");
    });
    return says(200, bytes("{}"));
  }
  if (path.rfind(identities + "/", 0) == 0) {
    std::string name = path.substr(identities.size() + 1);
    name = name.substr(0, name.find('/'));
    if (!g_world.identities.contains(name))
      return error(404, "NotFoundException");
    if (method == "DELETE") {
      for (const auto &use : g_world.uses)
        if (use.second == name) return error(400, "BadRequestException");
      g_world.identities.erase(name);
    }
    if (method != "GET") return says(200, bytes("{}"));
    g_world.was_ready = g_world.was_ready || domains::ready(NAME, FIRST);
    const bool ok = g_world.verified.contains(name) && !g_world.cannot_look;
    return says(200,
                bytes(std::string(R"({"VerifiedForSendingStatus":)") +
                      (ok ? "true" : "false") +
                      R"(,"DkimAttributes":{"Status":")" +
                      (ok                    ? "SUCCESS"
                       : g_world.cannot_look ? "TEMPORARY_FAILURE"
                                             : "PENDING") +
                      R"(","Tokens":["tokenone","tokentwo","tokenthree"]}})"));
  }
  return says(200, bytes("{}")); // what a tenant may use
}

std::optional<IC_HttpOutcallResponse>
answer(const IC_HttpOutcallRequest &request) {
  const std::string body =
      request.body ? std::string(request.body->begin(), request.body->end())
                   : "";
  const std::string method = request.method == IC_HttpMethod::Get    ? "GET"
                             : request.method == IC_HttpMethod::Post ? "POST"
                             : request.method == IC_HttpMethod::Delete
                                 ? "DELETE"
                                 : "PUT";
  const std::string server = "https://email.us-east-2.api.aws";
  if (request.url.rfind(server, 0) == 0) {
    const std::string path = request.url.substr(server.size());
    g_world.asked.push_back(
        method + " " + path + " " + body +
        (request.is_replicated.value_or(true) ? " by all" : ""));
    if (!g_world.amazon_answers ||
        (!g_world.says_verified && method == "GET" &&
         path.find("/identities/") != std::string::npos &&
         !request.is_replicated.value_or(true)))
      return std::nullopt;
    return amazon(method, path, body);
  }
  g_world.asked.push_back(request.url);
  const size_t query = request.url.find("?dns=");
  if (query != std::string::npos) {
    if (!g_world.dns_answers) return std::nullopt;
    for (const auto &[key, values] : g_world.records) {
      if (request.url.substr(query + 5) == dns::query(key.first, key.second))
        return says(200, dns_message(key.second, values));
    }
    std::vector<uint8_t> none = dns_message(dns::k_txt, {});
    none[3] |= 3; // no such name
    return says(200, none);
  }
  for (const auto &[name, canister] : g_world.files) {
    if (request.url == site::file_url(name)) {
      if (canister.empty()) return std::nullopt;
      return says(200, bytes(canister + "\n"));
    }
  }
  return says(404, bytes("<html>"));
}

int g_clock = 0;

void later(const std::string &test, int seconds) {
  g_clock += seconds;
  CALL(test, dev_clock, "(" + std::to_string(g_clock) + ")");
}

std::string ask(const std::string &test, const std::string &caller = FIRST,
                const std::string &name = NAME) {
  return CALL(test, relayDomain, "(record { domain = \"" + name + "\" })",
              caller);
}

// A mail server asks, the canister looks, and it asks again
std::string look(const std::string &test, const std::string &caller = FIRST,
                 const std::string &name = NAME) {
  later(test, 61);
  ask(test, caller, name);
  CALL(test, dev_work, "()");
  return ask(test, caller, name);
}

void is(const std::string &test, const std::string &reply,
        const std::string &state) {
  expect(test, reply, "state = \"" + state + "\"");
  expect(test, reply,
         std::string("ready = ") + (state == "ready" ? "true" : "false"));
}

std::string send(const std::string &test, const std::string &caller = FIRST,
                 const std::string &name = NAME) {
  static int number = 90'000;
  return CALL(test, relaySend,
              "(record { outboxId = \"" + std::to_string(++number) +
                  "\"; fromUsername = \"alice\"; to = vec { "
                  "\"bob@there.example\" }; cc = vec {}; bcc = vec {}; subject "
                  "= \"s\"; htmlBody = \"h\"; attachments = vec {}; domain = "
                  "opt \"" +
                  name + "\"; people = null })",
              caller);
}

void customer(const std::string &test, const std::string &id) {
  CALL(test, set_customer,
       "(principal \"" + id + "\", record { trusted = true; per_day = 0 })");
}

void set(const std::string &test, const std::string &name,
         const std::string &value) {
  std::string s = CALL(test, get_settings, "()");
  const size_t from = s.find(" " + name + " = \"") + name.size() + 5;
  s.replace(from, s.find('"', from) - from, value);
  CALL(test, set_settings, s);
}

void test_the_way_to_ready() {
  {
    const std::string test = "a stranger gets no domain";
    is(test, ask(test, STRANGER), "refused");
    check(test, g_world.asked.empty(), "something was asked");
  }
  {
    const std::string test = "a name that is none";
    is(test, ask(test, FIRST, "Shop.example/x"), "refused");
    const std::string label = std::string(63, 'a') + ".";
    expect(test, ask(test, FIRST, label + label + label + "example.com"),
           "too long");
  }
  {
    const std::string test = "first there are no records yet";
    const std::string reply = ask(test);
    is(test, reply, "preparing");
    expect(test, reply, "records = vec {}");
    check(test, g_world.asked.empty(), "it did not answer at once");
  }
  {
    const std::string test = "then the records, and what is missing";
    CALL(test, dev_work, "()");
    const std::string reply = ask(test);
    is(test, reply, "website");
    expect(test, reply, "does not name this mail server");
    expect(test, reply, "tokenone._domainkey.shop.example");
    expect(test, reply, "tokenone.dkim.amazonses.com");
    expect(test, reply, "10 feedback-smtp.us-east-2.amazonses.com");
    expect(test, reply, "_dmarc.shop.example");
    check(test,
          g_world.times("GET /v2/email/identities/shop.example  by all") == 1,
          "one node alone chose the records");
    check(test, g_world.times("bounces.shop.example") == 1,
          "no name for bounces");
    expect(test, send(test), "not ready");
  }
  {
    const std::string test = "it looks at most once a minute";
    g_world.asked.clear();
    ask(test);
    CALL(test, dev_work, "()");
    check(test, g_world.asked.empty(), "it looked again");
  }
  g_world.files[NAME] = FIRST;
  {
    const std::string test = "without the records it waits for them";
    is(test, look(test), "records");
    g_world.dkim(NAME);
    const std::string reply = look(test);
    is(test, reply, "records");
    expect(test, reply, "still checks them");
    expect(test, reply, "found = true");
    expect(test, send(test), "not ready");
  }
  g_world.verified.insert(NAME);
  {
    const std::string test = "without our account and its set nothing is ready";
    is(test, look(test), "preparing");
    set(test, "account", "123456789012");
    is(test, look(test), "preparing");
    set(test, "configuration_set", "customers");
  }
  {
    const std::string test = "with everything the domain is ready";
    is(test, look(test), "ready");
    for (const char *resource :
         {"identity/shop.example", "configuration-set/customers"})
      check(test,
            g_world.times("\"ResourceArn\":\"arn:aws:ses:us-east-2:"
                          "123456789012:" +
                          std::string(resource)) == 1,
            std::string("the customer may not use ") + resource);
    expect(test, send(test), "variant { sent }");
    check(test, g_world.times("\"TenantName\":\"" + FIRST + "\"") >= 3,
          "not as this customer");
  }
  for (const std::string other : {"others", "customers"}) {
    const std::string test = "with another configuration set";
    set(test, "configuration_set", other);
    expect(test, send(test), "not ready");
    CALL(test, dev_work, "()");
    expect(test, send(test), "variant { sent }");
    check(test, g_world.times("configuration-set/" + other) >= 1,
          "the customer may not use it");
  }
}

void test_the_advised_records() {
  const std::string test = "another one's name is not Amazon's";
  const auto found = [&](const std::string &spf) {
    g_world.records[{"bounces." + NAME, dns::k_txt}] = {spf};
    const std::string reply = look(test);
    int many = 0;
    for (size_t at = 0;
         (at = reply.find("found = true", at)) != std::string::npos; ++at)
      ++many;
    return many;
  };
  const int before = found("v=spf1 include:amazonses.com.other.example ~all");
  check(test, before == 3, "not the three alone");
  check(test, found("v=spf1 -include:amazonses.com ~all") == 3, "a no counts");
  check(test, found("v=spf1 include:amazonses.com ~all") == 4, "not found");
}

void test_another_account() {
  const std::string test = "in another account the records count anew";
  set(test, "account", "210987654321");
  g_world.says_verified = false;
  is(test, look(test), "records");
  expect(test, send(test), "not ready");
  g_world.says_verified = true;
  is(test, look(test), "ready");
  set(test, "account", "123456789012");
  is(test, look(test), "ready");
}

void test_somebody_elses() {
  {
    const std::string test = "a customer names another one's domain";
    const std::string reply = look(test, SECOND);
    is(test, reply, "website");
    expect(test, reply, "names another mail server");
    expect(test, send(test, SECOND), "not ready");
    is(test, ask(test), "ready");
    expect(test, send(test), "variant { sent }");
  }
  {
    const std::string test = "the domain moves to another mail server";
    g_world.files[NAME] = SECOND;
    is(test, look(test, SECOND), "ready");
    // Before its own next look
    expect(test, send(test, FIRST), "not ready");
    expect(test, send(test, SECOND), "variant { sent }");
    g_world.files[NAME] = FIRST;
    is(test, look(test, FIRST), "ready");
    expect(test, send(test, SECOND), "not ready");
  }
  {
    const std::string test = "the look of another one finds a third one";
    g_world.files[NAME] = STRANGER;
    is(test, look(test, SECOND), "website");
    expect(test, send(test, FIRST), "not ready");
    g_world.files[NAME] = FIRST;
    // It was a mistake: it is back within the hour, without a question
    later(test, 3700);
    CALL(test, dev_work, "()");
    expect(test, send(test, FIRST), "variant { sent }");
  }
  {
    const std::string test = "its own look finds the mistake";
    g_world.files[NAME] = STRANGER;
    is(test, look(test, FIRST), "website");
    g_world.files[NAME] = FIRST;
    later(test, 3700);
    CALL(test, dev_work, "()");
    expect(test, send(test, FIRST), "variant { sent }");
  }
  {
    const std::string test = "the old mail server does not come back by itself";
    g_world.files[NAME] = SECOND;
    g_world.verified.clear();
    is(test, look(test, SECOND), "records");
    g_world.verified.insert(NAME);
    g_world.files[NAME] = FIRST;
    is(test, look(test, FIRST), "ready");
    g_world.files[NAME] = "";
    is(test, look(test, SECOND), "website");
    expect(test, send(test, SECOND), "not ready");
    is(test, ask(test, FIRST), "ready");
    g_world.files[NAME] = FIRST;
  }
}

void test_daily_look() {
  const auto next_day = [](const std::string &test) {
    later(test, k_day + 60);
    CALL(test, dev_work, "()");
  };
  {
    const std::string test = "the file names another server: stop at once";
    g_world.files[NAME] = STRANGER;
    g_world.was_ready = false;
    next_day(test);
    check(test, !g_world.was_ready, "only at the end of the look");
    expect(test, send(test), "not ready");
    g_world.files[NAME] = FIRST;
    is(test, look(test), "ready");
  }
  {
    const std::string test = "a website that is down: stop after three days";
    g_world.files[NAME] = "";
    next_day(test);
    expect(test, send(test), "variant { sent }");
    next_day(test);
    expect(test, send(test), "variant { sent }");
    next_day(test);
    expect(test, send(test), "not ready");
    g_world.files[NAME] = FIRST;
    is(test, look(test), "ready");
  }
  {
    const std::string test = "a record that is gone: stop after three days";
    const auto kept = g_world.records;
    for (const std::string token : {"tokenone", "tokentwo", "tokenthree"}) {
      g_world.records.erase({token + "._domainkey." + NAME, dns::k_cname});
      next_day(test);
      expect(test, send(test), "variant { sent }");
      next_day(test);
      next_day(test);
      expect(test, send(test), "not ready");
      g_world.records = kept;
      is(test, look(test), "ready");
    }
  }
  {
    const std::string test = "Amazon gave up on the records: stop at once";
    g_world.verified.clear();
    next_day(test);
    expect(test, send(test), "not ready");
    g_world.verified.insert(NAME);
    is(test, look(test), "ready");
  }
  {
    const std::string test = "Amazon could not look: it goes on";
    g_world.cannot_look = true;
    next_day(test);
    expect(test, send(test), "variant { sent }");
    g_world.cannot_look = false;
    is(test, look(test), "ready");
  }
  {
    const std::string test = "Amazon lost the domain: it is made again";
    g_world.identities.erase(NAME);
    // It can take one more look, unless the former mail server looks too
    next_day(test);
    is(test, look(test), "ready");
    check(test, g_world.identities.contains(NAME), "it is not there");
    expect(test, send(test), "variant { sent }");
  }
  {
    const std::string test = "nobody answers: it goes on for a while";
    g_world.dns_answers = g_world.amazon_answers = false;
    next_day(test);
    is(test, ask(test), "ready");
    next_day(test);
    next_day(test);
    is(test, ask(test), "records");
    g_world.dns_answers = g_world.amazon_answers = true;
    is(test, look(test), "ready");
  }
  {
    const std::string test = "without daily looks nothing goes out";
    later(test, 5 * k_day);
    expect(test, send(test), "not ready");
    CALL(test, dev_work, "()");
    expect(test, send(test), "variant { sent }");
  }
  {
    const std::string test = "without Amazon's word on the records either";
    g_world.amazon_answers = false;
    later(test, 2 * k_day);
    CALL(test, dev_work, "()");
    is(test, ask(test), "ready");
    // The website was read 2.5 days ago, the records 4.5 days ago
    later(test, 5 * k_day / 2);
    g_world.amazon_answers = true;
    expect(test, send(test), "not ready");
    CALL(test, dev_work, "()");
    expect(test, send(test), "variant { sent }");
  }
  {
    const std::string test = "a customer who is stopped hears it";
    CALL(test, stop_sending,
         "(opt principal \"" + FIRST + "\", \"too many bounces\")");
    const std::string reply = ask(test);
    is(test, reply, "paused");
    expect(test, reply, "too many bounces");
    CALL(test, allow_sending, "(opt principal \"" + FIRST + "\")");
  }
  {
    const std::string test = "Amazon paused one customer, and then all";
    g_world.paused_tenants.insert(FIRST);
    expect(test, send(test), "later");
    expect(test, send(test), "the mail provider paused it");
    expect(test, CALL(test, status, "()"), "waiting = \"\"");
    CALL(test, allow_sending, "(opt principal \"" + FIRST + "\")");
    // An answer of the account that we left stops nobody
    g_world.moves = "210987654321";
    expect(test, send(test), "later");
    g_world.moves = "";
    expect_not(test, native::call(test, customers_list, "customers", "()"),
               "paused it");
    expect(test, CALL(test, status, "()"), "waiting = \"\"");
    set(test, "account", "123456789012");
    g_world.paused_tenants.clear();
    CALL(test, test_key, "(\"" + KEY_ID + "\")");
    is(test, look(test), "ready");
    g_world.paused = true;
    expect(test, send(test), "later");
    expect_not(test, CALL(test, status, "()"), "waiting = \"\"");
    g_world.paused = false;
    CALL(test, test_key, "(\"" + KEY_ID + "\")");
    is(test, ask(test), "ready");
    expect(test, send(test), "variant { sent }");
  }
}

void test_too_many() {
  const std::string test = "five domains for a customer, and five new a day";
  // This one worked before: it is not the one that goes
  g_world.files["n1.example"] = SECOND;
  g_world.dkim("n1.example");
  g_world.verified.insert("n1.example");
  look(test, SECOND, "n1.example");
  is(test, look(test, SECOND, "n1.example"), "ready");
  g_world.verified.erase("n1.example");
  is(test, look(test, SECOND, "n1.example"), "records");
  for (int i = 1; i <= 8; ++i)
    look(test, SECOND, "n" + std::to_string(i) + ".example");
  const long made = std::count_if(
      g_world.identities.begin(), g_world.identities.end(),
      [](const std::string &name) { return name.rfind('n', 0) == 0; });
  check(test, made <= 5, std::to_string(made) + " places at Amazon");
  const std::string has = native::call(test, domains_list, "domains",
                                       "(principal \"" + SECOND + "\")");
  expect(test, has, "n1.example");
  long names = 0;
  for (size_t at = has.find(" name = "); at != std::string::npos;
       at = has.find(" name = ", at + 1))
    ++names;
  check(test, names == 5, std::to_string(names) + " domains");
}

void test_withdrawn() {
  const std::string test = "after 30 days nothing is left at Amazon";
  CALL(test, remove_customer, "(principal \"" + FIRST + "\")");
  expect(test, send(test), "rejected");
  is(test, ask(test), "refused");
  // Each round removes one place and one customer
  const auto rounds = [&](int days, bool second_asks) {
    for (int i = 0; i < days; ++i) {
      later(test, k_day + 60);
      if (second_asks)
        for (const char *name : {"n1", "n5", "n6", "n7", "n8"})
          ask(test, SECOND, std::string(name) + ".example");
      CALL(test, dev_work, "()");
    }
  };
  // The other customer stays, so that nothing else goes before the domain
  rounds(25, true);
  check(test, g_world.identities.contains(NAME), "it is gone already");
  rounds(6, true);
  check(test, !g_world.identities.contains(NAME), "it is still there");
  for (const std::string &who : {FIRST, SECOND})
    check(test, g_world.ended.contains({who, NAME}), who + " still uses it");
  rounds(45, false);
  check(test, g_world.identities.empty(), "a place is left");
  check(test, g_world.tenants.empty(), "a customer is left");
  customer(test, FIRST);
  is(test, look(test), "ready");
  check(test, g_world.identities.contains(NAME), "no new place");
}

// What the manager's method deployment replies
void manager_says(MockIC &mock_ic, const std::string &backend, bool ended,
                  const std::string &manager = MANAGER) {
  CandidTypeRecord r;
  r.append("canister", CandidTypePrincipal{backend.empty() ? FIRST : backend});
  r.append("group", CandidTypeNat64{uint64_t{3}});
  r.append("ended_ns", CandidTypeOptNat64{ended ? std::optional<uint64_t>{1}
                                                : std::nullopt});
  std::vector<CandidType> all;
  if (!backend.empty()) all.emplace_back(r);
  CandidArgs args;
  args.append(CandidTypeVecOf(r, all));
  mock_ic.expect_call(manager, "deployment",
                      MockIC::MockResponse::reply(
                          CandidSerialize(args).get_B().as_hex_string()));
}

void test_the_manager(MockIC &mock_ic) {
  const std::string who = "qoctq-giaaa-aaaaa-aaaea-cai";
  TRAPS(
      "a manager that is none", set_settings,
      [] {
        std::string s = CALL("the settings", get_settings, "()");
        const std::string empty = "manager = \"\"";
        return s.replace(s.find(empty), empty.size(), "manager = \"x\"");
      }(),
      "");
  set("the manager", "manager", MANAGER);
  {
    const std::string test = "the manager does not know it";
    manager_says(mock_ic, "", false);
    is(test, ask(test, who), "refused");
    manager_says(mock_ic, who, false);
    // Not asked again within the hour
    is(test, ask(test, who), "refused");
    later(test, 3700);
  }
  {
    const std::string test = "another part of a deployment sends no mail";
    manager_says(mock_ic, SECOND, false);
    is(test, ask(test, who), "refused");
  }
  {
    const std::string test = "another manager is asked at once";
    manager_says(mock_ic, who, false, SECOND);
    set(test, "manager", SECOND);
    is(test, ask(test, who), "preparing");
    // And back to the first one, which does not know it
    set(test, "manager", MANAGER);
    is(test, ask(test, who), "refused");
    CALL(test, remove_customer, "(principal \"" + who + "\")");
    later(test, 3700);
  }
  {
    const std::string test = "the manager gives no answer";
    mock_ic.expect_call(MANAGER, "deployment",
                        MockIC::MockResponse::reject(2, "busy"));
    is(test, ask(test, who), "preparing");
    expect(test, send(test, who), "later");
  }
  {
    const std::string test = "a second call while the manager is asked";
    later(test, 301); // it is not asked again before
    const std::string args = native::encoded(
        test, "relaySend",
        "(record { outboxId = \"80001\"; fromUsername = \"alice\"; to = vec { "
        "\"bob@there.example\" }; cc = vec {}; bcc = vec {}; subject = \"s\"; "
        "htmlBody = \"h\"; attachments = vec {}; domain = opt \"" +
            NAME + "\"; people = null })");
    const auto said = [&](MockIC::CallHandle call) {
      return native::decoded(test, "relaySend", mock_ic.reply_hex(call));
    };
    mock_ic.set_auto_drain(false);
    const auto first = mock_ic.start_call(test, relaySend, args, who);
    const auto second = mock_ic.start_call(test, relaySend, args, who);
    expect(test, said(second), "sending");
    // Each holds a mail: not more than 50 of those that nobody knows yet
    std::vector<MockIC::CallHandle> more;
    for (int i = 0; i < 50; ++i) {
      std::string mail = "(record { outboxId = \"" +
                         std::to_string(81'000 + i) +
                         "\"; fromUsername = \"alice\"; to = vec { "
                         "\"bob@there.example\" }; cc = vec {}; bcc = vec {}; "
                         "subject = \"s\"; htmlBody = \"h\"; attachments = "
                         "vec {}; domain = opt \"" +
                         NAME + "\"; people = null })";
      more.push_back(mock_ic.start_call(
          test, relaySend, native::encoded(test, "relaySend", mail), who));
    }
    expect(test, said(more.back()), "not clear yet");
    mock_ic.drain();
    expect(test, said(first), "not clear yet");
    const auto third = mock_ic.start_call(test, relaySend, args, who);
    mock_ic.drain();
    expect(test, said(third), "not clear yet");
    mock_ic.set_auto_drain(true);
  }
  {
    const std::string test = "the manager knows it";
    later(test, 301);
    manager_says(mock_ic, who, false);
    is(test, ask(test, who), "preparing");
    expect(test, native::call(test, customers_list, "customers", "()"),
           "by_hand = false");
    expect(test, send(test, who), "not ready");
  }
  const auto start = [&](const std::string &test, int number) {
    return mock_ic.start_call(
        test, relaySend,
        native::encoded(
            test, "relaySend",
            "(record { outboxId = \"" + std::to_string(number) +
                "\"; fromUsername = \"alice\"; to = vec { "
                "\"bob@there.example\" }; cc = vec {}; bcc = vec {}; subject "
                "= \"s\"; htmlBody = \"h\"; attachments = vec {}; domain = "
                "opt \"" +
                NAME + "\"; people = null })"),
        who);
  };
  const auto heard = [&](const std::string &test, MockIC::CallHandle call) {
    return native::decoded(test, "relaySend", mock_ic.reply_hex(call));
  };
  {
    const std::string test = "one that is known: 50 questions at once too";
    later(test, k_day + 60);
    mock_ic.set_auto_drain(false);
    for (int i = 0; i < 50; ++i)
      start(test, 82'000 + i);
    // It goes on without an answer
    expect(test, heard(test, start(test, 82'050)), "not ready");
    mock_ic.drain();
    mock_ic.set_auto_drain(true);
  }
  {
    const std::string test = "another manager while the first one is asked";
    later(test, k_day + 60);
    mock_ic.set_auto_drain(false);
    const auto call = start(test, 82'100);
    set(test, "manager", SECOND);
    mock_ic.drain();
    expect(test, heard(test, call), "not clear yet");
    mock_ic.set_auto_drain(true);
    set(test, "manager", MANAGER);
  }
  {
    const std::string test = "a mail while the manager is taken away";
    mock_ic.set_auto_drain(false);
    const auto call = start(test, 82'140);
    set(test, "manager", "");
    mock_ic.drain();
    expect(test, heard(test, call), "not clear yet");
    mock_ic.set_auto_drain(true);
    expect(test, native::call(test, customers_list, "customers", "()"),
           "dropped = true");
    set(test, "manager", MANAGER);
  }
  {
    const std::string test = "a manager without an answer holds up no mail";
    mock_ic.expect_call(MANAGER, "deployment",
                        MockIC::MockResponse::reject(2, "busy"));
    mock_ic.set_auto_drain(false);
    const auto call = start(test, 82'145);
    later(test, 11); // as long as it can take
    mock_ic.drain();
    expect(test, heard(test, call), "not ready");
    mock_ic.set_auto_drain(true);
    later(test, 301); // it is not asked again before
  }
  {
    const std::string test = "a manager that is too slow for the mail";
    mock_ic.set_auto_drain(false);
    const auto call = start(test, 82'150);
    later(test, 25);
    manager_says(mock_ic, who, false);
    mock_ic.drain();
    expect(test, heard(test, call), "took too long");
    mock_ic.set_auto_drain(true);
  }
  {
    const std::string test = "answers in another order than the questions";
    const auto two = [&](int number, bool first_ended) {
      mock_ic.set_auto_drain(false);
      const auto first = start(test, number);
      later(test, -10); // so the second one is the older question
      const auto second = start(test, number + 1);
      manager_says(mock_ic, who, first_ended);
      mock_ic.drain_one();
      manager_says(mock_ic, who, !first_ended);
      mock_ic.drain();
      const std::string said = heard(test, first) + " | " + heard(test, second);
      mock_ic.set_auto_drain(true);
      return said;
    };
    later(test, k_day + 60);
    std::string said = two(82'200, true);
    expect(test, said.substr(0, said.find('|')), "rejected");
    expect(test, said.substr(said.find('|')), "rejected");
    later(test, 3700);
    said = two(82'300, false);
    expect(test, said.substr(0, said.find('|')), "not ready");
    expect(test, said.substr(said.find('|')), "not ready");
    expect(test, send(test, who), "not ready");
  }
  {
    const std::string test = "the manager is silent for three days";
    mock_ic.expect_call(MANAGER, "deployment",
                        MockIC::MockResponse::reject(2, "busy"));
    later(test, 2 * k_day);
    expect(test, send(test, who), "not ready");
    later(test, k_day + 60);
    expect(test, send(test, who), "not clear yet");
  }
  {
    const std::string test = "the manager gave it up";
    later(test, 301);
    manager_says(mock_ic, who, true);
    expect(test, send(test, who), "rejected");
    // One that was added by hand stays
    is(test, look(test, FIRST), "ready");
    expect(test, native::call(test, customers_list, "customers", "()"),
           "dropped = true");
  }
  {
    const std::string test = "the manager has it again: a stop still holds";
    CALL(test, stop_sending, "(opt principal \"" + who + "\", \"held\")");
    later(test, 3700);
    manager_says(mock_ic, who, false);
    expect(test, send(test, who), "paused for this mail server: held");
  }
  {
    const std::string test = "without a manager a controller can keep it";
    set(test, "manager", "");
    expect(test, send(test, who), "rejected");
    customer(test, who);
    expect(test, send(test, who), "paused for this mail server: held");
  }
}

void test_looks_a_day() {
  const std::string test = "200 looks a day for a customer, new names too";
  later(test, k_day);
  const auto name = [](int i) { return "m" + std::to_string(i) + ".example"; };
  for (int i = 1; i <= 200; ++i)
    ask(test, SECOND, name(i));
  CALL(test, dev_work, "()");
  check(test, g_world.times(name(200)) > 0, "the last one was not looked at");
  ask(test, SECOND, name(201));
  CALL(test, dev_work, "()");
  check(test, g_world.times(name(201)) == 0, "one too many");
}

void test_a_slow_look(MockIC &mock_ic) {
  const std::string test = "a look that took too long comes again in an hour";
  later(test, 61);
  CALL(test, dev_work, "()"); // what else is due
  ask(test, FIRST, "slow.example");
  mock_ic.set_auto_drain(false);
  // Its first answer comes only with drain(). What it says does not matter.
  outcall::set_answerer(nullptr);
  native::amazon_says(200, "{}");
  mock_ic.start_call(test, dev_work, native::encoded(test, "dev_work", "()"),
                     native::CONTROLLER);
  outcall::set_answerer(answer);
  check(test, mock_ic.pending_calls() == 1, "the look does not wait");
  later(test, 16 * 60);
  CALL(test, dev_work, "()"); // a new round
  mock_ic.drain();
  mock_ic.set_auto_drain(true);
  g_world.asked.clear();
  later(test, 3601);
  CALL(test, dev_work, "()");
  check(test, g_world.times("slow.example") > 0, "it was not looked at");
}

void test_hostile_answers() {
  {
    const std::string test = "a DNS answer that is cut or broken";
    const std::vector<uint8_t> whole = dns_message(dns::k_mx, {"a.example"});
    const auto good = dns::read(200, whole, dns::k_mx);
    check(test, good && *good == std::vector<std::string>{"10 a.example"},
          "a good one is not read");
    for (size_t n = 0; n < whole.size(); ++n)
      check(test,
            !dns::read(200,
                       {whole.begin(), whole.begin() + static_cast<long>(n)},
                       dns::k_mx),
            "cut after " + std::to_string(n));
    for (size_t i = 0; i < whole.size(); ++i) {
      for (const uint8_t value : {0x00, 0x3f, 0xc0, 0xff}) {
        std::vector<uint8_t> broken = whole;
        broken[i] = value;
        dns::read(200, broken, dns::k_mx); // must only return
      }
    }
    check(test, !dns::read(500, whole, dns::k_mx), "an error is an answer");
  }
  {
    const std::string test = "Amazon's answer names somebody else's server";
    const auto left = [](const std::string &body) {
      const IC_HttpOutcallResponse out = ses::agreed(says(200, bytes(body)));
      return std::string(out.body.begin(), out.body.end());
    };
    expect_not(test,
               left(R"({"DkimAttributes":{"Tokens":["a.evil.example"]}})"),
               "evil");
    expect(test, left("no json"), "\"Tokens\":[]");
    check(test, ses::agreed(says(404, bytes("x"))).status == 404, "a 404");
  }
  {
    const std::string test = "a website's answer";
    const auto left = [](uint64_t status, const std::string &body) {
      const IC_HttpOutcallResponse out =
          site::agreed(says(status, bytes(body)));
      return std::to_string(static_cast<uint64_t>(out.status)) + " " +
             std::string(out.body.begin(), out.body.end());
    };
    check(test, left(200, FIRST + "\r\n") == "200 " + FIRST, "a good one");
    check(test, left(200, "<html>") == "404 ", "a page");
    check(test, left(200, "not-a-canister") == "404 ", "no id");
    check(test, left(200, FIRST + "-") == "404 ", "an id that is cut");
    check(test, left(200, FIRST + " " + SECOND) == "404 ", "two ids");
    check(test, left(302, FIRST) == "404 ", "a way elsewhere");
    check(test, left(404, FIRST) == "404 ", "no file");
    check(test, left(503, FIRST) == "502 ", "a broken one");
  }
}

} // namespace

void test_domains(MockIC &mock_ic) {
  test_hostile_answers();
  outcall::set_answerer(answer);
  const std::string test = "two customers, and nothing known yet";
  // A new day, on which nothing was sent
  later(test, 300 * k_day);
  customer(test, FIRST);
  customer(test, SECOND);
  set(test, "account", "");
  set(test, "configuration_set", "");
  // Those of the other tests go
  for (int i = 0; i < 5; ++i)
    CALL(test, dev_work, "()");
  g_world.asked.clear();
  test_the_way_to_ready();
  test_the_advised_records();
  test_another_account();
  test_somebody_elses();
  test_daily_look();
  test_too_many();
  test_withdrawn();
  test_the_manager(mock_ic);
  test_a_slow_look(mock_ic);
  test_looks_a_day();
  outcall::set_answerer(nullptr);
}
