#pragma once

#include <QString>
#include <QStringList>

class QWidget;

namespace BackupPolicy {
void configure(QWidget* parent, const QString& root, const QString& id);
QString folder(const QString& root, const QString& id);
// A nonempty destination requires a verified backup before writes. Storage errors throw.
bool enabled(const QString& root, const QString& id);
QString due(const QString& root, const QString& id, const QString& identity);
void completed(const QString& root, const QString& id, const QString& identity);
void synced(const QString& root, const QString& id);

struct Settings {
    QString parent;
    int every{}, days{}, keep{}, expire{};
};
void save(const QString& root, const QString& id, const Settings& settings);
bool pruneConfirmed(const QString& folder, const QString& id, int keep, int expire, const QStringList& names);
QStringList candidates(const QString& folder, const QString& id, int keep, int expire);
}
