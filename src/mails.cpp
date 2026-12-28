#include "mails.h"

#include <set>
#include <utility>
#include <vector>

#include "alarms.h"
#include "api.h"
#include "aws.h"
#include "customers.h"
#include "database.h"
#include "domains.h"
#include "gate.h"
#include "ic_api.h"
#include "ic_async.h"
#include "json.h"
#include "keys.h"
#include "names.h"
#include "reports.h"
#include "ses.h"
#include "settings.h"

using database::k_second_ns;
using database::now;
using database::Query;

namespace mails {

namespace {

// As Amazon has them
const size_t k_most_recipients = 50;
const size_t k_longest_filename = 255;
const size_t k_longest_subject = 2'000;
// The IC takes a request of 2,000,000 bytes, its headers included
const size_t k_most_bytes = 1'990'000;
// In an hour, of one customer: mails that Amazon did not take yet, each of which
// cost a whole call
const int64_t k_most_in_vain = 50;
// The mail server calls again after a minute, and then takes no "later" from the
// first call any more. After a question this slow, a send could end too late.
const int64_t k_slow_question_ns = 20 * k_second_ns;
// Each holds a few copies of its mail in memory
const uint64_t k_most_at_once = 100;
const uint64_t k_most_at_once_of_one = 10;
// A mail server may ask for a week; a day more for its clock and ours
const int64_t k_keep_ns = 8 * database::k_day_ns;

struct Attachment {
  std::string filename;
  std::string base64;
};

struct Mail {
  std::string outbox_id;
  std::string from_username;
  std::vector<std::string> to;
  std::vector<std::string> cc;
  std::vector<std::string> bcc;
  std::string subject;
  std::string html_body;
  std::vector<Attachment> attachments;
  std::optional<std::string> domain;
  std::optional<uint64_t> people;

  size_t recipients() const { return to.size() + cc.size() + bcc.size(); }
};

uint64_t g_under_way = 0;

// Counts a mail while it is under way. The cleanup after a trap destroys it too.
class UnderWay {
public:
  UnderWay() { ++g_under_way; }
  ~UnderWay() { --g_under_way; }
  UnderWay(const UnderWay &) = delete;
  UnderWay &operator=(const UnderWay &) = delete;
};

// The mails whose mail server the manager is asked about. They have no row yet,
// and a second call may not hear "later" while the first one can still send.
std::set<std::string> g_asking;

class Asking {
public:
  explicit Asking(std::string key) : m_key(std::move(key)) {
    g_asking.insert(m_key);
  }
  ~Asking() { g_asking.erase(m_key); }
  Asking(const Asking &) = delete;
  Asking &operator=(const Asking &) = delete;

private:
  std::string m_key;
};

CandidTypeRecord candid(Mail &mail, Attachment &attachment) {
  CandidTypeRecord r;
  r.append("outboxId", CandidTypeText{&mail.outbox_id});
  r.append("fromUsername", CandidTypeText{&mail.from_username});
  r.append("to", CandidTypeVecText{&mail.to});
  r.append("cc", CandidTypeVecText{&mail.cc});
  r.append("bcc", CandidTypeVecText{&mail.bcc});
  r.append("subject", CandidTypeText{&mail.subject});
  r.append("htmlBody", CandidTypeText{&mail.html_body});
  r.append("attachments",
           CandidTypeVecOf(
               [&]() -> CandidType {
                 attachment = {};
                 CandidTypeRecord a;
                 a.append("filename", CandidTypeText{&attachment.filename});
                 a.append("base64", CandidTypeText{&attachment.base64});
                 return a;
               },
               [&]() { mail.attachments.push_back(std::move(attachment)); }));
  r.append("domain", CandidTypeOptText{&mail.domain});
  r.append("people", CandidTypeOptNat64{&mail.people});
  return r;
}

void reply(IC_API &ic_api, const Status &status) {
  if (status.kind == "sent") {
    ic_api.to_wire(CandidTypeVariant{"sent"});
  } else if (status.kind == "sending") {
    ic_api.to_wire(CandidTypeVariant{"sending", CandidTypeInt{__int128_t{0}}});
  } else if (status.kind == "later") {
    CandidTypeRecord r;
    r.append("reason", CandidTypeText{status.reason});
    ic_api.to_wire(CandidTypeVariant{"later", r});
  } else {
    ic_api.to_wire(
        CandidTypeVariant{status.kind, CandidTypeText{status.reason}});
  }
}

bool valid_id(const std::string &id) {
  if (id.empty() || id.size() > 128) return false;
  for (const char c : id) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-'))
      return false;
  }
  return true;
}

bool has_control(const std::string &text) {
  for (const char c : text) {
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return true;
  }
  return false;
}

bool is_base64(const std::string &text) {
  if (text.empty() || text.size() % 4 != 0) return false;
  size_t end = text.size();
  while (end > text.size() - 2 && text[end - 1] == '=')
    --end;
  for (size_t i = 0; i < end; ++i) {
    const char c = text[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '+' || c == '/'))
      return false;
  }
  return true;
}

// Why this mail can never go out, or empty
std::string wrong_with(const Mail &mail) {
  if (!mail.domain)
    return "Your mail server needs an update before it can send.";
  if (!valid_id(mail.outbox_id)) return "The number of the mail is not valid.";
  if (!names::valid_domain(*mail.domain) ||
      !names::valid_username(mail.from_username))
    return "The sender's address is not valid.";
  if (mail.recipients() == 0) return "The mail has no recipient.";
  if (mail.recipients() > k_most_recipients)
    return "The mail has more than " + std::to_string(k_most_recipients) +
           " recipients.";
  size_t position = 0;
  for (const auto *list : {&mail.to, &mail.cc, &mail.bcc}) {
    for (const std::string &address : *list) {
      ++position;
      if (!names::valid_address(address))
        return "The address of recipient " + std::to_string(position) +
               " is not valid.";
    }
  }
  if (has_control(mail.subject)) return "The subject has a line break in it.";
  if (mail.subject.size() > k_longest_subject)
    return "The subject is too long.";
  for (const Attachment &attachment : mail.attachments) {
    if (attachment.filename.empty() ||
        attachment.filename.size() > k_longest_filename ||
        has_control(attachment.filename))
      return "The name of an attachment is not valid or too long.";
    if (attachment.base64.empty()) return "An attachment is empty.";
    if (!is_base64(attachment.base64)) return "An attachment is damaged.";
  }
  return "";
}

std::string list(const std::vector<std::string> &texts) {
  std::string out = "[";
  for (const std::string &text : texts) {
    if (out.size() > 1) out += ',';
    out += json::quote(text);
  }
  return out + "]";
}

std::string utf8(const std::string &text) {
  return R"({"Charset":"UTF-8","Data":)" + json::quote(text) + "}";
}

// The body of SendEmail, but for its last brace: the tags follow, with the
// mail's number, which it gets later
std::string content(const Mail &mail) {
  std::string out =
      "{\"FromEmailAddress\":" +
      json::quote(mail.from_username + "@" + *mail.domain) +
      ",\"Destination\":{\"ToAddresses\":" + list(mail.to) +
      ",\"CcAddresses\":" + list(mail.cc) +
      ",\"BccAddresses\":" + list(mail.bcc) +
      "},\"Content\":{\"Simple\":{\"Subject\":" + utf8(mail.subject) +
      ",\"Body\":{\"Html\":" + utf8(mail.html_body) + "}";
  if (!mail.attachments.empty()) {
    out += ",\"Attachments\":[";
    for (size_t i = 0; i < mail.attachments.size(); ++i) {
      const Attachment &attachment = mail.attachments[i];
      if (i > 0) out += ',';
      out += "{\"FileName\":" + json::quote(attachment.filename) +
             ",\"ContentDisposition\":\"ATTACHMENT\",\"RawContent\":\"";
      out += attachment.base64;
      out += "\"}";
    }
    out += "]";
  }
  return out + "}}";
}

std::string tags(const std::string &canister, int64_t id) {
  std::string out;
  const std::string set = settings::get().configuration_set;
  if (!set.empty()) out += ",\"ConfigurationSetName\":" + json::quote(set);
  out += ",\"TenantName\":" + json::quote(canister);
  return out + R"(,"EmailTags":[{"Name":"mail","Value":")" +
         std::to_string(id) + R"("},{"Name":"deployment","Value":")" +
         canister + "\"}]}";
}

const char *const k_all_full =
    "The limit for all mail servers together is reached for today.";

std::string limit_reached(uint64_t limit) {
  return "Your mail server reached its limit of " + std::to_string(limit) +
         " recipients in 24 hours.";
}

// Why a mail can't go out now, or empty
std::string why_later(const std::string &canister, const std::string &domain,
                      size_t recipients) {
  if (!gate::stopped().empty())
    return "Sending is stopped for all mail servers at the moment.";
  const std::optional<Customer> customer = customers::find(canister);
  if (!customer) return "This mail server may not send at the moment.";
  if (!customer->stopped.empty())
    return "Sending is paused for this mail server: " + customer->stopped;
  if (!domains::ready(domain, canister))
    return "The domain is not ready for sending yet. The Admin page shows what "
           "is missing.";
  const uint64_t limit = customers::limit(*customer);
  if (customers::used(canister) + recipients > limit)
    return limit_reached(limit);
  if (customers::total_used() + recipients > customers::total_limit())
    return k_all_full;
  if (database::number("SELECT COUNT(*) FROM mails WHERE canister = ? AND "
                       "state = 'later' AND created_ns > ?",
                       canister, now() - 3600 * k_second_ns) >= k_most_in_vain)
    return "The mail provider did not take too many mails of your mail server "
           "in the last hour.";
  if (g_under_way >= k_most_at_once ||
      database::number("SELECT COUNT(*) FROM mails WHERE canister = ? AND "
                       "state = 'open' AND created_ns > ?",
                       canister, now() - 600 * k_second_ns) >=
          static_cast<int64_t>(k_most_at_once_of_one))
    return "Too many mails are on their way at this moment.";
  return "";
}

const char *const k_not_now = "The mail provider does not take mail at the "
                              "moment.";

// How an earlier try ended that its answer called "later", when Amazon's reports
// said otherwise since: sent, or refused for good
std::optional<Status> earlier(const std::string &canister,
                              const std::string &outbox_id) {
  // It has the mail's number, a slash and its own id. The character after the
  // slash is 0.
  Query query("SELECT state, reason FROM mails WHERE canister = ?1 AND "
              "outbox_id > ?2 || '/' AND outbox_id < ?2 || '0' AND state IN "
              "('sent', 'rejected') ORDER BY state = 'rejected' LIMIT 1",
              canister, outbox_id);
  if (!query.next()) return std::nullopt;
  return Status{query.text(0), query.text(1)};
}

// How a mail server names a mail
struct Name {
  std::string canister;
  std::string outbox_id;
};

void end(int64_t id, const char *state, const std::string &reason) {
  const bool ended = database::run("UPDATE mails SET state = ?, reason = ?, "
                                   "ended_ns = ? WHERE id = ? AND state = "
                                   "'open'",
                                   state, reason, now(), id) != 0;
  if (ended && std::string(state) == "sent") reports::count_twice(id);
}

// What the mail server hears about a try that did not leave. An earlier one can
// have left all the same, though its answer said no.
Status not_sent(const Name &name, const std::string &reason) {
  return known(name.canister, name.outbox_id).value_or(Status{"later", reason});
}

// Amazon did not take it, and it is certainly not sent. Its number is free again,
// and the row stays as one more try in vain: no outbox id has a slash in it.
Status in_vain(int64_t id, const Name &name, const std::string &reason) {
  database::run("UPDATE mails SET state = 'later', recipients = 0, outbox_id = "
                "outbox_id || '/' || id, ended_ns = ? "
                "WHERE id = ? AND state = 'open'",
                now(), id);
  return not_sent(name, reason);
}

// Certainly not sent, and nothing was tried: as if it had never come
Status later(int64_t id, const Name &name, const std::string &reason) {
  database::run("DELETE FROM mails WHERE id = ? AND state = 'open'", id);
  return not_sent(name, reason);
}

struct Verdict {
  enum class Kind { Sent, Refused, Later, CloseGate, WhoIsPaused, Doubt };
  Kind kind;
  std::string reason;      // for the person who wrote the mail
  std::string amazon_id{}; // of a mail that was sent
};

// Whether it is about our key or our account, and so the same for every mail
bool closes_gate(const aws::Answer &answer) {
  for (const char *error :
       {"AccountSuspendedException", "UnrecognizedClientException",
        "InvalidClientTokenId", "InvalidSignatureException",
        "SignatureDoesNotMatch", "IncompleteSignature", "ExpiredTokenException",
        "RequestExpired", "OptInRequired"}) {
    if (answer.error == error) return true;
  }
  return false;
}

Verdict judge(const aws::Answer &answer) {
  using Kind = Verdict::Kind;
  if (answer.kind == aws::Answer::Kind::NotMade)
    return {Kind::Later, k_not_now};
  if (answer.kind == aws::Answer::Kind::Unclear) return {Kind::Doubt, ""};
  if (answer.status < 300) {
    const json::Value body = json::parse(answer.body).value_or(json::Value{});
    if (body["MessageId"].text.empty()) return {Kind::Doubt, ""};
    return {Kind::Sent, "", body["MessageId"].text};
  }
  if (answer.status == 429 || answer.error == "ThrottlingException" ||
      answer.error == "LimitExceededException")
    return {Kind::Later, "The mail provider is too busy at the moment."};
  if (answer.status == 413) return {Kind::Refused, "The mail is too large."};
  if (answer.error == "MailFromDomainNotVerifiedException" ||
      answer.message.find("not verified") != std::string::npos)
    return {Kind::Later, "The mail provider does not know the domain yet."};
  if (answer.error == "MessageRejected" ||
      answer.error == "BadRequestException" ||
      answer.error == "ValidationError" ||
      answer.error == "ValidationException")
    return {Kind::Refused, "The mail provider refused this mail: " +
                               names::cleaned(answer.message)};
  if (answer.error == "SendingPausedException")
    return {Kind::WhoIsPaused, k_not_now};
  if (closes_gate(answer)) return {Kind::CloseGate, k_not_now};
  // Something about this mail that we don't know: the others go on
  const std::string what =
      "HTTP " + std::to_string(answer.status) + " " + answer.error;
  database::log("a mail waits: " + what);
  database::set_text("mails.trouble", what);
  return {Kind::Later, k_not_now};
}

IC_Async relay_send_async() {
  IC_API ic_api(CanisterUpdate{"relaySend"}, false);
  Mail mail;
  Attachment attachment;
  ic_api.from_wire(candid(mail, attachment));
  const std::string canister = ic_api.get_caller().get_text();

  std::string wrong = wrong_with(mail);
  if (!wrong.empty()) {
    reply(ic_api, {"rejected", wrong});
    co_return;
  }
  // Before all that can change meanwhile: its result stays its result
  if (const std::optional<Status> before = known(canister, mail.outbox_id)) {
    reply(ic_api, *before);
    co_return;
  }
  const std::string key = canister + "/" + mail.outbox_id;
  if (g_asking.contains(key)) {
    reply(ic_api, {"sending", ""});
    co_return;
  }
  const Asking asking(key);
  const int64_t began = now();
  const customers::Admitted admitted = co_await customers::admit(canister);
  if (admitted == customers::Admitted::No) {
    reply(ic_api, {"rejected", "This mail server is not one of those that may "
                               "send this way."});
    co_return;
  }
  if (admitted == customers::Admitted::Unclear) {
    reply(ic_api, {"later", "It is not clear yet whether this mail server may "
                            "send this way."});
    co_return;
  }
  if (mail.people) customers::set_people(canister, *mail.people);

  std::string body = content(mail);
  if (body.size() > k_most_bytes) {
    reply(ic_api, {"rejected", "The mail is too large: its text and its "
                               "attachments may have about 1.4 MB."});
    co_return;
  }
  const size_t recipients = mail.recipients();
  const std::string domain = *mail.domain;
  const std::string outbox_id = mail.outbox_id;
  mail = {}; // the rest is in the body

  // After a slow answer of the manager the mail server may not wait any more
  std::string reason = now() - began > k_slow_question_ns
                           ? "It took too long to ask whether this mail server "
                             "may send this way."
                           : why_later(canister, domain, recipients);
  if (reason.empty() && !gate::closed().empty() && !gate::ask_due())
    reason = k_not_now;
  if (!reason.empty()) {
    reply(ic_api, {"later", reason});
    co_return;
  }

  // From here on the number is taken: a second call with it hears "sending"
  database::run("DELETE FROM mails WHERE created_ns < ?", now() - k_keep_ns);
  database::run("INSERT INTO mails(canister, outbox_id, created_ns, size, "
                "recipients, state) VALUES(?, ?, ?, ?, ?, 'open')",
                canister, outbox_id, now(), body.size(), recipients);
  const int64_t id = db::last_insert_id(database::connection());
  const Name name{canister, outbox_id};
  const UnderWay counted;

  if (!gate::closed().empty()) {
    const std::string closed = co_await gate::ask("");
    if (!closed.empty() || now() - began > k_slow_question_ns) {
      reply(ic_api, later(id, name, k_not_now));
      co_return;
    }
    // What a controller stopped meanwhile stays stopped
    const std::optional<Customer> customer = customers::find(canister);
    if (!gate::stopped().empty() || !customer || !customer->stopped.empty() ||
        customers::dropped(*customer)) {
      reply(ic_api, later(id, name, "Sending is paused at the moment."));
      co_return;
    }
    // The domain can name another mail server by now
    if (!domains::ready(domain, canister)) {
      reply(ic_api, later(id, name, k_not_now));
      co_return;
    }
    // A controller or Amazon can have set a lower limit. This mail is counted
    // already.
    const uint64_t limit = customers::limit(*customer);
    if (customers::used(canister) > limit) {
      reply(ic_api, later(id, name, limit_reached(limit)));
      co_return;
    }
    if (customers::total_used() > customers::total_limit()) {
      reply(ic_api, later(id, name, k_all_full));
      co_return;
    }
  }

  // Amazon's report on an earlier try can have come while this one waited
  if (earlier(canister, outbox_id)) {
    reply(ic_api, later(id, name, k_not_now));
    co_return;
  }

  aws::Request request;
  request.service = "ses";
  request.method = "POST";
  request.path = "/v2/email/outbound-emails";
  request.headers["content-type"] = "application/json";
  request.body = std::move(body) + tags(canister, id);
  // An error can name every recipient
  request.max_response_bytes = 32'768;
  const std::string signer = keys::in_use();
  const std::optional<int64_t> serial = keys::serial(signer);
  const std::string where = ses::where();
  // The one and only time that this mail goes out
  const aws::Answer answer = co_await aws::call(std::move(request));

  Verdict verdict = judge(answer);
  if (verdict.kind == Verdict::Kind::WhoIsPaused) {
    // Amazon pauses one tenant, a configuration set or the whole account, in
    // the same words
    const std::optional<bool> only_this = co_await ses::tenant_paused(canister);
    verdict.kind = Verdict::Kind::CloseGate;
    if (ses::where() != where) {
      // An answer of a region or account that we left stops nobody
      verdict.kind = Verdict::Kind::Later;
    } else if (only_this.value_or(false)) {
      verdict.kind = Verdict::Kind::Later;
      const std::optional<Customer> customer = customers::find(canister);
      if (customer && customer->stopped.empty()) {
        customers::stop(canister, "the mail provider paused it");
        database::log(canister + " is stopped: Amazon paused it");
        alarms::raise("paused " + canister,
                      "Amazon paused mail server " + canister +
                          ". Look into it there, then use allow_sending.");
      }
    }
  }
  switch (verdict.kind) {
  case Verdict::Kind::Sent:
    end(id, "sent", "");
    reports::numbered(id, verdict.amazon_id);
    if (!database::get_text("mails.trouble").empty())
      database::set_text("mails.trouble", "");
    break;
  case Verdict::Kind::Refused:
    end(id, "rejected", verdict.reason);
    break;
  case Verdict::Kind::CloseGate:
    // What Amazon says about a key that is gone or replaced stops nobody
    if (keys::used(signer) && keys::serial(signer) == serial)
      gate::close("HTTP " + std::to_string(answer.status) + " " + answer.error);
    [[fallthrough]];
  case Verdict::Kind::Later:
  case Verdict::Kind::WhoIsPaused:
    reply(ic_api, answer.kind == aws::Answer::Kind::NotMade
                      ? later(id, name, verdict.reason)
                      : in_vain(id, name, verdict.reason));
    co_return;
  case Verdict::Kind::Doubt:
    // It stays open: Amazon's report, or the time, decides
    database::run("UPDATE mails SET doubt = 1 WHERE id = ?", id);
    gate::close("no clear answer to mail " + std::to_string(id));
    break;
  }
  reply(ic_api, known(canister, outbox_id).value_or(Status{"sending", ""}));
}

} // namespace

std::optional<Status> known(const std::string &canister,
                            const std::string &outbox_id) {
  Query query("SELECT state, reason, created_ns FROM mails "
              "WHERE canister = ? AND outbox_id = ?",
              canister, outbox_id);
  const bool found = query.next();
  const std::string state = found ? query.text(0) : "";
  if (state == "sent") return Status{state, query.text(1)};
  // Sent, when any of its tries left. One that was refused says nothing about
  // a try that is still under way.
  const std::optional<Status> before = earlier(canister, outbox_id);
  if (before && (!found || before->kind == "sent")) return before;
  if (!found) return std::nullopt;
  if (state == "rejected") return Status{state, query.text(1)};
  const int64_t doubt_ns =
      static_cast<int64_t>(settings::get().doubt_minutes) * 60 * k_second_ns;
  if (now() - query.integer(2) < doubt_ns) return Status{"sending", ""};
  return Status{"unknown", "The mail provider gave no clear answer. The mail "
                           "may have been sent."};
}

uint64_t under_way() { return g_under_way; }

} // namespace mails

void relaySend() { mails::relay_send_async(); }
