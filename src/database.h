// The canister's database, a file in stable memory. Each call saves what it
// changes, so an upgrade has nothing left to save.
//
// Whatever fails here traps, which undoes everything since the last await. The
// trap's text has the SQL and never the values.

#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <type_traits>
#include <vector>

#include "sql.h"

namespace database {

// Opens it, and creates it on a new canister. For canister_init and
// canister_post_upgrade.
void open();

sqlite3 *connection();

// A statement with its values, for texts and integers
class Query {
public:
  template <class... Args>
  explicit Query(const char *sql, const Args &...args)
      : m_sql(sql), m_stmt(connection(), sql) {
    if (!m_stmt) fail();
    (bind(args), ...);
  }

  bool next(); // steps to the next row, if there is one

  std::string text(int column) { return m_stmt.column_text(column); }
  int64_t integer(int column) { return m_stmt.column_integer(column); }

private:
  template <class T> void bind(const T &value) {
    if constexpr (std::is_integral_v<T>)
      m_stmt.integer(++m_index, static_cast<int64_t>(value));
    else m_stmt.text(++m_index, m_texts.emplace_back(value));
  }
  [[noreturn]] void fail();

  const char *m_sql;
  int m_index{0};
  std::deque<std::string> m_texts; // a bound text must stay where it is
  db::Stmt m_stmt;
};

// Runs a statement that returns nothing, and replies how many rows it changed
template <class... Args> int64_t run(const char *sql, const Args &...args) {
  Query query(sql, args...);
  while (query.next()) {
  }
  return db::changes(connection());
}

// The first column of the first row, or 0 without a row
template <class... Args> int64_t number(const char *sql, const Args &...args) {
  Query query(sql, args...);
  return query.next() ? query.integer(0) : 0;
}

// One value of the canister by its name, 0 or empty when it was never set
int64_t get_number(const std::string &name);
std::string get_text(const std::string &name);
void set_number(const std::string &name, int64_t value);
void set_text(const std::string &name, const std::string &value);

int64_t now(); // in nanoseconds
const int64_t k_second_ns = 1'000'000'000;
const int64_t k_day_ns = 86'400 * k_second_ns;

// Adds a line to the log, which controllers read. Never an address, a subject,
// a part of a mail or a key.
void log(const std::string &what);

#ifdef MAIL_SENDER_TEST_HOOKS
void shift_clock(int64_t seconds); // now() is later by so much, in all
#endif

} // namespace database
