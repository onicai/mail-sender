#include "database.h"

#include "ic_api.h"

namespace {

const int64_t k_cache_kib = 4096;
const int64_t k_schema_version = 1;
const int64_t k_keep_log_ns = 90 * database::k_day_ns;

sqlite3 *g_db = nullptr;
#ifdef MAIL_SENDER_TEST_HOOKS
int64_t g_shift_ns = 0;
#endif

const char *const k_schema = R"sql(
-- Single values: the settings, and what Amazon said last
CREATE TABLE vals(name TEXT PRIMARY KEY, value TEXT NOT NULL) WITHOUT ROWID;

-- The keys to Amazon, two at most. Only keys.cpp reads a secret.
CREATE TABLE keys(
  id TEXT PRIMARY KEY,
  secret TEXT NOT NULL,
  added_ns INTEGER NOT NULL,
  serial INTEGER NOT NULL, -- never given twice
  used INTEGER NOT NULL DEFAULT 0 -- 1 for the one that signs
) WITHOUT ROWID;

CREATE TABLE customers(
  canister TEXT PRIMARY KEY, -- the mail server's id
  since_ns INTEGER NOT NULL, -- the first period counts from here
  trusted INTEGER NOT NULL,  -- 1: no first period
  per_day INTEGER NOT NULL,  -- a limit of its own, or 0
  people INTEGER NOT NULL DEFAULT 0, -- as its last mail said
  stopped TEXT NOT NULL DEFAULT '',  -- why, or empty
  by_hand INTEGER NOT NULL,  -- 0: the manager says that it is one of ours
  checked_ns INTEGER NOT NULL, -- when the manager last said so, 0: no longer
  forgiven_ns INTEGER NOT NULL DEFAULT 0 -- what bounced before doesn't count
) WITHOUT ROWID;

-- Who wants to send for which domain. More than one can want a domain, but only
-- the one that the domain names can be ready.
CREATE TABLE domains(
  name TEXT NOT NULL,
  canister TEXT NOT NULL,
  state TEXT NOT NULL,       -- as in RelayDomain
  problem TEXT NOT NULL DEFAULT '',
  proved_ns INTEGER NOT NULL DEFAULT 0,  -- when the domain last named it
  records_ns INTEGER NOT NULL DEFAULT 0, -- when the DKIM records were there
  placed TEXT NOT NULL DEFAULT '', -- the ses::where() where it may send
  worked INTEGER NOT NULL DEFAULT 0, -- 1: was ready, and is still its own
  alive_ns INTEGER NOT NULL DEFAULT 0,  -- when it was last ready or asked for
  asked_ns INTEGER NOT NULL DEFAULT 0,  -- when a look was last asked for
  looked_ns INTEGER NOT NULL DEFAULT 0,
  next_ns INTEGER NOT NULL DEFAULT 0,   -- when to look again
  PRIMARY KEY(name, canister)
) WITHOUT ROWID;
CREATE INDEX domains_by_next ON domains(next_ns);
CREATE INDEX domains_by_customer ON domains(canister);

-- What exists at Amazon because of them
CREATE TABLE places(
  name TEXT PRIMARY KEY, -- the domain
  tokens TEXT NOT NULL DEFAULT '', -- of the DKIM records, by spaces
  zone TEXT NOT NULL DEFAULT '',
  found TEXT NOT NULL DEFAULT '', -- a 0 or 1 for each record
  retry_ns INTEGER NOT NULL DEFAULT 0 -- when to try to delete it again
) WITHOUT ROWID;
-- Which tenants may send as which domain: Amazon deletes no domain before that
-- has ended
CREATE TABLE uses(
  name TEXT NOT NULL,
  canister TEXT NOT NULL,
  PRIMARY KEY(name, canister)
) WITHOUT ROWID;
CREATE TABLE tenants(
  canister TEXT PRIMARY KEY,
  retry_ns INTEGER NOT NULL DEFAULT 0
) WITHOUT ROWID;

-- What became of each mail. Its content, its subject and its addresses are
-- nowhere here: they live only in the call that brings them.
CREATE TABLE mails(
  id INTEGER PRIMARY KEY AUTOINCREMENT, -- the number that Amazon's reports name
  canister TEXT NOT NULL,
  outbox_id TEXT NOT NULL,
  created_ns INTEGER NOT NULL,
  size INTEGER NOT NULL,
  recipients INTEGER NOT NULL,
  state TEXT NOT NULL, -- open, sent, rejected or later
  reason TEXT NOT NULL DEFAULT '',
  ended_ns INTEGER NOT NULL DEFAULT 0,
  amazon_id TEXT NOT NULL DEFAULT '',     -- the first number it got there
  reported_ns INTEGER NOT NULL DEFAULT 0, -- when Amazon's first report came
  doubt INTEGER NOT NULL DEFAULT 0, -- 1: the mail server was not told "sent"
  twice INTEGER NOT NULL DEFAULT 0, -- 1: Amazon has it under two numbers
  UNIQUE(canister, outbox_id)
);
CREATE INDEX mails_by_time ON mails(created_ns);
CREATE INDEX mails_by_customer ON mails(canister, created_ns);

-- What counts against a customer, for 7 days
CREATE TABLE incidents(
  id TEXT PRIMARY KEY, -- so that a report counts once
  canister TEXT NOT NULL,
  kind TEXT NOT NULL, -- bounced, soft, complained or rejected
  recipients INTEGER NOT NULL,
  mail_ns INTEGER NOT NULL, -- when the mail came to us
  at_ns INTEGER NOT NULL
) WITHOUT ROWID;
CREATE INDEX incidents_by_customer ON incidents(canister, at_ns);

-- What the mail servers must still hear. The only place that holds addresses:
-- those that a bounce or a complaint is about, until the mail server has them,
-- 7 days at most.
CREATE TABLE reports(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  canister TEXT NOT NULL,
  outbox_id TEXT NOT NULL,
  kind TEXT NOT NULL, -- as in RelayReport
  recipients TEXT NOT NULL, -- one to a line
  reason TEXT NOT NULL,
  at_ns INTEGER NOT NULL,   -- when it happened
  made_ns INTEGER NOT NULL, -- when we heard of it
  next_ns INTEGER NOT NULL,
  tries INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX reports_by_next ON reports(next_ns);

CREATE TABLE alarms(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  at_ns INTEGER NOT NULL,
  kind TEXT NOT NULL,
  what TEXT NOT NULL,
  next_ns INTEGER NOT NULL DEFAULT 0, -- not before, after a refusal
  sent INTEGER NOT NULL DEFAULT 0 -- 1 from the moment that it goes out
);

CREATE TABLE log(
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  at_ns INTEGER NOT NULL,
  what TEXT NOT NULL
);
)sql";

} // namespace

namespace database {

void open() {
  std::string error;
  g_db = db::open_file("sender.db", k_cache_kib, true, error);
  if (g_db == nullptr) IC_API::trap(error);
  const std::string whole =
      std::string("BEGIN;") + k_schema +
      "PRAGMA user_version = " + std::to_string(k_schema_version) + "; COMMIT;";
  if (db::file_version(g_db) == 0 && !db::exec(g_db, whole.c_str()))
    IC_API::trap(std::string("cannot create the database: ") +
                 sqlite3_errmsg(g_db));
  if (db::file_version(g_db) != k_schema_version)
    IC_API::trap("the database is another release's");
}

sqlite3 *connection() { return g_db; }

bool Query::next() {
  const bool row = m_stmt.row();
  if (m_stmt.failed()) fail();
  return row;
}

void Query::fail() {
  IC_API::trap(std::string(sqlite3_errmsg(g_db)) + ": " + m_sql);
}

std::string get_text(const std::string &name) {
  Query query("SELECT value FROM vals WHERE name = ?", name);
  return query.next() ? query.text(0) : "";
}

int64_t get_number(const std::string &name) {
  return number("SELECT CAST(value AS INTEGER) FROM vals WHERE name = ?", name);
}

void set_text(const std::string &name, const std::string &value) {
  run("INSERT INTO vals(name, value) VALUES(?, ?) "
      "ON CONFLICT(name) DO UPDATE SET value = excluded.value",
      name, value);
}

void set_number(const std::string &name, int64_t value) {
  set_text(name, std::to_string(value));
}

int64_t now() {
#ifdef MAIL_SENDER_TEST_HOOKS
  return static_cast<int64_t>(IC_API::time()) + g_shift_ns;
#else
  return static_cast<int64_t>(IC_API::time());
#endif
}

#ifdef MAIL_SENDER_TEST_HOOKS
void shift_clock(int64_t seconds) { g_shift_ns = seconds * k_second_ns; }
#endif

void log(const std::string &what) {
  run("DELETE FROM log WHERE at_ns < ?", now() - k_keep_log_ns);
  run("INSERT INTO log(at_ns, what) VALUES(?, ?)", now(), what);
}

} // namespace database
