#pragma once
#include "sync/PimRecord.h"
#include <QStringList>
#include <optional>

namespace legacy {
struct Row {
    QString path, format, status;
    QByteArray digest;
    std::optional<frondSync::PimRecord> record;
    bool document{}, selected{};
    QString series;
    quint32 modified{};
};
std::vector<frondSync::PimRecord> profileRecords(const QString& folder, QByteArray& digest);
QList<Row> scan(const QStringList& paths);
QString save(const QString& root, QString name, const QList<Row>& rows, qint64& id);
}
