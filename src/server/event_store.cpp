/**
 * @file event_store.cpp
 * SQLite3 WAL center event database implementation.
 */

#include "event_store.h"

#include <cstring>

namespace edgeguard {

EventStore::~EventStore() { Close(); }

bool EventStore::Open(const std::string &db_path) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (db_ != nullptr) {
    sqlite3_close(db_);
    db_ = nullptr;
  }
  if (sqlite3_open(db_path.c_str(), &db_) != SQLITE_OK) {
    return false;
  }
  sqlite3_busy_timeout(db_, 2000);
  const char *pragmas =
      "PRAGMA journal_mode=WAL;"
      "PRAGMA synchronous=NORMAL;"
      "CREATE TABLE IF NOT EXISTS alert_events ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  event_id INTEGER UNIQUE NOT NULL,"
      "  device_id INTEGER NOT NULL,"
      "  device_name TEXT NOT NULL,"
      "  created_ms INTEGER NOT NULL,"
      "  alert_type INTEGER NOT NULL,"
      "  pitch_cdeg INTEGER NOT NULL,"
      "  roll_cdeg INTEGER NOT NULL,"
      "  threshold_cdeg INTEGER NOT NULL,"
      "  status TEXT NOT NULL DEFAULT 'PENDING',"
      "  operator_note TEXT NOT NULL DEFAULT '',"
      "  wave_blob BLOB,"
      "  jpeg_blob BLOB"
      ");"
      "CREATE INDEX IF NOT EXISTS idx_events_created ON alert_events(created_ms DESC);";
  char *err = nullptr;
  int rc = sqlite3_exec(db_, pragmas, nullptr, nullptr, &err);
  if (err != nullptr) sqlite3_free(err);
  return rc == SQLITE_OK;
}

void EventStore::Close() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (db_ != nullptr) {
    sqlite3_close(db_);
    db_ = nullptr;
  }
}

bool EventStore::InsertAlert(uint64_t event_id, uint32_t device_id, const std::string &device_name, int64_t created_ms,
                             int alert_type, int32_t pitch_cdeg, int32_t roll_cdeg, int32_t threshold_cdeg,
                             const std::vector<int16_t> &wave, const std::vector<uint8_t> &jpeg) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (db_ == nullptr) return false;
  const char *sql =
      "INSERT OR REPLACE INTO alert_events "
      "(event_id, device_id, device_name, created_ms, alert_type, pitch_cdeg, roll_cdeg, threshold_cdeg, status, "
      "operator_note, wave_blob, jpeg_blob) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'PENDING', '', ?, ?);";
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
  sqlite3_bind_int64(st, 1, static_cast<sqlite3_int64>(event_id));
  sqlite3_bind_int(st, 2, static_cast<int>(device_id));
  sqlite3_bind_text(st, 3, device_name.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 4, static_cast<sqlite3_int64>(created_ms));
  sqlite3_bind_int(st, 5, alert_type);
  sqlite3_bind_int(st, 6, pitch_cdeg);
  sqlite3_bind_int(st, 7, roll_cdeg);
  sqlite3_bind_int(st, 8, threshold_cdeg);
  if (!wave.empty()) {
    sqlite3_bind_blob(st, 9, wave.data(), static_cast<int>(wave.size() * sizeof(int16_t)), SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(st, 9);
  }
  if (!jpeg.empty()) {
    sqlite3_bind_blob(st, 10, jpeg.data(), static_cast<int>(jpeg.size()), SQLITE_TRANSIENT);
  } else {
    sqlite3_bind_null(st, 10);
  }
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  return rc == SQLITE_DONE;
}

bool EventStore::MarkResolved(uint64_t event_id, const std::string &note) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (db_ == nullptr) return false;
  const char *sql = "UPDATE alert_events SET status='RESOLVED', operator_note=? WHERE event_id=?;";
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
  sqlite3_bind_text(st, 1, note.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(st, 2, static_cast<sqlite3_int64>(event_id));
  int rc = sqlite3_step(st);
  sqlite3_finalize(st);
  return rc == SQLITE_DONE;
}

int EventStore::CountEvents() {
  std::lock_guard<std::mutex> lock(mtx_);
  if (db_ == nullptr) return 0;
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db_, "SELECT COUNT(*) FROM alert_events;", -1, &st, nullptr) != SQLITE_OK) return 0;
  int cnt = 0;
  if (sqlite3_step(st) == SQLITE_ROW) cnt = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return cnt;
}

std::vector<StoredEventRow> EventStore::QueryPage(int offset, int limit) {
  std::lock_guard<std::mutex> lock(mtx_);
  std::vector<StoredEventRow> rows;
  if (db_ == nullptr) return rows;
  const char *sql =
      "SELECT id, event_id, device_id, device_name, created_ms, alert_type, pitch_cdeg, roll_cdeg, threshold_cdeg, "
      "status, operator_note FROM alert_events ORDER BY created_ms DESC, id DESC LIMIT ? OFFSET ?;";
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return rows;
  sqlite3_bind_int(st, 1, limit);
  sqlite3_bind_int(st, 2, offset);
  while (sqlite3_step(st) == SQLITE_ROW) {
    StoredEventRow r;
    r.id = sqlite3_column_int64(st, 0);
    r.event_id = static_cast<uint64_t>(sqlite3_column_int64(st, 1));
    r.device_id = static_cast<uint32_t>(sqlite3_column_int(st, 2));
    r.device_name = reinterpret_cast<const char *>(sqlite3_column_text(st, 3));
    r.created_ms = sqlite3_column_int64(st, 4);
    r.alert_type = sqlite3_column_int(st, 5);
    r.pitch_cdeg = sqlite3_column_int(st, 6);
    r.roll_cdeg = sqlite3_column_int(st, 7);
    r.threshold_cdeg = sqlite3_column_int(st, 8);
    r.status = reinterpret_cast<const char *>(sqlite3_column_text(st, 9));
    r.operator_note = reinterpret_cast<const char *>(sqlite3_column_text(st, 10));
    rows.push_back(std::move(r));
  }
  sqlite3_finalize(st);
  return rows;
}

bool EventStore::LoadEventDetail(uint64_t event_id, StoredEventRow &out) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (db_ == nullptr) return false;
  const char *sql =
      "SELECT id, event_id, device_id, device_name, created_ms, alert_type, pitch_cdeg, roll_cdeg, threshold_cdeg, "
      "status, operator_note, wave_blob, jpeg_blob FROM alert_events WHERE event_id=?;";
  sqlite3_stmt *st = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &st, nullptr) != SQLITE_OK) return false;
  sqlite3_bind_int64(st, 1, static_cast<sqlite3_int64>(event_id));
  bool ok = false;
  if (sqlite3_step(st) == SQLITE_ROW) {
    out.id = sqlite3_column_int64(st, 0);
    out.event_id = static_cast<uint64_t>(sqlite3_column_int64(st, 1));
    out.device_id = static_cast<uint32_t>(sqlite3_column_int(st, 2));
    out.device_name = reinterpret_cast<const char *>(sqlite3_column_text(st, 3));
    out.created_ms = sqlite3_column_int64(st, 4);
    out.alert_type = sqlite3_column_int(st, 5);
    out.pitch_cdeg = sqlite3_column_int(st, 6);
    out.roll_cdeg = sqlite3_column_int(st, 7);
    out.threshold_cdeg = sqlite3_column_int(st, 8);
    out.status = reinterpret_cast<const char *>(sqlite3_column_text(st, 9));
    out.operator_note = reinterpret_cast<const char *>(sqlite3_column_text(st, 10));
    const void *wb = sqlite3_column_blob(st, 11);
    int wlen = sqlite3_column_bytes(st, 11);
    out.pitch_wave_cdeg.clear();
    if (wb != nullptr && wlen > 0) {
      size_t cnt = static_cast<size_t>(wlen) / sizeof(int16_t);
      out.pitch_wave_cdeg.resize(cnt);
      std::memcpy(out.pitch_wave_cdeg.data(), wb, cnt * sizeof(int16_t));
    }
    const void *jb = sqlite3_column_blob(st, 12);
    int jlen = sqlite3_column_bytes(st, 12);
    out.jpeg_data.clear();
    if (jb != nullptr && jlen > 0) {
      const auto *jp = static_cast<const uint8_t *>(jb);
      out.jpeg_data.assign(jp, jp + jlen);
    }
    ok = true;
  }
  sqlite3_finalize(st);
  return ok;
}

}  // namespace edgeguard
