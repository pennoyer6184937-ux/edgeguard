#include "event_table_model.h"

#include <QColor>
#include <QDateTime>

namespace edgeguard {

DbWorker::DbWorker(QString db_path, QObject *parent) : QObject(parent), db_path_(std::move(db_path)) {}

void DbWorker::initDb() {
  store_.Open(db_path_.toStdString());
}

void DbWorker::queryPage(int offset, int limit, bool reset) {
  int total = store_.CountEvents();
  auto rows = store_.QueryPage(offset, limit);
  emit pageLoaded(total, rows, reset);
}

void DbWorker::loadDetail(uint64_t event_id) {
  StoredEventRow row;
  if (store_.LoadEventDetail(event_id, row)) {
    emit detailLoaded(row);
  }
}

EventTableModel::EventTableModel(QObject *parent) : QAbstractTableModel(parent) {}

int EventTableModel::rowCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

int EventTableModel::columnCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : 7;
}

QVariant EventTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
  static const char *headers[] = {"事件ID", "设备", "触发时间", "类型", "峰值姿态", "处置状态", "备注"};
  return (section >= 0 && section < 7) ? QString::fromUtf8(headers[section]) : QVariant{};
}

QVariant EventTableModel::data(const QModelIndex &index, int role) const {
  if (!index.isValid() || index.row() < 0 || static_cast<size_t>(index.row()) >= rows_.size()) return {};
  const auto &r = rows_[static_cast<size_t>(index.row())];
  if (role == Qt::DisplayRole) {
    switch (index.column()) {
      case 0: return QString("#%1").arg(r.event_id);
      case 1: return QString("%1 (%2)").arg(QString::fromStdString(r.device_name)).arg(r.device_id);
      case 2: return QDateTime::fromMSecsSinceEpoch(r.created_ms).toString("MM-dd HH:mm:ss");
      case 3: return r.alert_type == 1 ? "倾倒告警" : (r.alert_type == 2 ? "冲击告警" : "远程抓拍");
      case 4: return QString("P:%1° / R:%2°").arg(r.pitch_cdeg / 100.0, 0, 'f', 1).arg(r.roll_cdeg / 100.0, 0, 'f', 1);
      case 5: return QString::fromStdString(r.status);
      case 6: return QString::fromStdString(r.operator_note);
      default: return {};
    }
  }
  if (role == Qt::ForegroundRole && index.column() == 5) {
    return (r.status == "RESOLVED") ? QColor("#22c55e") : QColor("#f87171");
  }
  return {};
}

bool EventTableModel::canFetchMore(const QModelIndex &parent) const {
  if (parent.isValid() || fetching_) return false;
  return static_cast<int>(rows_.size()) < total_count_;
}

void EventTableModel::fetchMore(const QModelIndex &parent) {
  if (parent.isValid() || fetching_) return;
  fetching_ = true;
  emit requestQueryPage(static_cast<int>(rows_.size()), kPageSize, false);
}

void EventTableModel::requestRefresh() {
  if (fetching_) return;
  fetching_ = true;
  emit requestQueryPage(0, kPageSize, true);
}

uint64_t EventTableModel::eventIdAt(int row) const {
  if (row < 0 || static_cast<size_t>(row) >= rows_.size()) return 0;
  return rows_[static_cast<size_t>(row)].event_id;
}

void EventTableModel::onPageLoaded(int total_count, const std::vector<StoredEventRow> &rows, bool reset) {
  total_count_ = total_count;
  if (reset) {
    beginResetModel();
    rows_ = rows;
    endResetModel();
  } else if (!rows.empty()) {
    int first = static_cast<int>(rows_.size());
    int last = first + static_cast<int>(rows.size()) - 1;
    beginInsertRows(QModelIndex(), first, last);
    rows_.insert(rows_.end(), rows.begin(), rows.end());
    endInsertRows();
  }
  fetching_ = false;
}

}  // namespace edgeguard
