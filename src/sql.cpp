#include "sql.h"

#include "ic_api.h"

namespace db {

sqlite3 *open_file(const std::string &path, int64_t cache_kib, bool create,
                   std::string &error) {
  sqlite3 *db = nullptr;
  const int flags = SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0);
  const std::string cache = "PRAGMA cache_size=-" + std::to_string(cache_kib);
  bool ok = sqlite3_open_v2(path.c_str(), &db, flags, nullptr) == SQLITE_OK;
  for (const char *sql :
       {"PRAGMA page_size=4096", "PRAGMA locking_mode=EXCLUSIVE",
        "PRAGMA journal_mode=MEMORY", "PRAGMA synchronous=OFF",
        "PRAGMA temp_store=MEMORY",
        // A key that was removed is overwritten, not only forgotten
        "PRAGMA secure_delete=ON", cache.c_str()}) {
    ok = ok && exec(db, sql);
  }
  if (ok) return db;
  error = "cannot open " + path + ": " + sqlite3_errmsg(db);
  sqlite3_close_v2(db);
  return nullptr;
}

bool exec(sqlite3 *db, const char *sql) {
  return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

int64_t changes(sqlite3 *db) { return sqlite3_changes(db); }

int64_t last_insert_id(sqlite3 *db) { return sqlite3_last_insert_rowid(db); }

Transaction::Transaction(sqlite3 *db) {
  if (db != nullptr && exec(db, "BEGIN")) m_db = db;
}

Transaction::~Transaction() {
  if (m_db != nullptr) exec(m_db, "ROLLBACK");
}

bool Transaction::commit() {
  if (m_db == nullptr || !exec(m_db, "COMMIT")) return false;
  m_db = nullptr;
  return true;
}

void Transaction::rollback() {
  if (m_db != nullptr) exec(m_db, "ROLLBACK");
  m_db = nullptr;
}

Stmt::Stmt(sqlite3 *db, const char *sql) {
  if (db == nullptr ||
      sqlite3_prepare_v2(db, sql, -1, &m_stmt, nullptr) != SQLITE_OK) {
    m_stmt = nullptr;
  }
}

Stmt::~Stmt() { sqlite3_finalize(m_stmt); }

Stmt &Stmt::text(int index, const std::string &value) {
  sqlite3_bind_text(m_stmt, index, value.data(), static_cast<int>(value.size()),
                    SQLITE_STATIC);
  return *this;
}

Stmt &Stmt::integer(int index, int64_t value) {
  sqlite3_bind_int64(m_stmt, index, value);
  return *this;
}

Stmt &Stmt::blob(int index, const void *data, size_t size) {
  sqlite3_bind_blob(m_stmt, index, data, static_cast<int>(size), SQLITE_STATIC);
  return *this;
}

void Stmt::reset() {
  sqlite3_reset(m_stmt);
  sqlite3_clear_bindings(m_stmt);
  m_failed = false;
}

bool Stmt::row() {
  const int result = sqlite3_step(m_stmt);
  m_failed = result != SQLITE_ROW && result != SQLITE_DONE;
  return result == SQLITE_ROW;
}

bool Stmt::done() {
  const int result = sqlite3_step(m_stmt);
  m_failed = result != SQLITE_ROW && result != SQLITE_DONE;
  return result == SQLITE_DONE;
}

std::string Stmt::column_text(int index) {
  const unsigned char *s = sqlite3_column_text(m_stmt, index);
  return s == nullptr ? std::string()
                      : std::string(reinterpret_cast<const char *>(s),
                                    sqlite3_column_bytes(m_stmt, index));
}

int64_t Stmt::column_integer(int index) {
  return sqlite3_column_int64(m_stmt, index);
}

int Stmt::column_count() { return sqlite3_column_count(m_stmt); }

std::string Stmt::column_name(int index) {
  const char *name = sqlite3_column_name(m_stmt, index);
  return name != nullptr ? name : "";
}

bool Stmt::column_is_null(int index) {
  return sqlite3_column_type(m_stmt, index) == SQLITE_NULL;
}

const void *Stmt::column_blob(int index) {
  return sqlite3_column_blob(m_stmt, index);
}

size_t Stmt::column_bytes(int index) {
  return static_cast<size_t>(sqlite3_column_bytes(m_stmt, index));
}

int64_t file_version(sqlite3 *db) {
  Stmt version(db, "PRAGMA user_version");
  return version && version.row() ? version.column_integer(0) : -1;
}

int64_t stable_memory_bytes() {
  return static_cast<int64_t>(IC_API::get_stable_size() * 65536);
}

int64_t file_bytes(sqlite3 *db) {
  Stmt size(
      db,
      "SELECT page_count * page_size FROM pragma_page_count, pragma_page_size");
  return size && size.row() ? size.column_integer(0) : -1;
}

} // namespace db
