#ifndef EDGEGUARD_CONSOLE_EVENT_TABLE_MODEL_H_
#define EDGEGUARD_CONSOLE_EVENT_TABLE_MODEL_H_

#include <QAbstractTableModel>
#include <QObject>
#include <QVector>

#include <vector>

#include "event_store.h"

Q_DECLARE_METATYPE(std::vector<edgeguard::StoredEventRow>)
Q_DECLARE_METATYPE(edgeguard::StoredEventRow)

namespace edgeguard {

// Runs SQLite3 queries strictly in a dedicated worker QThread (never blocks UI!)
class DbWorker : public QObject {
  Q_OBJECT
 public:
  explicit DbWorker(QString db_path, QObject *parent = nullptr);

 public slots:
  void initDb();
  void queryPage(int offset, int limit, bool reset);
  void loadDetail(uint64_t event_id);

 signals:
  void pageLoaded(int total_count, const std::vector<edgeguard::StoredEventRow> &rows, bool reset);
  void detailLoaded(const edgeguard::StoredEventRow &row);

 private:
  QString db_path_;
  EventStore store_;
};

// Custom QAbstractTableModel with paginated lazy loading (canFetchMore / fetchMore)
class EventTableModel : public QAbstractTableModel {
  Q_OBJECT
 public:
  explicit EventTableModel(QObject *parent = nullptr);

  int rowCount(const QModelIndex &parent = QModelIndex()) const override;
  int columnCount(const QModelIndex &parent = QModelIndex()) const override;
  QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
  QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

  bool canFetchMore(const QModelIndex &parent) const override;
  void fetchMore(const QModelIndex &parent) override;

  void requestRefresh();
  uint64_t eventIdAt(int row) const;
  int totalDbCount() const noexcept { return total_count_; }

 public slots:
  void onPageLoaded(int total_count, const std::vector<edgeguard::StoredEventRow> &rows, bool reset);

 signals:
  void requestQueryPage(int offset, int limit, bool reset);

 private:
  static constexpr int kPageSize = 25;
  std::vector<StoredEventRow> rows_;
  int total_count_{0};
  bool fetching_{false};
};

}  // namespace edgeguard

#endif  // EDGEGUARD_CONSOLE_EVENT_TABLE_MODEL_H_
