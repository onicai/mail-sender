#include "reports.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "alarms.h"
#include "customers.h"
#include "database.h"
#include "ic_api.h"
#include "json.h"
#include "names.h"
#include "queue.h"
#include "settings.h"

using database::get_number;
using database::k_day_ns;
using database::k_second_ns;
using database::now;
using database::Query;
using database::set_number;

namespace reports {

namespace {

const int64_t k_minute_ns = 60 * k_second_ns;
const int64_t k_week_ns = 7 * k_day_ns;
// How often to read when nothing was sent for a day
const int64_t k_idle_ns = 10 * k_minute_ns;
// A round that runs longer trapped on the way
const int64_t k_stuck_ns = 15 * k_minute_ns;
const int k_most_batches = 20;     // of 10, in a round
const size_t k_most_at_once = 50;  // reports in one call to a mail server
const int64_t k_most_servers = 10; // in one round
const int64_t k_longest_wait_ns = 6 * 3600 * k_second_ns;

int64_t g_running_since = 0;

struct Mail {
  int64_t id;
  std::string canister;
  std::string outbox_id;
  std::string state;
  bool doubt;
  int64_t created_ns;
};

std::optional<Mail> find(int64_t id, const std::string &canister) {
  Query query(
      "SELECT outbox_id, state, doubt, created_ns FROM mails WHERE id = "
      "? AND canister = ?",
      id, canister);
  if (!query.next()) return std::nullopt;
  // A try in vain has its own number behind a slash
  const std::string number = query.text(0);
  return Mail{id,
              canister,
              number.substr(0, number.find('/')),
              query.text(1),
              query.integer(2) != 0,
              query.integer(3)};
}

// When an event happened, from a time such as 2026-01-02T03:04:05.678Z. Now, for
// one that is in the future or makes no sense.
int64_t moment(const std::string &text) {
  const std::string form = "dddd-dd-ddTdd:dd:dd";
  if (text.size() <= form.size() || text.back() != 'Z') return now();
  std::vector<int64_t> parts(1, 0);
  for (size_t i = 0; i < form.size(); ++i) {
    const char c = text[i];
    if (form[i] != 'd') {
      if (c != form[i]) return now();
      parts.push_back(0);
    } else {
      if (c < '0' || c > '9') return now();
      parts.back() = parts.back() * 10 + (c - '0');
    }
  }
  int64_t thousandths = 0;
  int64_t worth = 100;
  for (size_t i = form.size(); i + 1 < text.size(); ++i) {
    const char c = text[i];
    if (i == form.size() ? c != '.' : c < '0' || c > '9') return now();
    if (c == '.') continue;
    thousandths += (c - '0') * worth;
    worth /= 10;
  }
  const std::chrono::year_month_day date{
      std::chrono::year(static_cast<int>(parts[0])),
      std::chrono::month(static_cast<unsigned>(parts[1])),
      std::chrono::day(static_cast<unsigned>(parts[2]))};
  if (!date.ok() || parts[0] < 2000 || parts[0] > 2200) return now();
  const int64_t days = std::chrono::sys_days(date).time_since_epoch().count();
  const int64_t seconds =
      days * 86'400 + parts[3] * 3600 + parts[4] * 60 + parts[5];
  return std::min(now(), seconds * k_second_ns + thousandths * 1'000'000);
}

// Has the mail server told, at once and then for 7 days
void tell(const Mail &mail, const std::string &kind,
          const std::vector<std::string> &recipients, const std::string &reason,
          int64_t at_ns) {
  // One that waits to say the opposite is wrong by now
  if (kind == "sent")
    database::run("DELETE FROM reports WHERE canister = ? AND outbox_id = ? "
                  "AND kind = 'rejected'",
                  mail.canister, mail.outbox_id);
  std::string joined;
  for (const std::string &recipient : recipients)
    joined += recipient + "\n";
  database::run("INSERT INTO reports(canister, outbox_id, kind, recipients, "
                "reason, at_ns, made_ns, next_ns) "
                "VALUES(?, ?, ?, ?, ?, ?, ?, 0)",
                mail.canister, mail.outbox_id, kind, joined, reason, at_ns,
                now());
}

void went_twice(int64_t id) {
  if (database::run("UPDATE mails SET twice = 1 WHERE id = ? AND twice = 0",
                    id) == 0)
    return;
  database::log("mail " + std::to_string(id) + " went twice");
  alarms::raise("twice", "A mail went out twice. In the last 7 days: " +
                             std::to_string(twice()) + ".");
}

// Whether a try of the mail other than `id` is in this state
bool other_try(const char *state, const std::string &canister,
               const std::string &outbox_id, int64_t id) {
  // A try in vain has the mail's number, a slash and its own id. The character
  // after the slash is 0.
  return database::number(
             "SELECT COUNT(*) FROM mails WHERE state = ?4 AND canister = ?1 "
             "AND id <> ?3 AND (outbox_id = ?2 OR (outbox_id > ?2 || '/' AND "
             "outbox_id < ?2 || '0'))",
             canister, outbox_id, id, state) != 0;
}

std::string incident(const Mail &mail, const std::string &kind,
                     const std::string &id) {
  return kind + " " + std::to_string(mail.id) + " " + id.substr(0, 128);
}

// Amazon has the mail, under this number of its own
void left(const Mail &mail, const std::string &amazon_id) {
  database::run("UPDATE mails SET reported_ns = ? WHERE id = ? AND "
                "reported_ns = 0",
                now(), mail.id);
  numbered(mail.id, amazon_id);
  if (mail.state == "open") {
    database::run("UPDATE mails SET state = 'sent', ended_ns = ? WHERE id = ?",
                  now(), mail.id);
    count_twice(mail.id);
    // The call that sent it still waits, or its answer said "sending"
    if (mail.doubt) tell(mail, "sent", {}, "", now());
  } else if (mail.state == "later" ||
             (mail.state == "rejected" &&
              database::number("SELECT COUNT(*) FROM incidents WHERE id = ?",
                               incident(mail, "rejected", "")) == 0)) {
    // The mail server must not bring it again, if it is not too late
    if (mail.state == "later") {
      database::run("UPDATE mails SET state = 'sent' WHERE id = ?", mail.id);
      count_twice(mail.id);
      tell(mail, "sent", {}, "", now());
    }
    database::log("Amazon took mail " + std::to_string(mail.id) +
                  ", but its answer said no");
    alarms::raise("contradiction", "Amazon reports a mail that its answer "
                                   "refused. One node may have lied.");
  }
}

// Whether this is the first time that we hear of it. The queue can bring a
// report more than once.
bool is_new(const Mail &mail, const std::string &kind, const std::string &id,
            size_t recipients) {
  return database::run(
             "INSERT OR IGNORE INTO incidents(id, canister, kind, recipients, "
             "mail_ns, at_ns) VALUES(?, ?, ?, ?, ?, ?)",
             incident(mail, kind, id), mail.canister, kind, recipients,
             mail.created_ns, now()) != 0;
}

// Pauses the customer when too much of its mail bounces, or is called spam
void judge(const std::string &canister) {
  const std::optional<Customer> customer = customers::find(canister);
  if (!customer || !customer->stopped.empty()) return;
  const Settings s = settings::get();
  const int64_t since = std::max(now() - k_week_ns, customer->forgiven_ns);
  const auto count = [&](const char *kind) {
    return static_cast<uint64_t>(database::number(
        "SELECT COALESCE(SUM(recipients), 0) FROM incidents WHERE canister = ? "
        "AND kind = ? AND at_ns > ? AND mail_ns > ?",
        canister, kind, now() - k_week_ns, customer->forgiven_ns));
  };
  const uint64_t bounced = count("bounced");
  const uint64_t complained = count("complained");
  const auto sent = static_cast<uint64_t>(database::number(
      "SELECT COALESCE(SUM(recipients), 0) FROM mails WHERE canister = ? AND "
      "created_ns > ? AND state <> 'rejected'",
      canister, since));
  std::string why;
  if (complained >= s.complaints)
    why = "too many recipients marked its mail as spam";
  else if (bounced >= s.bounces && bounced * 100 > sent * s.bounces_percent)
    why = "too many of its mails came back, as the addresses don't exist";
  if (why.empty()) return;
  customers::stop(canister, why);
  const std::string numbers = std::to_string(bounced) + " bounces and " +
                              std::to_string(complained) + " complaints for " +
                              std::to_string(sent) + " recipients in 7 days";
  database::log(canister + " is stopped: " + numbers);
  alarms::paused(*customer, "Mail server " + canister +
                                " is paused: " + numbers +
                                ". Look into it, then use allow_sending.");
}

std::vector<std::string> addresses(const json::Value &list) {
  std::vector<std::string> out;
  for (const json::Value &one : list.items) {
    const std::string &address = one["emailAddress"].text;
    if (names::valid_address(address) && out.size() < 50)
      out.push_back(address);
  }
  return out;
}

void bounced(const Mail &mail, const json::Value &bounce) {
  const json::Value &list = bounce["bouncedRecipients"];
  const std::string type = bounce["bounceType"].text;
  const std::string sub_type = bounce["bounceSubType"].text;
  // Amazon also calls an automatic reply a transient bounce, often a "General"
  // one, and then has no status of the recipient's server
  const std::string status =
      list.items.empty() ? "" : list.items[0]["status"].text;
  if (type == "Transient" && status.empty() &&
      (sub_type.empty() || sub_type == "General" || sub_type == "AutoReply"))
    return;
  const std::vector<std::string> recipients = addresses(list);
  // Amazon knew the address already and did not even try: no new harm
  const bool suppressed = sub_type.find("uppress") != std::string::npos;
  const bool hard = type == "Permanent" && !suppressed;
  if (!is_new(mail, hard ? "bounced" : "soft", bounce["feedbackId"].text,
              std::max<size_t>(recipients.size(), 1)))
    return;
  const std::string said =
      list.items.empty() ? "" : list.items[0]["diagnosticCode"].text;
  std::string reason = "The recipient's mail server refused the mail.";
  if (suppressed)
    reason = "Mail to this address came back before, so it was not tried "
             "again.";
  else if (!said.empty()) reason = names::cleaned(said);
  tell(mail, "bounced", recipients, reason, moment(bounce["timestamp"].text));
  judge(mail.canister);
}

void complained(const Mail &mail, const json::Value &complaint) {
  const std::vector<std::string> recipients =
      addresses(complaint["complainedRecipients"]);
  // Somebody took the mail out of the spam folder
  if (complaint["complaintFeedbackType"].text == "not-spam") return;
  // Amazon knew of a complaint and did not even try: no new harm
  const bool suppressed =
      complaint["complaintSubType"].text.find("uppress") != std::string::npos;
  // Amazon names everybody at that provider, but one person complained
  if (!is_new(mail, suppressed ? "soft" : "complained",
              complaint["feedbackId"].text, 1))
    return;
  tell(mail, "complained", recipients, "", moment(complaint["timestamp"].text));
  judge(mail.canister);
}

void rejected(const Mail &mail, const json::Value &reject) {
  if (!is_new(mail, "rejected", "", 1)) return;
  const std::string reason = "The mail provider refused this mail: " +
                             names::cleaned(reject["reason"].text);
  database::run(
      "UPDATE mails SET state = 'rejected', reason = ?, ended_ns = ?, "
      "reported_ns = ? WHERE id = ?",
      reason, now(), now(), mail.id);
  // Another try got out: to the mail server, the mail is sent. Or it still can:
  // its call hears how it ends.
  if (other_try("sent", mail.canister, mail.outbox_id, mail.id) ||
      other_try("open", mail.canister, mail.outbox_id, mail.id))
    return;
  tell(mail, "rejected", {}, reason, now());
}

// Something with the queue fails, since the time under `key`: into the log, and
// an alarm after an hour
void failing(const std::string &key, const std::string &what) {
  const int64_t since = get_number(key);
  if (since == 0) {
    set_number(key, now());
    database::log(what + ": " + queue::problem());
  } else if (now() - since > 60 * k_minute_ns) {
    alarms::raise(key,
                  what + " for more than an hour: " + queue::problem() + ".");
  }
}

std::string first(const json::Value &list) {
  return list.items.empty() ? "" : list.items[0].text;
}

bool sending_now() {
  return database::number("SELECT COUNT(*) FROM mails WHERE created_ns > ?",
                          now() - k_day_ns) != 0;
}

struct Waiting {
  int64_t id;
  int64_t tries;
  CandidTypeRecord value;
};

CandidTypeRecord report_value(const std::string &outbox_id,
                              const std::string &kind,
                              const std::string &recipients,
                              const std::string &reason, int64_t at_ns) {
  std::vector<std::string> list;
  size_t at = 0;
  while (at < recipients.size()) {
    const size_t end = recipients.find('\n', at);
    list.push_back(recipients.substr(at, end - at));
    if (end == std::string::npos) break;
    at = end + 1;
  }
  CandidTypeRecord r;
  r.append("outboxId", CandidTypeText{outbox_id});
  r.append("kind", CandidTypeText{kind});
  r.append("recipients", CandidTypeVecText{list});
  r.append("reason", CandidTypeText{reason});
  r.append("at_ns", CandidTypeNat64{static_cast<uint64_t>(at_ns)});
  return r;
}

// Each mail server in a call of its own: one that answers nonsense, which traps
// here, or nothing, holds up nobody else
IC_Async bring_to(std::string canister) {
  std::vector<int64_t> ids;
  std::vector<CandidType> values;
  {
    Query query("SELECT id, outbox_id, kind, recipients, reason, at_ns FROM "
                "reports WHERE canister = ? AND next_ns <= ? ORDER BY id LIMIT "
                "?",
                canister, now(), k_most_at_once);
    while (query.next()) {
      ids.push_back(query.integer(0));
      values.push_back(report_value(query.text(1), query.text(2), query.text(3),
                                    query.text(4), query.integer(5)));
    }
  }
  if (ids.empty()) co_return;
  // First, as if it had failed: after a minute, two, four and so on
  for (const int64_t id : ids)
    database::run("UPDATE reports SET tries = tries + 1, next_ns = ?1 + "
                  "min(?2 << min(tries, 20), ?3) WHERE id = ?4",
                  now(), k_minute_ns, k_longest_wait_ns, id);
  IC_CallResult<IC_CallReply> reply =
      co_await IC_Call::bounded_wait(CandidTypePrincipal{canister},
                                     "relay_report")
          .with_arg(CandidTypeVecOf(report_value("", "", "", "", 0), values));
  if (!reply) co_return;
  std::vector<uint64_t> again;
  reply->decode(CandidTypeVecNat64{&again});
  const std::set<uint64_t> kept(again.begin(), again.end());
  for (size_t i = 0; i < ids.size(); ++i) {
    if (!kept.contains(i))
      database::run("DELETE FROM reports WHERE id = ?", ids[i]);
  }
}

} // namespace

bool take(const std::string &message) {
  std::optional<json::Value> body = json::parse(message);
  if (!body) return false;
  json::Value event = *body;
  if (event["detail"].kind == json::Value::Kind::Object) {
    event = (*body)["detail"];
  } else if (event["Message"].kind == json::Value::Kind::Text) {
    event = json::parse((*body)["Message"].text).value_or(json::Value{});
  }
  std::string type = event["eventType"].text;
  if (type.empty()) type = event["notificationType"].text;
  const json::Value &about = event["mail"];
  if (type.empty() || about.kind != json::Value::Kind::Object) return false;
  // Ours have both tags. Another's, an alarm's or an old one's: nothing to do.
  const std::string number = first(about["tags"]["mail"]);
  const std::optional<Mail> mail =
      find(std::strtoll(number.c_str(), nullptr, 10),
           first(about["tags"]["deployment"]));
  if (!mail) return true;
  if (type == "Reject") {
    rejected(*mail, event["reject"]);
    return true;
  }
  if (type == "Rendering Failure") return true;
  left(*mail, about["messageId"].text);
  if (type == "Bounce") bounced(*mail, event["bounce"]);
  if (type == "Complaint") complained(*mail, event["complaint"]);
  return true;
}

IC_Async read_queue() {
  const Settings s = settings::get();
  if (s.queue.empty() || s.account.empty()) co_return;
  if (g_running_since != 0 && now() - g_running_since < k_stuck_ns) co_return;
  if (!sending_now() && now() - get_number("queue.tried_ns") < k_idle_ns)
    co_return;
  const int64_t mine = g_running_since = now();
  set_number("queue.tried_ns", now());
  for (int i = 0; i < k_most_batches; ++i) {
    const std::optional<std::vector<queue::Message>> messages =
        co_await queue::receive();
    if (!messages) {
      failing("queue.failing_ns", "Amazon's reports can't be read");
      break;
    }
    set_number("queue.failing_ns", 0);
    if (get_number("queue.since_ns") == 0) set_number("queue.since_ns", now());
    set_number("queue.read_ns", now());
    if (messages->empty()) break;
    int strange = 0;
    for (const queue::Message &message : *messages)
      strange += take(message.body) ? 0 : 1;
    if (strange != 0)
      database::log(std::to_string(strange) +
                    " messages in the queue are no reports");
    // What happened above is saved before the messages go
    // Those that stay are hidden for a while, so the next ones are read all the
    // same
    if (co_await queue::remove(*messages)) set_number("queue.stuck_ns", 0);
    else failing("queue.stuck_ns", "Amazon's reports can't be deleted");
  }
  database::run("DELETE FROM incidents WHERE at_ns < ?", now() - k_week_ns);
  if (const int64_t missing = unreported(); missing != 0)
    alarms::raise("unreported",
                  "Amazon sent no report for " + std::to_string(missing) +
                      " mails that it took more than an hour ago.");
  if (g_running_since == mine) g_running_since = 0;
}

void bring() {
  database::run("DELETE FROM reports WHERE made_ns < ?", now() - k_week_ns);
  std::vector<std::string> servers;
  {
    Query query("SELECT DISTINCT canister FROM reports WHERE next_ns <= ? "
                "LIMIT ?",
                now(), k_most_servers);
    while (query.next())
      servers.push_back(query.text(0));
  }
  for (const std::string &server : servers)
    bring_to(server);
}

void numbered(int64_t id, const std::string &amazon_id) {
  if (amazon_id.empty()) return;
  database::run(
      "UPDATE mails SET amazon_id = ? WHERE id = ? AND amazon_id = ''",
      amazon_id, id);
  if (database::number("SELECT COUNT(*) FROM mails WHERE id = ? AND amazon_id "
                       "<> ?",
                       id, amazon_id) != 0)
    went_twice(id);
}

void count_twice(int64_t id) {
  std::string canister, outbox_id;
  {
    Query query("SELECT canister, outbox_id FROM mails WHERE id = ?", id);
    if (!query.next()) return;
    canister = query.text(0);
    outbox_id = query.text(1).substr(0, query.text(1).find('/'));
  }
  if (other_try("sent", canister, outbox_id, id)) went_twice(id);
}

int64_t twice() {
  return database::number("SELECT COUNT(*) FROM mails WHERE twice = 1 AND "
                          "created_ns > ?",
                          now() - k_week_ns);
}

int64_t unreported() {
  const int64_t since = get_number("queue.since_ns");
  if (since == 0) return 0;
  // Only up to the last time that the queue was read
  return database::number(
      "SELECT COUNT(*) FROM mails WHERE state = 'sent' AND reported_ns = 0 AND "
      "created_ns > ? AND created_ns < ?",
      std::max(since, now() - k_week_ns),
      get_number("queue.read_ns") - 60 * k_minute_ns);
}

} // namespace reports
