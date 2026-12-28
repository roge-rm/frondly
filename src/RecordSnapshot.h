#pragma once
#include <QJsonObject>
#include "sync/PimRecord.h"

namespace frondSync {
inline QJsonObject dataOf(const PimRecord& record) {
    QJsonObject fields;
    QJsonObject extras;
    for (const auto& [key, value] : record.fields)
        fields.insert(QString::fromStdString(key), QString::fromStdString(value));
    for (const auto& [key, value] : record.extras) {
        const auto* data = reinterpret_cast<const char*>(value.data());
        extras.insert(QString::fromStdString(key), QString::fromLatin1(QByteArray(data, qsizetype(value.size())).toBase64()));
    }
    return {{"fields", fields}, {"extras", extras}, {"category", QString::fromStdString(record.category)},
            {"secret", record.secret}, {"archived", record.archived}, {"deleted", record.deleted}};
}

inline PimRecord recordOf(PimKind kind, const QJsonObject& value) {
    PimRecord record;
    record.kind = kind;
    record.category = value.value("category").toString().toStdString();
    record.secret = value.value("secret").toBool();
    record.archived = value.value("archived").toBool();
    record.deleted = value.value("deleted").toBool();
    const auto fields = value.value("fields").toObject();
    for (auto it = fields.begin(); it != fields.end(); ++it)
        record.fields.emplace(it.key().toStdString(), it.value().toString().toStdString());
    const auto extras = value.value("extras").toObject();
    for (auto it = extras.begin(); it != extras.end(); ++it) {
        const auto decoded = QByteArray::fromBase64(it.value().toString().toLatin1());
        record.extras.emplace(it.key().toStdString(), frondSync::Bytes(decoded.begin(), decoded.end()));
    }
    return record;
}

}
