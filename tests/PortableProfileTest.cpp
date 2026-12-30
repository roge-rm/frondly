#include "PortableProfile.h"
#include "sync/SyncStore.h"
#include "sync/vendor/sqlite/sqlite3.h"
#include "sync/PalmDb.h"

#include <QCoreApplication>
#include <QDir>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/resource.h>
#endif
#include <QFile>
#include <QTemporaryDir>

#define CHECK(x) do { if (!(x)) { qCritical("%d: %s %s", __LINE__, #x, qPrintable(problem)); return 1; } } while (false)

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    using namespace frondSync;
    using namespace portable;
    QString problem, bundle;
    QTemporaryDir original(QDir::tempPath() + "/Frondly Montréal 東京 XXXXXX"), exported, imported;
    CHECK(original.isValid() && exported.isValid() && imported.isValid());
    const auto root = imported.path();
    std::string error;
    {
        QTemporaryDir legacy;
        CHECK(legacy.isValid() && !needsUpgrade(legacy.path()));
        SyncLibrary library;
        ProfileInfo info;
        CHECK(library.Open(legacy.path().toStdString(), error));
        CHECK(library.CreateProfile("Earlier", info, error) && !needsUpgrade(legacy.path()));
        const auto folder = library.ProfilePath(info);
        sqlite3* db{};
        CHECK(sqlite3_open((folder + "/profile.db").c_str(), &db) == SQLITE_OK);
        CHECK(sqlite3_exec(db, "DROP TABLE pim_held; PRAGMA user_version=3", nullptr, nullptr, nullptr) == SQLITE_OK);
        QString refused;
        CHECK(sqlite3_exec(db, "INSERT INTO device_value(device_key,key,value) VALUES('airsync:test/Contacts','frondly-held-1','1')",
                           nullptr, nullptr, nullptr) == SQLITE_OK);
        CHECK(exportProfile(legacy.path(), info.id, exported.path(), false, refused).contains("pending Windows Mobile"));
        CHECK(sqlite3_exec(db, "UPDATE device_value SET value='' WHERE key='frondly-held-1'", nullptr, nullptr, nullptr) == SQLITE_OK);
        CHECK(sqlite3_close(db) == SQLITE_OK);
        CHECK(needsUpgrade(legacy.path()) && needsUpgrade(legacy.path()));
        QString oldBundle;
        CHECK(exportProfile(legacy.path(), info.id, exported.path(), false, oldBundle).isEmpty());
        CHECK(needsUpgrade(legacy.path()));
        SyncProfile upgraded;
        CHECK(upgraded.Open(folder, error) && upgraded.Upgraded());
        CHECK(QFile::exists(QString::fromStdString(folder + "/" + upgraded.OlderCopy())));
        CHECK(!needsUpgrade(legacy.path()));
        PimHeld held;
        held.guestId = 1;
        held.payload = {1};
        CHECK(upgraded.SaveHeldChange("airsync:test/Contacts", held, error));
        CHECK(exportProfile(legacy.path(), info.id, exported.path(), false, oldBundle).contains("pending Windows Mobile"));
    }
    PimRecord record;
    record.fields["text"] = "Buy milk";
    record.category = "Home";
    uint32_t pc{};
    Bytes bytes;
    {
        SyncLibrary library;
        ProfileInfo info;
        SyncProfile store;
        CHECK(library.Open(original.path().toStdString(), error));
        CHECK(library.CreateProfile("Original", info, error) && store.Open(library.ProfilePath(info), error));
        pc = store.PcId();
        CHECK(store.SavePimRecord(record, error));
        CHECK(store.SavePimLink("scope", {42, record.id, record.revision, "hash"}, error));
        auto another = record;
        another.id = 0;
        CHECK(store.SavePimRecord(another, error));
        std::vector<PimDuplicate> pairs;
        bool undo{};
        CHECK(store.FindDuplicates(pairs, undo, error) && pairs.size() == 1);
        {
            ProfileSyncLock lock;
            CHECK(lock.Acquire(library.Root(), info.id, error));
            CHECK(store.ResolveDuplicates(pairs, true, error));
            for (int i = 0; i < 2; ++i) {
                PimRecord next;
                next.fields["text"] = "Return books";
                CHECK(store.SavePimRecord(next, error));
            }
            CHECK(store.FindDuplicates(pairs, undo, error) && pairs.size() == 1);
            CHECK(store.ResolveDuplicates(pairs, false, error));
        }
        PalmDb db;
        db.name = "Install";
        db.creator = FourCc("TEST");
        db.type = FourCc("DATA");
        InstallItem item;
        CHECK(db.Write(bytes) && store.QueueInstall("palm:1:A", "Install.pdb", bytes, item, error));
        CHECK(store.SetDeviceValue("service", "password", "omit"));
        CHECK(store.SetDeviceValue("frondly:desktop-pim", "state-v1",
                                   R"({"version":1,"sources":{"test":"omit"},"links":{}})"));
        const auto path = QString::fromStdString(library.ProfilePath(info));
        CHECK(QDir(path).mkdir("Note originals"));
        QFile mixed(path + "/Note originals/mixed.pwi");
        CHECK(mixed.open(QIODevice::WriteOnly) && mixed.write("ink")==3);
        mixed.close();
        CHECK(QDir(path).mkdir("Files"));
        QFile file(path + "/Files/test.txt");
        CHECK(file.open(QIODevice::WriteOnly) && file.write("example") == 7);
        file.close();
        CHECK(store.StoreBackup("palm:1:A", db, bytes, error));
        CHECK(QDir(original.path()).mkdir("Dated"));
        QFile note(original.filePath("Dated/1-note.pwi"));
        CHECK(note.open(QIODevice::WriteOnly) && note.write("raw") == 3);
        note.close();
        const auto sha = [](const QByteArray& bytes) {
            return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
        };
        QFile text(original.filePath("Dated/Inventory.txt"));
        CHECK(text.open(QIODevice::WriteOnly));
        text.close();
        QFile details(original.filePath("Dated/Inventory.json"));
        CHECK(details.open(QIODevice::WriteOnly));
        const auto data = QJsonDocument(QJsonObject{{"version", 1}, {"state", "complete"}, {"count", 1},
            {"inventorySha256", sha({})}, {"errors", QJsonArray{}}, {"files", QJsonArray{QJsonObject{
                {"path", "1-note.pwi"}, {"size", 3}, {"sha256", sha("raw")}}}}}).toJson();
        CHECK(details.write(data) == data.size());
        details.close();
        QFile extra(original.filePath("Dated/.extra"));
        CHECK(extra.open(QIODevice::WriteOnly));
        extra.close();
        CHECK(!exportProfile(original.path(), info.id, exported.path(), true, bundle, {original.filePath("Dated")}).isEmpty());
        CHECK(extra.remove());
        QFile settings(original.filePath("devices.json"));
        CHECK(settings.open(QIODevice::WriteOnly));
        CHECK(settings.write(R"({"devices":[{"profileId":1,"name":"Palm","password":"omit"}]})") > 0);
        settings.close();
        problem = exportProfile(original.path(), info.id, exported.path(), true, bundle, {original.filePath("Dated")});
        CHECK(problem.isEmpty());
    }
    CHECK(original.remove());
    qint64 id{};
#ifdef Q_OS_UNIX
    // Simulate a volume refusing writes without filling the shared disk.
    struct rlimit previous{};
    CHECK(getrlimit(RLIMIT_FSIZE, &previous) == 0);
    auto limited = previous;
    limited.rlim_cur = 1;
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    CHECK(setrlimit(RLIMIT_FSIZE, &limited) == 0);
    const auto rejected = importProfile(root, bundle, "Disk full", id);
    CHECK(setrlimit(RLIMIT_FSIZE, &previous) == 0);
    std::signal(SIGXFSZ, handler);
    CHECK(!rejected.isEmpty());
#endif
    problem = importProfile(root, bundle, "Copy", id);
    CHECK(problem.isEmpty() && paused(root, id));
    CHECK(!importProfile(root, bundle, "Copy", id).isEmpty());
    SyncLibrary library;
    CHECK(library.Open(root.toStdString(), error));
    const auto info = library.FindProfile(id);
    CHECK(info);
    SyncProfile store;
    CHECK(store.Open(library.ProfilePath(*info), error) && store.PcId() != pc);
    const auto got = store.FindPimRecord(record.id);
    CHECK(got && got->fields == record.fields && got->category == record.category);
    CHECK(store.PimLinks("scope", error).size() == 1);
    std::vector<PimDuplicate> pairs;
    bool undo{};
    CHECK(store.FindDuplicates(pairs, undo, error) && pairs.empty() && undo);
    {
        ProfileSyncLock lock;
        CHECK(lock.Acquire(library.Root(), info->id, error));
        CHECK(store.UndoDuplicates(error));
        CHECK(store.FindDuplicates(pairs, undo, error) && pairs.size() == 1 && !undo);
    }
    CHECK(store.DeviceValue("service", "password").empty());
    CHECK(store.DeviceValue("frondly:desktop-pim", "state-v1").find("omit") == std::string::npos);
    auto queued = store.InstallQueue(true);
    Bytes saved;
    CHECK(queued.size() == 1 && store.LoadInstall(queued.front().id, saved) && saved == bytes);
    QFile file(QString::fromStdString(library.ProfilePath(*info)) + "/Files/test.txt");
    CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == "example");
    CHECK(store.LoadBackup("palm:1:A", "Install", saved) && saved == bytes);
    QFile mixed(QString::fromStdString(library.ProfilePath(*info)) + "/Note originals/mixed.pwi");
    CHECK(mixed.open(QIODevice::ReadOnly) && mixed.readAll()=="ink");
    QFile offline(QString::fromStdString(library.ProfilePath(*info)) + "/Offline/Dated/1-note.pwi");
    CHECK(offline.open(QIODevice::ReadOnly) && offline.readAll() == "raw");
    QFile settings(QString::fromStdString(library.ProfilePath(*info)) + "/Devices.json");
    CHECK(settings.open(QIODevice::ReadOnly));
    const auto device = settings.readAll();
    CHECK(device.contains("Palm") && !device.contains("omit"));
    CHECK(resume(root, id).isEmpty() && !paused(root, id));
    QFile corrupt(bundle + "/Files/test.txt");
    CHECK(corrupt.open(QIODevice::Append) && corrupt.write("!") == 1);
    corrupt.close();
    CHECK(!importProfile(root, bundle, "Corrupt", id).isEmpty() && !library.FindProfile("Corrupt"));
    QFile manifest(bundle + "/Portable.json");
    CHECK(manifest.open(QIODevice::ReadOnly));
    auto data = manifest.readAll().replace("Files/test.txt", "Files/../out");
    manifest.close();
    CHECK(manifest.open(QIODevice::WriteOnly) && manifest.write(data) == data.size());
    manifest.close();
    CHECK(!importProfile(root, bundle, "Bad path", id).isEmpty() && !library.FindProfile("Bad path"));
    return 0;
}
