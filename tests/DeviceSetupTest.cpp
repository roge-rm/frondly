#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "DeviceSetup.h"
#include "sync/SyncStore.h"

#define CHECK(condition) \
    if (!(condition)) { \
        qCritical("%s:%d: %s", __func__, __LINE__, #condition); \
        return false; \
    }

namespace {

using Mode = DeviceConnection::Mode;

const Handheld dan{"palm:00001234:Dan", "Dan"};

QByteArray oldFile(qint64 profileId, uint32_t pcId) {
    // As 0.5.0 writes it.
    return QJsonDocument(QJsonObject{{"version", 1}, {"devices", QJsonArray{QJsonObject{
        {"id", "one"}, {"name", "My Palm"}, {"mode", "palm-serial"}, {"profileId", profileId}, {"profilePcId", qint64(pcId)},
        {"serialPort", "ttyUSB0"}, {"host", ""}, {"peer", ""}, {"lastSync", "2026-12-01T10:00:00Z"}}}}}).toJson();
}

bool savedDevices(const QString& root) {
    QFile file(root + "/devices.json");
    CHECK(file.open(QIODevice::WriteOnly) && file.write(oldFile(1, 77)) > 0);
    file.close();
    auto devices = loadDevices(root);
    CHECK(devices.size() == 1 && devices[0].name == "My Palm" && devices[0].lastSync.isValid() && devices[0].handheld.key.isEmpty());

    auto device = devices[0];
    device.handheld = dan;
    device.lastSync = device.lastSync.addDays(1);
    CHECK(changeDevices(root, device, DeviceChange::rememberSync));
    devices = loadDevices(root);
    CHECK(devices[0].handheld.key == dan.key && devices[0].handheld.name == dan.name && devices[0].lastSync == device.lastSync);

    // What 0.5.0 checks when it loads the file: version 1 and the same fields as before.
    CHECK(file.open(QIODevice::ReadOnly));
    const auto data = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    CHECK(data.value("version").toInt() == 1);
    const auto was = QJsonDocument::fromJson(oldFile(1, 77)).object().value("devices")[0].toObject();
    const auto row = data.value("devices")[0].toObject();
    for (const auto& key : was.keys()) CHECK(key == "lastSync" || row.value(key) == was.value(key));

    // The dialog's copy can be older than the file, so an edit keeps the saved handheld.
    device.handheld = {};
    device.name = "Renamed";
    CHECK(changeDevices(root, device, DeviceChange::edit) && loadDevices(root)[0].handheld.key == dan.key);
    device.serialPort = "ttyUSB1";
    CHECK(changeDevices(root, device, DeviceChange::edit) && loadDevices(root)[0].handheld.key == dan.key);
    device.mode = Mode::palmNetwork;
    CHECK(changeDevices(root, device, DeviceChange::edit) && loadDevices(root)[0].handheld.key == dan.key);
    device.host = "192.168.1.2";
    device.peer = "192.168.1.3";
    CHECK(changeDevices(root, device, DeviceChange::edit) && loadDevices(root)[0].handheld.key == dan.key);
    CHECK(changeDevices(root, device, DeviceChange::rememberSync) && loadDevices(root)[0].handheld.key == dan.key);
    device.handheld = dan;
    device.profileId = 2;
    device.profilePcId = 78;
    CHECK(changeDevices(root, device, DeviceChange::edit) && loadDevices(root)[0].handheld.key.isEmpty());
    return QFile::remove(file.fileName());
}

bool expected(const QString& root) {
    std::string error;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo home, other;
    CHECK(library.Open(root.toStdString(), error) && library.CreateProfile("Home", home, error) && library.CreateProfile("Other", other, error));
    SavedDevice device;
    device.id = "one";
    device.name = "My Palm";
    device.profileId = home.id;
    device.profilePcId = 77;
    CHECK(expectedHandheld(library, root, device).key.isEmpty());

    const auto assign = [&](const std::string& key, const std::string& name, qint64 profile, const std::string& kind) {
        frondSync::Assignment item;
        item.deviceKey = key;
        item.userName = name;
        item.profileId = profile;
        item.kind = kind;
        return library.UpdateAssignment(item, error);
    };
    CHECK(assign("palm:00009999:Sam", "Sam", other.id, "palm") && assign("winmo:ab", "", home.id, "winmo"));
    CHECK(expectedHandheld(library, root, device).key.isEmpty());
    CHECK(assign("palm:00001234:Dan", "Dan", home.id, "palm"));
    CHECK(expectedHandheld(library, root, device).key == dan.key && expectedHandheld(library, root, device).name == "Dan");
    device.mode = Mode::activeSync;
    CHECK(expectedHandheld(library, root, device).key == "winmo:ab");
    device.mode = Mode::palmNetwork;
    CHECK(assign("palm:00005678:Eve", "Eve", home.id, "palm"));
    CHECK(expectedHandheld(library, root, device).key.isEmpty());

    // Saved by another window after this one loaded its list.
    auto saved = device;
    saved.handheld = {"palm:00005678:Eve", "Eve"};
    CHECK(changeDevices(root, saved, DeviceChange::add));
    CHECK(expectedHandheld(library, root, device).key == saved.handheld.key);
    return true;
}

bool question() {
    CHECK(handheldQuestionText("My Palm", "Home", dan, {"palm:00005678:Sam", "Sam"})
              .startsWith("My Palm syncs with “Dan”, but “Sam” connected."));
    CHECK(handheldQuestionText("My Palm", "Home", dan, {"palm:0000abcd:Dan", "Dan"})
              .startsWith("My Palm syncs with “Dan (00001234)”, but “Dan (0000ABCD)” connected."));
    CHECK(handheldQuestionText("My Palm", "Home", dan, {}).contains("is new or was reset"));
    CHECK(handheldName("Ren\xe9") == QString::fromUtf8("René"));
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir data;
    return data.isValid() && savedDevices(data.path()) && expected(data.path()) && question() ? 0 : 1;
}
