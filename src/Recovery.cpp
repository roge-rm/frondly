#include "Recovery.h"
#include "Rescue.h"
#include "sync/PimSync.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>

namespace recovery {
using namespace frondSync;
namespace {
void check(bool ok) {
    if (!ok) throw std::runtime_error("Cannot read this dated backup. Check the inventory and files.");
}
QByteArray hash(const QByteArray& data) {
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}
QByteArray read(const QString& path) {
    QFile file(path);
    check(file.open(QIODevice::ReadOnly) && file.size() <= 256 * 1024 * 1024);
    auto bytes = file.readAll();
    check(file.error() == QFile::NoError && bytes.size() == file.size());
    return bytes;
}
void add(Copy& copy, const QString& key, const Item& item) {
    check(!copy.items.contains(key));
    copy.items.insert(key, item);
}
void record(Copy& copy, const Item& parent, const QString& key, const PimRecord& pim, const QByteArray& bytes) {
    QStringList fields;
    fields << QString::fromStdString(pim.category);
    for (const auto& [name, value] : pim.fields) fields << QString::fromStdString(value);
    Item item;
    item.path = parent.path;
    item.label = key + (pim.secret ? " (private) " : " ") + fields.join(' ').simplified();
    item.hash = hash(bytes);
    if (pim.deleted || pim.archived) item.unit = "Deleted or archived";
    else {
        item.unit = "Record";
        item.record = pim;
    }
    add(copy, key, item);
}
void desktop(Copy& copy, const Item& parent, PimKind kind) {
    const auto doc = QJsonDocument::fromJson(contents(copy.folder, parent));
    check(doc.isArray());
    for (const auto row : doc.array()) {
        const auto obj = row.toObject();
        const auto id = obj["id"].toInteger();
        check(id > 0 && obj["fields"].isObject() && obj["extrasBase64"].isObject());
        PimRecord pim;
        pim.kind = kind;
        pim.category = obj["category"].toString().toStdString();
        pim.secret = obj["secret"].toBool();
        pim.archived = obj["archived"].toBool();
        pim.deleted = obj["deleted"].toBool();
        const auto fields = obj["fields"].toObject(), extras = obj["extrasBase64"].toObject();
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            check(it.value().isString());
            pim.fields[it.key().toStdString()] = it.value().toString().toStdString();
        }
        for (auto it = extras.begin(); it != extras.end(); ++it) {
            auto decoded = QByteArray::fromBase64Encoding(it.value().toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            check(it.value().isString() && bool(decoded));
            pim.extras[it.key().toStdString()] = Bytes(decoded.decoded.begin(), decoded.decoded.end());
        }
        record(copy, parent, parent.label + " #" + QString::number(id), pim, QJsonDocument(obj).toJson());
    }
}
}
void palmRecords(Copy& copy, Item& item, const PalmDb& db, bool showDeleted) {
    std::string error;

    item.creator = db.creator;
    item.type = db.type;
    DbInfo info;
    info.name = db.name;
    info.creator = db.creator;
    info.type = db.type;
    const auto kinds = SelectPalmPimDatabases({info});
    if (kinds.empty() || db.Resource()) {
        const bool app = db.Resource() && db.type == FourCc("appl");
        const bool compatible = app && std::any_of(db.records.begin(), db.records.end(), [](const auto& r) {
            return r.type == FourCc("code") && r.id == 1 && !r.data.empty();
        });
        item.palm = (compatible || (!db.Resource() && db.type == FourCc("DATA"))) &&
                    !(db.attributes & ~(dbBackup | dbResource | dbOkToInstallNewer)) && !copy.model.isEmpty();
        item.unit = !item.palm ? "Incompatible" : app ? "Palm application" : "Palm database";
        return;
    }
    item.unit = "Individual records";
    for (const auto& r : db.records) {
        if (r.attributes & recDeleted) {
            if (showDeleted) copy.omissions << "Deleted #" + QString::number(r.uid);
            continue;
        }
        const auto key = item.label + " #" + QString::number(r.uid);
        PimRecord pim;
        pim.kind = kinds.front().kind;
        if (!DecodePalmPim(pim.kind, kinds.front().format, r.data, pim, error)) {
            Item raw;
            raw.label = key;
            raw.unit = "Incompatible";
            raw.hash = hash(QByteArray(reinterpret_cast<const char*>(r.data.data()), r.data.size()));
            add(copy, key, raw);
            continue;
        }
        pim.secret = r.attributes & recSecret;
        const auto offset = 2 + (r.attributes & recCategoryMask) * 16;
        if ((r.attributes & recCategoryMask) && db.appInfo.size() >= size_t(offset + 16)) {
            const auto start = db.appInfo.begin() + offset;
            pim.category = PalmPimText(Bytes(start, std::find(start, start + 16, 0)));
        }
        QByteArray data(reinterpret_cast<const char*>(r.data.data()), r.data.size());
        data.append(char(r.attributes & (recSecret | recCategoryMask)));
        record(copy, item, key, pim, data + QByteArray::fromStdString(pim.category));
    }
}
QByteArray contents(const QString& folder, const Item& item) {
    auto bytes = read(folder + "/" + item.path);
    check(hash(bytes) == item.hash);
    return bytes;
}
Copy open(const QString& folder) {
    check(VerifyBackup(folder) || VerifyPartialBackup(folder));
    const auto doc = QJsonDocument::fromJson(read(folder + "/Inventory.json")).object();
    Copy copy{folder, doc["created"].toString(), doc["identity"].toString(), doc["os"].toString(), doc["model"].toString(), {}, doc["deviceId"].toString(), {}};
    for (const auto value : doc["errors"].toArray()) copy.omissions << value.toString();
    if (folder.endsWith(".partial") && copy.omissions.empty()) copy.omissions << "Incomplete backup";
    for (const auto value : doc["files"].toArray()) {
        const auto row = value.toObject();
        Item item;
        item.path = row["path"].toString();
        item.label = row["source"].toString();
        item.hash = row["sha256"].toString().toLatin1();
        item.unit = "Original only";
        PimKind kind;
        if (row.contains("creator")) {
            const auto bytes = contents(copy.folder, item);
            PalmDb db;
            std::string error;
            check(PalmDb::Read(Bytes(bytes.begin(), bytes.end()), db, error) &&
                  QString::fromLatin1(db.name.c_str()) == item.label);
            palmRecords(copy, item, db, false);
        }
        else if (item.label.startsWith("Desktop-") && item.label.endsWith(".json") &&
                 ParsePimKind(item.label.mid(8, item.label.size() - 13).toStdString(), kind)) {
            item.unit = "Individual records";
            desktop(copy, item, kind);
        } else if (item.label.startsWith("\\My Documents\\", Qt::CaseInsensitive)) {
            item.document = true;
            item.unit = "File";
        } else if (item.label.endsWith(".txt") && row.contains("records")) {
            item.label += " " + QString::fromUtf8(contents(folder, item)).simplified();
        }
        add(copy, row["source"].toString(), item);
    }
    return copy;
}
QString change(const Item* source, const Item* target) {
    if (!source) return "Target only (would delete)";
    if (!source->record && !source->document && !source->palm && source->unit != "Individual records") return source->unit;
    if (!target) return "Add";
    return source->hash == target->hash ? "Same" : "Replace";
}
}
