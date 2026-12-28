#include "BackupPolicy.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QFile>
#include <stdexcept>

#define CHECK(condition) do { if (!(condition)) qFatal("Failed on line %d: %s", __LINE__, #condition); } while (0)

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    using namespace BackupPolicy;
    QTemporaryDir root, drive;
    CHECK(root.isValid() && drive.isValid());
    const auto home = root.path();
    const QString id = "../a";
    CHECK(due(home, id, "A").isEmpty());
    save(home, id, {drive.path(), 2, 0, 1, 0});
    save(home, "a", {drive.path(), 1, 0, 1, 0});
    const auto dir = due(home, id, "A");
    CHECK(dir.startsWith(drive.path() + "/") && dir != due(home, "a", "A"));
    const auto make = [&](const QString& name, int age, const QString& device, QString identity = "A") {
        CHECK(QDir(dir).mkdir(name));
        QFile text(dir + "/" + name + "/Inventory.txt");
        CHECK(text.open(QIODevice::WriteOnly));
        text.close();
        const auto digest = QCryptographicHash::hash(QByteArray(), QCryptographicHash::Sha256).toHex();
        QFile file(dir + "/" + name + "/Inventory.json");
        CHECK(file.open(QIODevice::WriteOnly));
        const auto data = QJsonDocument(QJsonObject{{"version", 1}, {"deviceId", device}, {"identity", identity}, {"state", "complete"},
            {"created", QDateTime::currentDateTimeUtc().addDays(-age).toString(Qt::ISODate)}, {"files", QJsonArray{}},
            {"errors", QJsonArray{}}, {"count", 0}, {"inventorySha256", QString::fromLatin1(digest)}}).toJson();
        CHECK(file.write(data) == data.size());
    };
    const QString oldest = "Frondly-20261201-010000-Abc123";
    const QString older = "Frondly-20261204-010000-Abc123";
    const QString last = "Frondly-20261206-010000-Abc123";
    make(oldest, 5, id);
    make(older, 2, id);
    make(last, 1, id);
    make(last + ".partial", 10, id);
    make("Frondly-20261211-010000-Abc123", 0, "a");
    make("Frondly-20261210-010000-Abc123", 6, id, "B");
    completed(home, id, "A");
    CHECK(due(home, id, "B") == dir);
    synced(home, id);
    CHECK(due(home, id, "A").isEmpty());
    synced(home, id);
    CHECK(due(home, id, "A") == dir);
    save(home, id, {drive.path(), 0, 7, 1, 0});
    CHECK(due(home, id, "A").isEmpty());
    save(home, id, {drive.path(), 0, 1, 1, 0});
    CHECK(due(home, id, "A") == dir);
    CHECK(candidates(dir, id, 1, 0) == QStringList({older, oldest}));
    CHECK(candidates(dir, id, 0, 3) == QStringList({oldest}));
    QFile pin(dir + "/" + oldest + "/.keep");
    CHECK(pin.open(QIODevice::WriteOnly));
    CHECK(candidates(dir, id, 1, 1) == QStringList({older}));
    CHECK(candidates(dir, id, 0, 0).isEmpty());
    CHECK(!pruneConfirmed(dir, id, 1, 0, {older, oldest}));
    CHECK(!pruneConfirmed(dir, id, 1, 0, {"../a"}));
    QFile inventory(dir + "/" + last + "/Inventory.txt");
    CHECK(inventory.open(QIODevice::WriteOnly) && inventory.write("damaged") == 7);
    inventory.close();
    save(home, id, {drive.path(), 0, 7, 1, 0});
    CHECK(due(home, id, "A") == dir);
    CHECK(!pruneConfirmed(dir, id, 1, 0, {older}));
    CHECK(inventory.open(QIODevice::WriteOnly | QIODevice::Truncate));
    inventory.close();
    CHECK(pruneConfirmed(dir, id, 1, 0, {older}));
    CHECK(!QDir(dir).exists(older) && QDir(dir).exists(last) && QDir(dir).exists(oldest));
    bool rejected = false;
    try {
        save(home, id, {home, 1, 0, 0, 0});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    CHECK(rejected);
    return 0;
}
