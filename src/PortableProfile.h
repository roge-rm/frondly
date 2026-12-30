#pragma once

#include <QStringList>

namespace portable {
bool needsUpgrade(const QString& root);
QString exportProfile(QString root, qint64 id, QString parent, bool includeBackups, QString& destination,
                      QStringList dated = {});
QString importProfile(QString root, QString source, QString newName, qint64& id);
bool paused(QString root, qint64 id);
QString resume(QString root, qint64 id);
}
