#pragma once

#include "sync/PimRecord.h"
#include <QJsonObject>
#include <QMap>
#include <optional>

namespace recovery {
struct Item {
    QString path, label, unit;
    QByteArray hash;
    std::optional<frondSync::PimRecord> record;
    bool palm{}, document{};
    uint32_t creator{}, type{};
};
struct Copy {
    QString folder, date, identity, os, model;
    QMap<QString, Item> items;
    QString device;
    QStringList omissions;
};
void palmRecords(Copy&, Item&, const frondSync::PalmDb&, bool showDeleted);
Copy open(const QString& folder);
QString change(const Item* source, const Item* target);
QByteArray contents(const QString& folder, const Item& item);
}
namespace portable {
QString recover(const QString& root, const QString& name, const recovery::Copy& source, const QStringList& keys, qint64& id);
}
