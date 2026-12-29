#include "Rescue.h"
#include "HandheldCheck.h"
#include "PalmRestore.h"
#include "sync/SyncManager.h"

#include "sync/SyncStore.h"
#include "sync/PwiNote.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QDir>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QRegularExpression>

namespace frondSync {
namespace {
QString digest(const QString& path) {
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file) || file.error() != QFileDevice::NoError) return {};
    return QString::fromLatin1(hash.result().toHex());
}

bool verify(const QString& folder, const QString& state) {
    QDir dir(folder);
    QFile input(dir.filePath("Inventory.json"));
    if (QFileInfo(folder).isSymLink() || QFileInfo(input).isSymLink() || !input.open(QIODevice::ReadOnly)) return false;
    const auto doc = QJsonDocument::fromJson(input.readAll()).object();
    if (doc["version"].toInt() != 1 || doc["state"] != state || !doc["files"].isArray() ||
        !doc["errors"].isArray() || (state != "partial" && !doc["errors"].toArray().empty()) ||
        doc["count"].toInteger(-1) != doc["files"].toArray().size()) return false;
    const auto inventory = dir.filePath("Inventory.txt");
    if (QFileInfo(inventory).isSymLink() || !QFileInfo(inventory).isFile()) return false;
    const auto checksum = digest(inventory);
    if (checksum.isEmpty() || checksum != doc["inventorySha256"].toString()) return false;
    QSet<QString> names;
    for (const auto item : doc["files"].toArray()) {
        const auto row = item.toObject();
        const auto path = row["path"].toString();
        static const QRegularExpression safe("^[0-9]+-[a-zA-Z0-9._ -]+\\z");
        if (!safe.match(path).hasMatch() || names.contains(path.toCaseFolded())) return false;
        names.insert(path.toCaseFolded());
        const QFileInfo info(dir.filePath(path));
        if (!info.isFile() || info.isSymLink() || info.size() != row["size"].toInteger(-1) ||
            row["sha256"].toString().size() != 64 || digest(info.filePath()) != row["sha256"].toString()) return false;
    }
    for (const auto& entry : dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        if (entry.isSymLink() || !entry.isFile()) return false;
        const auto name = entry.fileName();
        if (name == "Inventory.txt" || name == "Inventory.json" || (name == ".keep" && !entry.size())) continue;
        if (!names.remove(name.toCaseFolded())) return false;
    }
    return names.empty();
}

struct Copy {
    explicit Copy(const BackupSource& source) : required(source.required) {
        manifest = {{"version", 1}, {"deviceId", QString::fromStdString(source.deviceId)},
                    {"identity", QString::fromStdString(source.identity)}, {"os", QString::fromStdString(source.os)},
                    {"created", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    }
    bool required;
    QStringList inventory;
    QString folder;
    QJsonObject manifest;
    QJsonArray files, errors;

    void report(const QString& state) {
        QSaveFile file(folder + "/Inventory.txt");
        const auto title = state == "complete" ? "Complete" : state == "partial" ? "Partial" : "Interrupted or in progress";
        const auto text = (QString(title) + "\n" + inventory.join('\n') + "\n").toUtf8();
        if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit())
            throw std::runtime_error("Cannot save the inventory in " + folder.toStdString());
        manifest["state"] = state;
        manifest["files"] = files;
        manifest["errors"] = errors;
        manifest["count"] = files.size();
        manifest["inventorySha256"] = QString::fromLatin1(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
        const auto data = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
        QSaveFile json(folder + "/Inventory.json");
        if (!json.open(QIODevice::WriteOnly) || json.write(data) != data.size() || !json.commit())
            throw std::runtime_error("Cannot save the backup details in " + folder.toStdString());
    }

    void begin(const RescueDestination& choose, const std::function<bool()>& alive) {
        const auto parent = choose(inventory.join('\n').toStdString(), alive);
        if (parent.empty()) throw std::runtime_error("Read-only connection cancelled.");
        const auto dest = QDir(QString::fromStdString(parent)).canonicalPath();
        const auto root = QDir(QString::fromStdString(SyncManager::Get().Root())).canonicalPath();
        if (dest.isEmpty()) throw std::runtime_error("The backup folder is unavailable.");
        if (!root.isEmpty()) {
            const auto relative = QDir(root).relativeFilePath(dest);
            if (QDir::isRelativePath(relative) && relative != ".." && !relative.startsWith("../"))
                throw std::runtime_error("Choose a backup folder outside the sync profiles.");
        }
        const auto stamp = QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss");
        QTemporaryDir dir(QDir(dest).filePath("Frondly-" + stamp + "-XXXXXX.partial"));
        if (!dir.isValid()) throw std::runtime_error("Cannot create a new backup folder.");
        folder = dir.path();
        report("pending");
        dir.setAutoRemove(false);
    }

    void finishItem(int index, QSaveFile& file, QString why, const QString& original, const QByteArray& hash,
                    int records = -1, const PalmDb* db = nullptr) {
        if (why.isEmpty() && !file.commit()) why = file.errorString();
        if (why.isEmpty()) {
            const QFileInfo info(file.fileName());
            QJsonObject row{{"path", info.fileName()}, {"source", original}, {"size", info.size()},
                            {"sha256", QString::fromLatin1(hash.toHex())}};
            if (records >= 0) row["records"] = records;
            if (db) {
                row["creator"] = QString::number(db->creator, 16);
                row["type"] = QString::number(db->type, 16);
            }
            files.append(row);
            inventory[index] += " -> " + info.fileName();
        } else {
            inventory[index] += " (not saved: " + why + ")";
            errors.append(inventory[index]);
        }
        report("pending");
    }

    QString path(int index, QString name) const {
        name.replace(QRegularExpression("[^a-zA-Z0-9._ -]"), "_");
        return folder + "/" + QString::number(index) + "-" + name.right(150);
    }

    void save(const QString& name, const QByteArray& bytes, int records) {
        const int index = inventory.size();
        inventory << name;
        QSaveFile out(path(index, name));
        QString why;
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size()) why = out.errorString();
        finishItem(index, out, why, name, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256), records);
    }

    std::string finish() {
        if (errors.empty()) {
            if (!verify(folder, "pending")) throw std::runtime_error("Backup verification failed in " + folder.toStdString());
            report("complete");
            const auto dest = folder.chopped(8);
            if (!folder.endsWith(".partial") || !verify(folder, "complete") || !QDir().rename(folder, dest))
                throw std::runtime_error("Cannot finish the backup in " + folder.toStdString());
            folder = dest;
        } else {
            report("partial");
            if (required) throw std::runtime_error("Backup incomplete. Sync paused. See " + folder.toStdString());
        }
        const auto summary = QString("Saved %1, skipped %2\n%3").arg(files.size()).arg(errors.size()).arg(folder).toStdString();
        if (!errors.empty()) {
            const auto check = CurrentHandheldCheck();
            if (check.leftOut) check.leftOut(summary, true);
        }
        return summary;
    }
};
struct Entry {
    QString path;
    quint64 size;
    bool directory;
};

bool collect(void* context, const uint16_t* name, size_t length, uint32_t attributes, uint64_t size) {
    const auto leaf = QString::fromUtf16(reinterpret_cast<const char16_t*>(name), length);
    if (leaf == "." || leaf == "..") return true;
    if (leaf.isEmpty() || leaf.contains('/') || leaf.contains('\\') || leaf.contains(QChar::Null)) return false;
    static_cast<QList<Entry>*>(context)->append({leaf, size, bool(attributes & 16)});
    return true;
}
}

bool VerifyBackup(const QString& folder) {
    return !folder.endsWith(".partial") && verify(folder, "complete");
}

bool VerifyPartialBackup(const QString& folder) {
    return folder.endsWith(".partial") && verify(folder, "partial");
}

std::string RescuePalm(const RescueDestination& choose, DlpClient& dlp, const std::vector<DbInfo>& list,
                       const ReadPalm& read, const BackupSource& source, const SysInfo& sys,
                       const RestorePlan& restore) {
    Copy copy(source);
    copy.manifest["model"] = QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(sys.product.data()),
                                                           sys.product.size()).toHex());
    copy.required |= !restore.folder.empty();
    DlpCardInfo card;
    copy.inventory << (dlp.ReadCardInfo(0, card) ? QString("Palm RAM, free space unknown")
        : QString("Palm RAM, %1 bytes free").arg(card.freeRam));
    copy.manifest["dependencies"] = "Restore Palm applications with their databases and any required libraries. ROM and cards excluded.";
    copy.inventory << QString("%1 databases. Expansion cards excluded.").arg(list.size());
    std::vector<int> items;
    for (const auto& db : list) {
        QString line = QString::fromLatin1(db.name.data(), db.name.size()).simplified();
        uint8_t handle{};
        OpenDbInfo info{};
        if (db.misc & 0x80) line += " (backup disabled)";
        else if (dlp.OpenDB(0, 0x90, db.name, handle)) line += " (cannot open)";
        else {
            const auto rc = dlp.ReadOpenDBInfo(handle, info);
            if (dlp.CloseDB(handle)) throw std::runtime_error("Cannot close the Palm database.");
            if (rc) line += " (cannot read count)";
            else {
                items.push_back(int(copy.inventory.size()));
                copy.inventory << line + QString(" (%1 records or resources)").arg(info.records);
                continue;
            }
        }
        copy.errors.append(line);
        items.push_back(-1);
        copy.inventory << line;
    }
    if (!dlp.LinkError().empty()) throw std::runtime_error(dlp.LinkError());
    copy.begin(choose, [&] { uint32_t time{}; return dlp.GetSysDateTime(time) >= 0; });
    for (size_t i = 0; i < list.size(); ++i) {
        if (items[i] < 0) continue;
        PalmDb db;
        Bytes bytes;
        std::string why;
        const auto name = QString::fromLatin1(list[i].name.c_str()) + ((list[i].attributes & dbResource) ? ".prc" : ".pdb");
        QSaveFile file(copy.path(items[i], name));
        if (!read(list[i], db, why) || !db.Write(bytes, &why)) {
            if (why.empty()) why = "Cannot read database";
        } else if (!file.open(QIODevice::WriteOnly) ||
                   file.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()) != qint64(bytes.size()))
            why = file.errorString().toStdString();
        const auto raw = QByteArrayView(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        copy.finishItem(items[i], file, QString::fromStdString(why), QString::fromLatin1(list[i].name.c_str()),
                        QCryptographicHash::hash(raw, QCryptographicHash::Sha256), int(db.records.size()), &db);
        if (!dlp.LinkError().empty()) throw std::runtime_error(dlp.LinkError());
    }
    auto result = copy.finish();
    if (restore.compare) restore.compare(copy.folder);
    if (!restore.folder.empty()) return RestorePalm(restore, copy.folder, dlp, sys, read);
    return result;
}

static void saveDesktop(Copy& copy, SyncProfile& profile) {
    for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos}) {
        std::string error;
        std::vector<PimRecord> records;
        if (!profile.ReadPimRecords(kind, true, records, error)) throw std::runtime_error(error);
        QJsonArray rows;
        for (const auto& record : records) {
            QJsonObject fields, extras;
            for (const auto& [key, value] : record.fields) fields[QString::fromStdString(key)] = QString::fromStdString(value);
            for (const auto& [key, value] : record.extras)
                extras[QString::fromStdString(key)] = QString::fromLatin1(QByteArray::fromRawData(
                    reinterpret_cast<const char*>(value.data()), value.size()).toBase64());
            rows.append(QJsonObject{{"id", qint64(record.id)}, {"revision", qint64(record.revision)},
                {"category", QString::fromStdString(record.category)}, {"secret", record.secret},
                {"deleted", record.deleted}, {"archived", record.archived}, {"fields", fields}, {"extrasBase64", extras}});
        }
        copy.save("Desktop-" + QString::fromLatin1(PimKindName(kind)) + ".json", QJsonDocument(rows).toJson(), rows.size());
    }
}

void backupDesktop(SyncProfile& profile, const QString& destination, const std::string& deviceId) {
    Copy copy({deviceId, "desktop-before-providers", "Frondly", true});
    copy.inventory << "Computer records before desktop sync.";
    copy.begin([&](const auto&, const auto&) { return destination.toStdString(); }, [] { return true; });
    saveDesktop(copy, profile);
    copy.finish();
}

std::string RescueDocuments(const RescueDestination& choose, FrondRapi* client, const BackupSource& source, SyncProfile* profile,
                            const RestorePlan& restore) {
    Copy copy(source);
    copy.manifest["dependencies"] = "Application data may need the original programs. Operating system, registry and cards excluded. A raw Outlook file needs the original software.";
    copy.inventory << "Documents and application data. Free space unknown. Live Outlook sync needs a partnership and may change records.";
    if (profile) copy.inventory << "Contacts, calendar, tasks and memos from the desktop profile before sync.";
    uint16_t path[260]{};
    const auto root = FrondRapiSpecialFolder(client, 5, path, 260)
        ? QString::fromUtf16(reinterpret_cast<const char16_t*>(path), 260).section(QChar::Null, 0, 0)
        : QString("\\My Documents");
    QStringList folders{root, "\\Application Data"};
    QList<QPair<int, Entry>> files;
    while (!folders.empty()) {
        const auto folder = folders.takeFirst();
        QList<Entry> entries;
        if (folder.size() > 257 || !FrondRapiList(client, (folder + "\\*").utf16(), collect, &entries)) {
            copy.inventory << folder.simplified() + " (cannot list)";
            copy.errors.append(copy.inventory.last());
            if (!FrondRapiConnected(client)) throw std::runtime_error("Disconnected while listing documents.");
            continue;
        }
        if (entries.empty()) copy.inventory << folder.simplified() + " (empty)";
        for (auto entry : entries) {
            entry.path = folder + "\\" + entry.path;
            if (entry.directory) folders << entry.path;
            else {
                files.append({int(copy.inventory.size()), entry});
                copy.inventory << entry.path.simplified() + QString(" (%1 bytes)").arg(entry.size);
            }
        }
    }
    if (!source.legacy) {
        const QString store = "\\pim.vol";
        QList<Entry> matches;
        bool readable = false;
        if (FrondRapiList(client, store.utf16(), collect, &matches) && matches.size() == 1 &&
            matches.first().path.compare("pim.vol", Qt::CaseInsensitive) == 0 && !matches.first().directory) {
            const auto handle = FrondRapiOpenFile(client, store.utf16());
            if (handle != UINT32_MAX) {
                if (!FrondRapiCloseFile(client, handle)) throw std::runtime_error("Cannot close the Outlook database.");
                files.append({int(copy.inventory.size()), {store, matches.first().size, false}});
                copy.inventory << "Raw Outlook database (pim.vol)";
                readable = true;
            }
        }
        if (!FrondRapiConnected(client)) throw std::runtime_error("Disconnected while checking Outlook.");
        if (!readable) copy.inventory << "Raw Outlook database unavailable";
        copy.manifest["outlook"] = readable ? "Raw file, consistency unknown" : "Handheld database unavailable";
    } else copy.manifest["outlook"] = "Handheld records require replication";
    copy.begin(choose, [&] { return FrondRapiReady(client); });
    if (profile) saveDesktop(copy, *profile);
    for (const auto& [index, entry] : files) {
        QSaveFile file(copy.path(index, entry.path.section('\\', -1)));
        QString why;
        QCryptographicHash hash(QCryptographicHash::Sha256);
        const auto handle = FrondRapiOpenFile(client, entry.path.utf16());
        if (handle == UINT32_MAX) why = "Cannot open";
        else {
            if (!file.open(QIODevice::WriteOnly)) why = file.errorString();
            quint64 left = entry.size;
            while (why.isEmpty() && left) {
                char data[16384];
                uint32_t got{};
                // Keep each infrared reply small enough for a single typical PPP frame.
                const auto request = uint32_t(std::min<quint64>(source.infrared ? 1024 : sizeof data, left));
                if (!FrondRapiRead(client, handle, data, request, &got) ||
                    !got || got > request) why = "Incomplete read";
                else if (file.write(data, got) != got) why = file.errorString();
                else {
                    hash.addData(QByteArrayView(data, got));
                    left -= got;
                }
            }
            char extra{};
            uint32_t got{};
            if (why.isEmpty() && (!FrondRapiRead(client, handle, &extra, 1, &got) || got))
                why = "Cannot confirm file size";
            if (!FrondRapiCloseFile(client, handle)) why = "Cannot close file";
        }
        copy.finishItem(index, file, why, entry.path, hash.result());
        if (entry.path.endsWith(".pwi", Qt::CaseInsensitive) && entry.size <= 16 * 1024 * 1024) {
            QFile original(file.fileName());
            if (original.open(QIODevice::ReadOnly)) {
                const auto bytes = original.readAll();
                if (const auto note = ReadTypedPwiNote(Bytes(bytes.begin(), bytes.end())))
                    copy.save(QFileInfo(original).fileName() + ".txt", QByteArray::fromStdString(note->text), 1);
            }
        }
        if (!FrondRapiConnected(client)) throw std::runtime_error("Disconnected while saving documents.");
    }
    auto result = copy.finish();
    if (restore.compare) restore.compare(copy.folder);
    return result;
}
}
