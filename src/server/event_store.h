/**
 * @file event_store.h
 * Thread-safe SQLite3 (WAL mode) center event store for anomaly alerts, snapshots,
 * attitude waveforms, and operator disposition status.
 */

#ifndef EDGEGUARD_SERVER_EVENT_STORE_H_
#define EDGEGUARD_SERVER_EVENT_STORE_H_

#include <sqlite3.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace edgeguard {

struct StoredEventRow {
  int64_t id{0};
  uint64_t event_id{0};
  uint32_t device_id{0};
  std::string device_name;
  int64_t created_ms{0};
  int alert_type{1};
  int32_t pitch_cdeg{0};
  int32_t roll_cdeg{0};
  int32_t threshold_cdeg{4500};
  std::string status{"PENDING"};
  std::string operator_note;
  std::vector<int16_t> pitch_wave_cdeg;
  std::vector<uint8_t> jpeg_data;
};

class EventStore {
 public:
  EventStore() = default;
  ~EventStore();

  EventStore(const EventStore &) = delete;
  EventStore &operator=(const EventStore &) = delete;

  bool Open(const std::string &db_path);
  void Close();

  bool InsertAlert(uint64_t event_id, uint32_t device_id, const std::string &device_name, int64_t created_ms,
                   int alert_type, int32_t pitch_cdeg, int32_t roll_cdeg, int32_t threshold_cdeg,
                   const std::vector<int16_t> &wave, const std::vector<uint8_t> &jpeg);

  bool MarkResolved(uint64_t event_id, const std::string &note);

  int CountEvents();
  std::vector<StoredEventRow> QueryPage(int offset, int limit);
  bool LoadEventDetail(uint64_t event_id, StoredEventRow &out);

 private:
  std::mutex mtx_;
  sqlite3 *db_{nullptr};
};

}  // namespace edgeguard

#endif  // EDGEGUARD_SERVER_EVENT_STORE_H_
