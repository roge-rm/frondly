#include "PalmRestore.h"
#include "Recovery.h"

#include <QDir>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace frondSync {
namespace {
void require(bool ok, const char* error) {
    if (!ok) throw std::runtime_error(error);
}

PalmDb load(const recovery::Copy& copy, const recovery::Item& item) {
    const auto bytes = recovery::contents(copy.folder, item);
    PalmDb db;
    std::string error;
    require(PalmDb::Read(Bytes(bytes.begin(), bytes.end()), db, error), "Cannot read the database.");
    return db;
}

size_t prefix(const PalmDb& db, const PalmDb& existing, bool interrupted = false) {
    require(existing.creator == db.creator && existing.type == db.type && existing.version == db.version &&
            existing.attributes == db.attributes &&
            (existing.appInfo == db.appInfo || (interrupted && existing.appInfo.empty() && existing.records.empty())) &&
            (existing.sortInfo == db.sortInfo || (interrupted && existing.sortInfo.empty() && existing.records.empty())) &&
            existing.records.size() <= db.records.size(), "The target database differs. Nothing was replaced.");
    for (size_t i = 0; i < existing.records.size(); ++i) {
        const auto& a = existing.records[i];
        const auto& b = db.records[i];
        require(a.uid == b.uid && a.type == b.type && a.id == b.id && a.data == b.data &&
                !((a.attributes ^ b.attributes) & ~recDirty), "The target has different records. Nothing was replaced.");
    }
    return existing.records.size();
}
}

std::string RestorePalm(const RestorePlan& plan, const QString& target, DlpClient& dlp, const SysInfo& sys,
                        const ReadPalm& read) {
    const auto source = recovery::open(QString::fromStdString(plan.folder));
    const auto saved = recovery::open(target);
    const auto key = QString::fromStdString(plan.key);
    const auto item = source.items.value(key);
    require(source.omissions.empty() && saved.omissions.empty() && item.palm && item.hash.toStdString() == plan.hash && source.os == saved.os &&
            !saved.model.isEmpty() && source.model == saved.model, "Check the database, Palm model and OS version.");
    const auto db = load(source, item);
    require(db.creator && !db.name.empty() && db.appInfo.size() <= 65525 && db.sortInfo.size() <= 65525,
            "This database cannot be installed.");
    QSet<quint64> ids;
    for (const auto& r : db.records) {
        const quint64 id = db.Resource() ? (quint64(r.type) << 16) | r.id : r.uid;
        require(id && !ids.contains(id) && !(r.attributes & (recDeleted | recBusy)) && r.data.size() <= 65525 &&
                (!sys.maxRecordSize || r.data.size() <= sys.maxRecordSize), "Incompatible record or resource.");
        ids.insert(id);
    }
    if (db.Resource()) {
        for (const auto& other : source.items) {
            if (other.label == key || other.creator != db.creator) continue;
            const auto found = saved.items.value(other.label);
            require(found.creator == db.creator, "Restore the application's data and libraries first.");
            const auto original = load(source, other);
            require(prefix(original, load(saved, found)) == original.records.size(), "Application data differs.");
        }
    }
    const bool exists = saved.items.contains(key);
    const QJsonObject identity{{"target", saved.identity}, {"device", saved.device}, {"model", saved.model},
                               {"os", saved.os}, {"database", key}, {"sha256", QString::fromLatin1(item.hash)}};
    bool app = !db.appInfo.empty(), sort = !db.sortInfo.empty();
    size_t start = 0;
    if (exists) {
        const auto current = load(saved, saved.items[key]);
        app &= current.appInfo.empty();
        sort &= current.sortInfo.empty();
        start = prefix(db, current, true);
        if (!app && !sort && start == db.records.size()) return "Already restored. The database matches the backup.";
        bool interrupted = false;
        const auto parent = QFileInfo(target).dir();
        for (const auto& file : parent.entryInfoList({"Frondly-*.restore.json"}, QDir::Files | QDir::NoSymLinks, QDir::Time)) {
            QFile journal(file.filePath());
            if (file.size() > 65536 || !journal.open(QIODevice::ReadOnly)) continue;
            const auto previous = QJsonDocument::fromJson(journal.readAll()).object();
            if (previous["identity"].toObject() != identity) continue;
            const auto count = previous["entries"].toInteger(-1);
            interrupted = (previous["state"] == "started" || previous["state"] == "writing") &&
                          count >= 0 && (size_t(count) == start || size_t(count) + 1 == start);
            break;
        }
        require(interrupted, "No matching interrupted restore. Choose the same Palm and target backup folder.");
    }
    DlpCardInfo card;
    require(!dlp.ReadCardInfo(0, card) && card.freeRam >= recovery::contents(source.folder, item).size() + 4096,
            "Cannot confirm enough free Palm memory.");
    const auto mode = source.identity == saved.identity && !saved.identity.startsWith("palm:00000000:")
        ? "Same Palm user" : "Migration or reset";
    const auto summary = QString("%1\nFrom %2, %3\nTo %4, %5, product %6\nTarget backup saved in %7\n%8 %9 (%10 entries remaining). "
                                 "No existing entries will be removed. Check any libraries and licences separately.")
        .arg(mode, source.identity, source.date, saved.identity, saved.os, saved.model, target,
             exists ? "Continue" : "Add", key).arg(db.records.size() - start);
    require(plan.confirm && plan.confirm(summary.toStdString(), [&] {
        uint32_t now{};
        return dlp.GetSysDateTime(now) >= 0;
    }) == "restore", "Restore cancelled.");
    const auto log = [&](const QString& state, size_t count) {
        QSaveFile journal(target + ".restore.json");
        const auto bytes = QJsonDocument(QJsonObject{{"identity", identity}, {"entries", qint64(count)}, {"state", state}}).toJson();
        require(journal.open(QIODevice::WriteOnly) && journal.write(bytes) == bytes.size() && journal.commit(),
                "Cannot save the restore journal. Check the target before retrying.");
    };
    log("started", start);
    uint8_t handle{};
    auto write = [](int rc) {
        require(!rc, "Restore interrupted. Reconnect and compare the target with the backup before retrying.");
    };
    if (exists) write(dlp.OpenDB(0, 0xd0, db.name, handle));
    else write(dlp.CreateDB(db.creator, db.type, 0, db.attributes, db.version, db.name, handle));
    try {
        if (app) write(dlp.WriteAppBlock(handle, db.appInfo));
        if (sort) write(dlp.WriteSortBlock(handle, db.sortInfo));
        for (size_t i = start; i < db.records.size(); ++i) {
            const auto& r = db.records[i];
            uint32_t uid{};
            if (db.Resource()) write(dlp.WriteResource(handle, r));
            else write(dlp.WriteRecord(handle, 0, r, uid));
            log("writing", i + 1);
        }
    } catch (...) {
        if (dlp.LinkError().empty()) dlp.CloseDB(handle);
        throw;
    }
    write(dlp.CloseDB(handle));
    PalmDb result;
    std::string why;
    bool verified = false;
    for (uint16_t index = 0;;) {
        std::vector<DbInfo> entries;
        if (dlp.ReadDBList(0x80, 0, index, entries) || entries.empty()) break;
        const auto& entry = entries.front();
        if (entry.name == db.name) {
            verified = read(entry, result, why) && prefix(db, result) == db.records.size();
            break;
        }
        if (entry.index < index || entry.index == UINT16_MAX) break;
        index = entry.index + 1;
    }
    require(verified, "Restore could not be verified.");
    log("verified", db.records.size());
    return "Restored and verified " + plan.key + ". Check libraries, licences and settings before use.";
}
}
