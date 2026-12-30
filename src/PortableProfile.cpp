#include "LegacyImport.h"
#include "Recovery.h"
#include "PortableProfile.h"
#include "Rescue.h"

#include <QCryptographicHash>
#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "sync/SyncStore.h"
#include "sync/vendor/sqlite/sqlite3.h"

namespace portable {
namespace {
using namespace frondSync;

void require(bool ok, QString error = "Invalid portable profile.") {
    if (!ok) throw error;
}

void write(const QString& path, QByteArray data) {
    QFile file(path);
    require(file.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
            file.write(data) == data.size() && file.flush(), "Cannot save " + path);
}

QJsonObject read(const QString& path) {
    QFile file(path);
    require(!QFileInfo(path).isSymLink() && file.open(QIODevice::ReadOnly) && file.size() < 64 * 1024 * 1024,
            "Cannot open " + path);
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    require(!object.isEmpty());
    return object;
}

struct Database {
    sqlite3* db{};
    ~Database() { sqlite3_close(db); }

    void open(QString path) {
        require(sqlite3_open_v2(path.toUtf8(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK,
                "Cannot open " + path);
        run("PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON;");
    }

    void run(QByteArray sql) {
        if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw QString::fromUtf8(sqlite3_errmsg(db));
    }

    void bind(QByteArray sql, QString value) {
        sqlite3_stmt* stmt{};
        require(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK);
        const bool ok = sqlite3_bind_text(stmt, 1, value.toUtf8(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
                        sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
        if (!ok) throw QString::fromUtf8(sqlite3_errmsg(db));
    }
};

// Copy known tables into a fresh schema. Leave out logs, credentials, pairings and the old PC ID.
void snapshot(QString source, QString folder, bool backups) {
    SyncProfile fresh;
    std::string error;
    if (!fresh.Open(folder.toStdString(), error)) throw QString::fromStdString(error);
    fresh.Close();
    Database db;
    db.open(folder + "/profile.db");
    require(QFileInfo(source).isFile() && !QFileInfo(source).isSymLink());
    db.bind("ATTACH DATABASE ? AS old", source);
    sqlite3_stmt* version{};
    require(sqlite3_prepare_v2(db.db, "PRAGMA old.user_version", -1, &version, nullptr) == SQLITE_OK);
    const auto schema = sqlite3_step(version) == SQLITE_ROW ? sqlite3_column_int(version, 0) : -1;
    sqlite3_finalize(version);
    require(schema == 3 || schema == SyncProfile::schemaVersion, "Unsupported profile database version.");
    db.run("BEGIN;");
    const auto checkPending = [&](const char* sql) {
        sqlite3_stmt* held{};
        require(sqlite3_prepare_v2(db.db, sql, -1, &held, nullptr) == SQLITE_OK);
        const int rc = sqlite3_step(held);
        sqlite3_finalize(held);
        require(rc == SQLITE_DONE, "Resolve pending Windows Mobile changes before moving the profile.");
    };
    checkPending("SELECT 1 FROM old.device_value WHERE device_key GLOB 'airsync:*' "
                 "AND key GLOB 'frondly-held-[0-9]*' AND value<>'' LIMIT 1");
    if (schema >= 4) checkPending("SELECT 1 FROM old.pim_held LIMIT 1");
    db.run("CREATE TEMP TABLE checked(valid INTEGER CHECK(valid=1));"
           "INSERT INTO checked SELECT count(*)=10 FROM old.sqlite_schema WHERE type='table' AND name IN "
           "('meta','blob','backup','install_queue','device_value','log','pim_record','pim_link','pim_pending','pim_action');"
           "INSERT INTO main.blob SELECT * FROM old.blob WHERE sha256 IN (SELECT sha256 FROM old.install_queue);"
           "INSERT INTO main.install_queue SELECT * FROM old.install_queue;"
           "INSERT INTO main.pim_record SELECT * FROM old.pim_record;"
           "INSERT INTO main.pim_link SELECT * FROM old.pim_link;"
           "INSERT INTO main.pim_pending SELECT * FROM old.pim_pending;"
           "INSERT INTO main.pim_action SELECT * FROM old.pim_action;"
           "INSERT INTO main.device_value SELECT device_key,key,CASE WHEN key='state-v1' THEN "
           "json_set(value,'$.sources',json('{}')) ELSE value END FROM old.device_value WHERE "
           "key IN ('hotsync-transport','activesync-transport','frondly-recovery') OR "
           "(device_key='frondly:desktop-pim' AND (key='state-v1' OR key GLOB 'state-v1-change-[0-9]*'));");
    // The first version 4 profiles predate duplicate handling.
    for (const QByteArray table : {QByteArray("pim_separate"), QByteArray("pim_undo"), QByteArray("pim_undo_separate")}) {
        if (sqlite3_table_column_metadata(db.db, "old", table, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) == SQLITE_OK)
            db.run("INSERT INTO main." + table + " SELECT * FROM old." + table);
    }
    if (backups)
        db.run("INSERT OR IGNORE INTO main.blob SELECT * FROM old.blob WHERE sha256 IN (SELECT sha256 FROM old.backup);"
               "INSERT INTO main.backup SELECT * FROM old.backup;");
    db.run("COMMIT; DETACH DATABASE old; PRAGMA wal_checkpoint(TRUNCATE);");
}

bool safe(QString name) {
    if (name.isEmpty() || name == "." || name == ".." || name.endsWith(' ') || name.endsWith('.')) return false;
    for (auto c : name) if (c.unicode() < 32 || QStringLiteral("/\\:").contains(c)) return false;
    return true;
}

QJsonObject fingerprint(QString path, QString relative) {
    QCryptographicHash digest(QCryptographicHash::Sha256);
    QFile file(path);
    require(file.open(QIODevice::ReadOnly) && digest.addData(&file) && file.error() == QFile::NoError,
            "Cannot read " + path);
    return {{"path", relative}, {"bytes", file.size()}, {"sha256", QString::fromLatin1(digest.result().toHex())}};
}

void copyTree(QString source, QString target, QString relative, QJsonArray& files) {
    const QDir dir(source);
    require(!QFileInfo(source).isSymLink() && dir.isReadable() && QDir().mkpath(target));
    for (const auto& entry : dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)) {
        const auto leaf = entry.fileName();
        const auto name = relative + "/" + leaf;
        const auto dest = target + "/" + leaf;
        require(safe(leaf) && !entry.isSymLink(), "Cannot export " + name);
        if (entry.isDir()) copyTree(entry.filePath(), dest, name, files);
        else {
            require(entry.isFile() && QFile::copy(entry.filePath(), dest), "Cannot copy " + name);
            const auto item = fingerprint(dest, name);
            require(item == fingerprint(entry.filePath(), name), "File changed during export. Try again.");
            files.append(item);
        }
    }
}

QString profilePath(QString root, qint64 id) {
    SyncLibrary library;
    std::string error;
    if (!library.Open(root.toStdString(), error)) return {};
    const auto info = library.FindProfile(id);
    return info ? QString::fromStdString(library.ProfilePath(*info)) : QString{};
}
}

// Check the library before the sync manager opens any profiles. Ask if the version is uncertain.
bool needsUpgrade(const QString& root) {
    const QDir dir(root);
    const auto index = dir.filePath("profiles.db");
    if (!QFile::exists(index)) return false;
    Database library;
    if (sqlite3_open_v2(index.toUtf8(), &library.db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) return true;
    sqlite3_stmt* profiles{};
    if (sqlite3_prepare_v2(library.db, "SELECT folder FROM profile", -1, &profiles, nullptr) != SQLITE_OK) return true;
    int rc;
    while ((rc = sqlite3_step(profiles)) == SQLITE_ROW) {
        const auto folder = QString::fromUtf8(reinterpret_cast<const char*>(sqlite3_column_text(profiles, 0)));
        const auto file = dir.filePath(folder + "/profile.db");
        Database profile;
        if (sqlite3_open_v2(file.toUtf8(), &profile.db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) break;
        sqlite3_stmt* version{};
        if (sqlite3_prepare_v2(profile.db, "PRAGMA user_version", -1, &version, nullptr) != SQLITE_OK) break;
        const bool current = sqlite3_step(version) == SQLITE_ROW && sqlite3_column_int(version, 0) >= SyncProfile::schemaVersion;
        sqlite3_finalize(version);
        if (!current) break;
    }
    sqlite3_finalize(profiles);
    return rc != SQLITE_DONE;
}

bool paused(QString root, qint64 id) {
    const auto path = profilePath(root, id);
    return path.isEmpty() || QFile::exists(path + "/Review");
}

QString resume(QString root, qint64 id) {
    const auto path = profilePath(root, id);
    if (path.isEmpty() || !QFile::remove(path + "/Review")) return "Cannot resume this profile.";
    return {};
}

QString exportProfile(QString root, qint64 id, QString parent, bool includeBackups, QString& destination,
                      QStringList dated) try {
    ProfileSyncLock lock;
    std::string error;
    if (!lock.Acquire(root.toStdString(), id, error)) return QString::fromStdString(error);
    const auto path = profilePath(root, id);
    require(!path.isEmpty() && !parent.isEmpty() && QDir(parent).exists(), "Choose a profile and destination.");
    const auto dest = QDir(parent).canonicalPath();
    const auto relative = QDir(QDir(root).canonicalPath()).relativeFilePath(dest);
    require(!dest.isEmpty() && (relative == ".." || relative.startsWith("../") || QDir::isAbsolutePath(relative)),
            "Choose a folder outside the profile library.");
    QTemporaryDir temp(dest + "/Frondly-profile-XXXXXX");
    require(temp.isValid(), "Cannot create the export folder.");
    snapshot(path + "/profile.db", temp.path(), includeBackups);
    QJsonArray files{fingerprint(temp.filePath("profile.db"), "profile.db")};
    QJsonArray devices;
    if (QFile::exists(root + "/devices.json")) {
        const auto rows = read(root + "/devices.json").value("devices").toArray();
        for (const auto& row : rows) {
            auto device = row.toObject();
            if (device.value("profileId").toInteger() != id) continue;
            QJsonObject saved;
            for (auto key : {"name","mode","serialPort","host","peer","palmSocket","sendMemos","handheld","handheldName","handheldModel"})
                if (device.contains(key)) saved.insert(key, device.value(key));
            devices.append(saved);
        }
    }
    SyncLibrary library;
    require(library.Open(root.toStdString(), error), QString::fromStdString(error));
    QJsonArray assignments;
    for (const auto& item : library.Assignments()) {
        if (item.profileId != id) continue;
        assignments.append(QJsonObject{{"key", QString::fromStdString(item.deviceKey)},
            {"generation", QString::fromStdString(item.generation)}, {"userId", qint64(item.userId)},
            {"kind", QString::fromStdString(item.kind)}});
    }
    write(temp.filePath("Devices.json"), QJsonDocument(QJsonObject{
        {"devices", devices}, {"assignments", assignments}}).toJson());
    files.append(fingerprint(temp.filePath("Devices.json"), "Devices.json"));
    if (QDir(path + "/Note originals").exists())
        copyTree(path + "/Note originals", temp.filePath("Note originals"), "Note originals", files);
    if (QDir(path + "/Files").exists()) copyTree(path + "/Files", temp.filePath("Files"), "Files", files);
    for (auto folder : dated) {
        require(VerifyBackup(folder), "Cannot verify " + folder);
        const auto leaf = QFileInfo(folder).fileName();
        require(safe(leaf) && !QDir(temp.filePath("Offline/" + leaf)).exists());
        const auto rel = QDir(QDir(folder).canonicalPath()).relativeFilePath(temp.path());
        require(rel.startsWith("../") || QDir::isAbsolutePath(rel));
        copyTree(folder, temp.filePath("Offline/" + leaf), "Offline/" + leaf, files);
        require(VerifyBackup(temp.filePath("Offline/" + leaf)), "Backup changed during export.");
    }
    write(temp.filePath("Portable.json"), QJsonDocument(QJsonObject{{"version", 1}, {"files", files}}).toJson());
    destination = temp.path();
    temp.setAutoRemove(false);
    return {};
} catch (const QString& message) { return message; }

static void publish(const QString& root, QTemporaryDir& temp, const QString& newName, qint64& id) {
    write(temp.filePath("Review"), "Review queued changes and reconnect services before syncing.\n");
    // Publish only after the entire private folder has been checked and closed.
    Database index;
    index.open(root + "/profiles.db");
    index.bind("INSERT INTO profile(name,folder,created) VALUES(?, '" + QFileInfo(temp.path()).fileName().toUtf8() +
               "',unixepoch())", newName);
    id = sqlite3_last_insert_rowid(index.db);
    temp.setAutoRemove(false);
}

QString recover(const QString& root, const QString& name, const recovery::Copy& source, const QStringList& keys, qint64& id) try {
    SyncLibrary library;
    std::string error;
    require(!keys.empty() && !name.trimmed().isEmpty() && name.toUtf8().size() <= 100 && !name.contains(QChar::Null),
            "Choose records or files and a profile name.");
    require(library.Open(root.toStdString(), error) && !library.FindProfile(name.trimmed().toStdString()),
            "Choose a different profile name.");
    QTemporaryDir temp(root + "/recover-XXXXXX");
    require(temp.isValid(), "Cannot create a recovery folder.");
    const auto offline = temp.filePath("Offline/Original");
    require(QDir().mkpath(offline) && VerifyBackup(source.folder), "Cannot save the original backup.");
    for (const auto& entry : QDir(source.folder).entryInfoList(QDir::Files | QDir::Hidden))
        require(QFile::copy(entry.filePath(), offline + "/" + entry.fileName()), "Cannot keep " + entry.fileName());
    const auto saved = recovery::open(offline);
    QJsonArray completed;
    {
        SyncProfile profile;
        require(profile.Open(temp.path().toStdString(), error), "Cannot open the new profile.");
        if (!profile.SetDeviceValue({}, "frondly-recovery", "1", &error)) throw QString::fromStdString(error);
        QSet<QString> seen;
        for (const auto& key : keys) {
            if (seen.contains(key)) continue;
            seen.insert(key);
            const auto item = saved.items.value(key);
            require(source.items.contains(key) && source.items[key].hash == item.hash, "The backup changed.");
            QJsonObject operation{{"source", key}, {"sha256", QString::fromLatin1(item.hash)}};
            if (item.record) {
                auto record = *item.record;
                if (!profile.SavePimRecord(record, error)) throw QString::fromStdString(error);
                const auto result = profile.FindPimRecord(record.id);
                require(result && result->fields == record.fields && result->extras == record.extras &&
                        result->category == record.category && result->secret == record.secret &&
                        result->kind == record.kind && !result->deleted, "Cannot verify the restored record.");
                operation["record"] = qint64(record.id);
            } else {
                require(item.document, "Select a file or personal record.");
                const auto parts = key.split('\\').mid(2);
                auto path = temp.filePath("Files");
                for (const auto& part : parts) {
                    require(safe(part), "Cannot restore " + key);
                    path += "/" + part;
                }
                require(QDir().mkpath(QFileInfo(path).absolutePath()) && QFile::copy(offline + "/" + item.path, path),
                        "Cannot restore " + key);
                require(fingerprint(path, key)["sha256"].toString().toLatin1() == item.hash, "Cannot verify " + key);
            }
            completed.append(operation);
        }
    }
    write(temp.filePath("Recovery.json"), QJsonDocument(completed).toJson());
    publish(root, temp, name.trimmed(), id);
    return {};
} catch (const QString& message) { return message; }
  catch (const std::exception& e) { return QString::fromUtf8(e.what()); }

QString importProfile(QString root, QString source, QString newName, qint64& id) try {
    SyncLibrary library;
    std::string error;
    newName = newName.trimmed();
    require(!newName.isEmpty() && newName.toUtf8().size() <= 100 && !newName.contains(QChar::Null), "Choose a profile name.");
    if (!library.Open(root.toStdString(), error)) return QString::fromStdString(error);
    require(!library.FindProfile(newName.toStdString()), "Choose a different profile name.");
    const auto manifest = read(source + "/Portable.json");
    require(manifest.value("version").toInt() == 1);
    QTemporaryDir temp(root + "/import-XXXXXX");
    require(temp.isValid(), "Cannot create the import folder.");
    bool database = false;
    const auto files = manifest.value("files").toArray();
    for (const auto& value : files) {
        const auto item = value.toObject();
        const auto name = item.value("path").toString();
        require(name == "profile.db" || name == "Devices.json" || name.startsWith("Files/") || name.startsWith("Note originals/") || name.startsWith("Offline/"));
        auto path = source;
        for (auto leaf : name.split('/')) {
            require(safe(leaf));
            path += "/" + leaf;
            require(!QFileInfo(path).isSymLink());
        }
        const auto dest = temp.filePath(name == "profile.db" ? "incoming.db" : name);
        require(QFileInfo(path).isFile() && QDir().mkpath(QFileInfo(dest).absolutePath()) && QFile::copy(path, dest),
                "Cannot copy " + name);
        require(item == fingerprint(dest, name), "Checksum failed for " + name);
        database |= name == "profile.db";
    }
    require(database && QFile::exists(temp.filePath("Devices.json")));
    for (const auto& entry : QDir(temp.filePath("Offline")).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden))
        require(entry.isDir() && VerifyBackup(entry.filePath()), "Invalid dated backup.");
    snapshot(temp.filePath("incoming.db"), temp.path(), true);
    require(QFile::remove(temp.filePath("incoming.db")));
    publish(root, temp, newName, id);
    return {};
} catch (const QString& message) { return message; }
}

QString legacy::save(const QString& root, QString name, const QList<Row>& rows, qint64& id) try {
    using namespace portable;
    using namespace frondSync;
    name = name.trimmed();
    SyncLibrary library;
    std::string error;
    require(!name.isEmpty() && name.toUtf8().size() <= 100 && !name.contains(QChar::Null) &&
            library.Open(root.toStdString(), error) && !library.FindProfile(name.toStdString()),
            "Choose a new profile name.");
    QTemporaryDir temp(root + "/desktop-XXXXXX");
    require(temp.isValid(), "Cannot create the profile.");
    QJsonArray report;
    int count = 0;
    {
        SyncProfile profile;
        require(profile.Open(temp.path().toStdString(), error) &&
                profile.SetDeviceValue({}, "frondly-recovery", "1", &error), "Cannot open the profile.");
        for (const auto& row : rows) {
            QJsonObject item{{"source",row.path},{"format",row.format},{"sha256",QString::fromLatin1(row.digest)},
                             {"status",row.status},{"selected",row.selected}};
            if (row.selected && row.record) {
                auto record = *row.record;
                require(!record.id && !record.deleted && !record.archived && profile.SavePimRecord(record,error),
                        "Cannot copy " + row.path);
                item.insert("record",qint64(record.id));
                ++count;
            } else if (row.selected && row.document) {
                const auto leaf = QFileInfo(row.path).fileName();
                const auto folder = "Offline/Documents/" + QString::number(++count);
                QFile input(row.path);
                require(safe(leaf) && QDir().mkpath(temp.filePath(folder)) && input.open(QIODevice::ReadOnly),
                        "Cannot copy " + row.path);
                const auto bytes = input.read(32*1024*1024+1);
                require(input.error() == QFile::NoError && input.atEnd() &&
                        QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex() == row.digest,
                        "File changed since preview.");
                item.insert("file",folder + "/" + leaf);
                write(temp.filePath(folder + "/" + leaf),bytes);
            }
            report.append(item);
        }
    }
    require(count > 0, "Choose at least one record or file.");
    write(temp.filePath("DesktopImport.json"),QJsonDocument(report).toJson());
    publish(root,temp,name,id);
    return {};
} catch (const QString& message) { return message; }

std::vector<frondSync::PimRecord> legacy::profileRecords(const QString& folder, QByteArray& digest) {
    using namespace portable;
    using namespace frondSync;
    const auto manifest = read(folder + "/Portable.json");
    require(manifest["version"].toInt() == 1);
    QTemporaryDir temp;
    require(temp.isValid());
    const auto input = folder + "/profile.db";
    const auto copy = temp.filePath("incoming.db");
    require(QFileInfo(input).isFile() && !QFileInfo(input).isSymLink() &&
            QFileInfo(input).size() <= 128 * 1024 * 1024 && QFile::copy(input,copy),
            "Cannot copy the database or over 128 MiB");
    const auto identity = fingerprint(copy,"profile.db");
    require(manifest["files"].toArray().contains(identity), "Portable database checksum failed");
    digest = identity["sha256"].toString().toLatin1();
    snapshot(copy,temp.path(),false);
    SyncProfile profile;
    std::string error;
    require(profile.Open(temp.path().toStdString(),error));
    std::vector<PimRecord> records;
    for (auto kind : {PimKind::contacts,PimKind::calendar,PimKind::tasks,PimKind::memos}) {
        std::vector<PimRecord> part;
        require(profile.ReadPimRecords(kind,true,part,error));
        records.insert(records.end(),part.begin(),part.end());
    }
    return records;
}
