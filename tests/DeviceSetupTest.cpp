#include <functional>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMap>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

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

// A USB cable is a serial cradle to 0.5.0, which reads the list and writes back the port's name.
bool usbDevice(const QString& root) {
    SavedDevice device;
    device.id = "usb";
    device.name = "TX";
    device.mode = Mode::palmUsb;
    device.profileId = 1;
    CHECK(changeDevices(root, device, DeviceChange::add));
    QFile file(root + "/devices.json");
    CHECK(file.open(QIODevice::ReadOnly));
    const auto data = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    const auto row = data.value("devices")[0].toObject();
    CHECK(data.value("version").toInt() == 1 && row.value("mode") == "palm-serial" && row.value("serialPort") == "usb:");
    CHECK(loadDevices(root)[0].mode == Mode::palmUsb && loadDevices(root)[0].serialPort.isEmpty());
    device.lastSync = QDateTime::currentDateTimeUtc();
    device.handheld = dan;
    CHECK(changeDevices(root, device, DeviceChange::rememberSync));
    CHECK(loadDevices(root)[0].lastSync.isValid() && loadDevices(root)[0].handheld.key == dan.key);
    return QFile::remove(file.fileName());
}

bool damagedDevices(const QString& root) {
    CHECK(setAsideDamagedDevices(root).isEmpty());
    const auto write = [&](const QByteArray& text) {
        QFile file(root + "/devices.json");
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };
    const auto kept = [&] { return QDir(root).entryList({"devices-damaged-*.json"}, QDir::Files); };
    CHECK(write(oldFile(1, 77)) && setAsideDamagedDevices(root).isEmpty() && loadDevices(root).size() == 1 && kept().isEmpty());
    const auto device = loadDevices(root)[0];

    const auto cut = oldFile(1, 77).chopped(20);
    CHECK(write(cut) && loadDevices(root).isEmpty());
    // Nothing is saved over it.
    CHECK(!changeDevices(root, device, DeviceChange::add));
    CHECK(setAsideDamagedDevices(root).contains(kept().value(0)) && kept().size() == 1);
    QFile file(root + '/' + kept()[0]);
    CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == cut);
    CHECK(changeDevices(root, device, DeviceChange::add) && loadDevices(root).size() == 1);

    // Another one in the same second gets its own name.
    CHECK(write("{}") && !setAsideDamagedDevices(root).isEmpty() && write("") && !setAsideDamagedDevices(root).isEmpty());
    CHECK(kept().size() == 3 && !QFile::exists(root + "/devices.json"));

    // A list from a newer version stays where it is.
    CHECK(write(R"({"version":2,"devices":[]})") && !setAsideDamagedDevices(root).isEmpty());
    CHECK(kept().size() == 3 && QFile::exists(root + "/devices.json"));
    return QFile::remove(root + "/devices.json");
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
    // An older Pocket PC is asked about, and one that was saved isn't taken for a newer one.
    device.mode = Mode::pocketPc;
    CHECK(expectedHandheld(library, root, device).key.isEmpty());
    auto pocket = device;
    pocket.id = "pocket";
    pocket.handheld = {"winmo:ab", "Sam"};
    CHECK(changeDevices(root, pocket, DeviceChange::add) && expectedHandheld(library, root, pocket).key == "winmo:ab");
    device.mode = Mode::activeSync;
    CHECK(expectedHandheld(library, root, device).key.isEmpty() && changeDevices(root, pocket, DeviceChange::remove));
    // Windows Mobile on a USB cable has the same handheld as over IP.
    device.mode = Mode::windowsMobileUsb;
    CHECK(expectedHandheld(library, root, device).key == "winmo:ab");
    // The profile's Palm is the expected one for another way to connect it too.
    auto cable = device;
    cable.id = "cable";
    cable.mode = Mode::palmUsb;
    cable.handheld = dan;
    CHECK(changeDevices(root, cable, DeviceChange::add));
    device.mode = Mode::palmNetwork;
    CHECK(expectedHandheld(library, root, device).key == dan.key && changeDevices(root, cable, DeviceChange::remove));
    CHECK(assign("palm:00005678:Eve", "Eve", home.id, "palm"));
    CHECK(expectedHandheld(library, root, device).key.isEmpty());

    // Saved by another window after this one loaded its list.
    auto saved = device;
    saved.handheld = {"palm:00005678:Eve", "Eve"};
    CHECK(changeDevices(root, saved, DeviceChange::add));
    CHECK(expectedHandheld(library, root, device).key == saved.handheld.key);
    return true;
}

bool changes(const QString& root) {
    SavedDevice first;
    first.id = "one";
    first.name = "First";
    first.mode = Mode::palmSerial;
    first.serialPort = "ttyUSB0";
    first.profileId = 1;
    first.profilePcId = 77;
    auto second = first;
    second.id = "two";
    second.name = "Second";
    CHECK(!changeDevices(root, first, DeviceChange::edit) && !changeDevices(root, first, DeviceChange::remove));
    CHECK(changeDevices(root, first, DeviceChange::add) && changeDevices(root, second, DeviceChange::add));
    CHECK(!changeDevices(root, first, DeviceChange::add) && loadDevices(root).size() == 2);

    // A handheld is remembered without a sync time, and an older time doesn't replace a newer one.
    first.handheld = dan;
    CHECK(changeDevices(root, first, DeviceChange::rememberSync));
    CHECK(loadDevices(root)[0].handheld.key == dan.key && !loadDevices(root)[0].lastSync.isValid());
    const auto time = QDateTime::fromString("2026-12-02T10:00:00Z", Qt::ISODate);
    first.lastSync = time;
    CHECK(changeDevices(root, first, DeviceChange::rememberSync) && loadDevices(root)[0].lastSync == time);
    first.lastSync = time.addDays(-1);
    CHECK(changeDevices(root, first, DeviceChange::rememberSync) && loadDevices(root)[0].lastSync == time);
    first.lastSync = {};
    CHECK(changeDevices(root, first, DeviceChange::rememberSync) && loadDevices(root)[0].lastSync == time);

    // The connection was changed in another window during the sync.
    auto moved = first;
    moved.serialPort = "ttyUSB1";
    CHECK(changeDevices(root, moved, DeviceChange::edit) && !loadDevices(root)[0].lastSync.isValid());
    first.lastSync = time;
    CHECK(!changeDevices(root, first, DeviceChange::rememberSync) && !loadDevices(root)[0].lastSync.isValid());

    {
        QLockFile lock(root + "/devices.json.lock");
        CHECK(lock.tryLock(0) && !changeDevices(root, second, DeviceChange::remove) && loadDevices(root).size() == 2);
    }
    CHECK(changeDevices(root, first, DeviceChange::remove) && loadDevices(root).size() == 1 && loadDevices(root)[0].id == "two");
    CHECK(!changeDevices(root, first, DeviceChange::rememberSync));

    // One bad row makes the whole list damaged, so nothing is dropped from it without a word.
    QFile file(root + "/devices.json");
    CHECK(file.open(QIODevice::ReadOnly));
    const auto good = QJsonDocument::fromJson(file.readAll()).object().value("devices")[0].toObject();
    file.close();
    const auto rejected = [&](const char* key, const QJsonValue& value) {
        auto bad = good;
        bad.insert("id", "three");
        bad.insert(QLatin1String(key), value);
        if (!file.open(QIODevice::WriteOnly)) return false;
        file.write(QJsonDocument(QJsonObject{{"version", 1}, {"devices", QJsonArray{good, bad}}}).toJson());
        file.close();
        return loadDevices(root).isEmpty() && !changeDevices(root, first, DeviceChange::add);
    };
    CHECK(rejected("id", "two") && rejected("id", "") && rejected("name", "") && rejected("mode", "usb") && rejected("profileId", 0));
    CHECK(!rejected("name", "Third") && loadDevices(root).size() == 2);
    return QFile::remove(root + "/devices.json");
}

bool serialPorts() {
    const QList<SerialPort> ports{{"ttyS10", {}, false}, {"ttyS4", {}, false}, {"ttyAMA0", {}, false},
                                  {"ttyS2", "Palm cradle", false}, {"ttyUSB10", "FT232R", true}, {"ttyUSB2", {}, true}};
    QComboBox box;
    box.setEditable(true);
    fillSerialPorts(&box, ports, {});
    QStringList names, labels;
    for (int i = 0; i < box.count(); ++i) {
        names << box.itemData(i).toString();
        labels << box.itemText(i);
    }
    CHECK(names == QStringList({"ttyUSB2", "ttyUSB10", "ttyAMA0", "ttyS2", "ttyS4", "ttyS10"}));
    CHECK(labels[0] == "ttyUSB2" && labels[1] == "ttyUSB10 (FT232R)" && labels[4] == "ttyS4 (Built-in serial port)");
    CHECK(chosenSerialPort(&box).isEmpty());
    fillSerialPorts(&box, {{"rfcomm0", {}, false}}, "rfcomm0");
    CHECK(chosenSerialPort(&box) == "rfcomm0" && box.currentText().contains("Bluetooth"));
    fillSerialPorts(&box, ports, "ttyS4");
    CHECK(box.currentIndex() == 4 && chosenSerialPort(&box) == "ttyS4");
    // Unplugged or typed in.
    fillSerialPorts(&box, ports, "ttyUSB7");
    CHECK(chosenSerialPort(&box) == "ttyUSB7");
    box.setCurrentText(" ttyS10 ");
    CHECK(chosenSerialPort(&box) == "ttyS10");
    return true;
}

void advance(QWidget* dialog) {
    dialog->findChild<QPushButton*>("setupNext")->click();
}

void finishSetup(QWidget* dialog) {
    auto* next = dialog->findChild<QPushButton*>("setupNext");
    for (int i=0; i<3 && next->isVisible(); ++i) advance(dialog);
    auto* save = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save);
    if (save->isVisible()) save->click();
}

bool dialogErrors(const QString& root) {
    bool passed = false;
    const auto steps = [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        CHECK(dialog);
        auto* error = dialog->findChild<QLabel*>("deviceSetupError");
        auto* save = dialog->findChild<QPushButton*>("setupNext");
        save->click();
        CHECK(error->isVisible());
        dialog->findChild<QLineEdit*>("deviceName")->setText("Palm");
        CHECK(!error->isVisible());
        dialog->findChild<QComboBox*>("deviceFamily")->setCurrentIndex(1);
        save->click();
        CHECK(dialog->findChild<QLineEdit*>("newDeviceProfile")->text()=="Palm");
        dialog->findChild<QComboBox*>("deviceConnection")->setCurrentIndex(0);
        save->click();
        CHECK(error->isVisible());
        dialog->findChild<QPushButton*>("setupBack")->click();
        dialog->findChild<QComboBox*>("deviceFamily")->setCurrentIndex(0);
        CHECK(!error->isVisible());
        return true;
    };
    QTimer::singleShot(0, [&] {
        passed = steps();
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    CHECK(!configureDevice(nullptr, root, nullptr));
    return passed;
}

// A saved port that isn't plugged in stays through Refresh and Save.
bool savedPort(const QString& root) {
    std::string error;
    frondSync::SyncLibrary library;
    CHECK(library.Open(root.toStdString(), error));
    const auto home = library.FindProfile("Home");
    frondSync::SyncProfile store;
    CHECK(home && store.Open(library.ProfilePath(*home), error));
    SavedDevice device;
    device.id = "one";
    device.name = "My Palm";
    device.mode = Mode::palmSerial;
    device.serialPort = "ttyUSB77";
    device.profileId = home->id;
    device.profilePcId = store.PcId();
    QTimer::singleShot(0, [] {
        auto* dialog = QApplication::activeModalWidget();
        for (auto* button : dialog->findChildren<QPushButton*>())
            if (button->text() == "Refresh ports") button->click();
        finishSetup(dialog);
    });
    const auto saved = configureDevice(nullptr, root, &device);
    CHECK(saved && saved->serialPort == "ttyUSB77");
    return true;
}

#ifdef FRONDLY_PALM_USB
// Nothing but a name and a profile is needed.
bool usbChoice(const QString& root) {
    bool passed = false;
    const auto steps = [&] {
        auto* dialog = QApplication::activeModalWidget();
        dialog->findChild<QLineEdit*>("deviceName")->setText("TX");
        advance(dialog);
        auto* connection = dialog->findChild<QComboBox*>("deviceConnection");
        CHECK(connection->findText("USB cable") >= 0);
        connection->setCurrentIndex(connection->findText("USB cable"));
        auto* usb = dialog->findChild<QComboBox*>("deviceUsbPort");
        CHECK(usb->isVisible());
        auto* profile = dialog->findChild<QComboBox*>("deviceProfile");
        profile->setCurrentText("Read-only, choose later");
        usb->addItem("USB port 2-3", "2-3");
        usb->setCurrentIndex(usb->count() - 1);
        CHECK(!dialog->findChild<QComboBox*>("deviceSerialPort")->isVisible());
        CHECK(!dialog->findChild<QLineEdit*>("deviceHost")->isVisible() && !dialog->findChild<QLineEdit*>("devicePeer")->isVisible());
        finishSetup(dialog);
        return true;
    };
    QTimer::singleShot(0, [&] {
        passed = steps();
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    const auto saved = configureDevice(nullptr, root, nullptr);
    CHECK(passed && saved && saved->mode == Mode::palmUsb && saved->serialPort == "2-3" && saved->host.isEmpty());
    CHECK(changeDevices(root, *saved, DeviceChange::add));
    CHECK(loadDevices(root).last().serialPort == "2-3" && !loadDevices(root).last().profileId);
    CHECK(changeDevices(root, *saved, DeviceChange::remove));
    return true;
}
#endif

// Every kind of device 0.6.0 saves loads and is written back as it was.
bool devicesFrom060(const QString& root) {
    const auto row = [](const char* id, const char* mode, const char* port, const char* host, const char* peer) {
        return QJsonObject{{"id", id}, {"name", id}, {"mode", mode}, {"profileId", 1}, {"profilePcId", 77}, {"serialPort", port},
                           {"host", host}, {"peer", peer}, {"lastSync", "2026-12-01T10:00:00Z"}};
    };
    auto known = row("mobile", "active-sync", "", "192.168.1.2", "192.168.1.3");
    known.insert("handheld", "winmo:abababababababababababababababab");
    known.insert("handheldName", "Sam");
    const QJsonArray rows{row("cradle", "palm-serial", "ttyUSB0", "", ""), row("cable", "palm-serial", "usb:", "", ""),
                          row("network", "palm-network", "", "192.168.1.2", "192.168.1.4"), known,
                          // Changed from a cradle, with the port still there.
                          row("changed", "active-sync", "ttyUSB0", "192.168.1.2", "192.168.1.5")};
    QFile file(root + "/devices.json");
    CHECK(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(QJsonObject{{"version", 1}, {"devices", rows}}).toJson()) > 0);
    file.close();
    const auto stored = [&] {
        if (!file.open(QIODevice::ReadOnly)) return QJsonArray{};
        const auto all = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        return all.value("version").toInt() == 1 ? all.value("devices").toArray() : QJsonArray{};
    };
    const auto devices = loadDevices(root);
    CHECK(devices.size() == 5 && devices[0].mode == Mode::palmSerial && devices[1].mode == Mode::palmUsb);
    CHECK(devices[2].mode == Mode::palmNetwork && devices[3].mode == Mode::activeSync && devices[4].mode == Mode::activeSync);
    CHECK(devices[3].handheld.key == "winmo:abababababababababababababababab");

    SavedDevice pocket;
    pocket.id = "pocket";
    pocket.name = "iPAQ";
    pocket.mode = Mode::pocketPc;
    pocket.profileId = 1;
    pocket.profilePcId = 77;
    for (const QString port : {"", "3-3.2"}) {
        pocket.serialPort = port;
        CHECK(changeDevices(root, pocket, DeviceChange::add));
        // 0.6.0 sets the list aside over a mode it doesn't know.
        const auto saved = stored();
        CHECK(saved.size() == 6 && saved[5].toObject().value("mode") == "active-sync");
        CHECK(saved[5].toObject().value("serialPort") == "pocket-pc-usb:" + port);
        CHECK(loadDevices(root)[5].mode == Mode::pocketPc && loadDevices(root)[5].serialPort == port);
        CHECK(!saved[5].toObject().contains("handheldModel"));
        CHECK(changeDevices(root, pocket, DeviceChange::remove) && stored() == rows);
    }

    // Windows Mobile on a USB cable has a mark of its own, beside a Pocket PC with the one it always had.
    CHECK(changeDevices(root, pocket, DeviceChange::add));
    auto mobile = pocket;
    mobile.id = "newer";
    mobile.mode = Mode::windowsMobileUsb;
    for (const QString port : {"", "3-1"}) {
        mobile.serialPort = port;
        CHECK(changeDevices(root, mobile, DeviceChange::add));
        const auto saved = stored();
        CHECK(saved.size() == 7 && saved[6].toObject().value("mode") == "active-sync" && saved[6].toObject().value("host") == "");
        CHECK(saved[6].toObject().value("serialPort") == "windows-mobile-usb:" + port);
        CHECK(saved[5].toObject().value("serialPort") == "pocket-pc-usb:3-3.2");
        CHECK(saved[6].toObject().keys() == rows[0].toObject().keys());
        const auto loaded = loadDevices(root);
        CHECK(loaded.size() == 7 && loaded[5].mode == Mode::pocketPc && loaded[6].mode == Mode::windowsMobileUsb && loaded[6].serialPort == port);
        for (int i = 0; i < 5; ++i) CHECK(loaded[i].mode == devices[i].mode && loaded[i].serialPort == devices[i].serialPort);
        mobile.lastSync = QDateTime::currentDateTimeUtc();
        CHECK(changeDevices(root, mobile, DeviceChange::rememberSync) && loadDevices(root)[6].lastSync.isValid());
        mobile.lastSync = {};
        CHECK(changeDevices(root, mobile, DeviceChange::remove));
    }
    CHECK(changeDevices(root, pocket, DeviceChange::remove) && stored() == rows);

    // The model is one more field, which 0.6.0 doesn't read. A device saved without one gets it later.
    pocket.handheld = {"winmo:cd", "Sam"};
    CHECK(changeDevices(root, pocket, DeviceChange::add) && loadDevices(root)[5].handheld.model.isEmpty());
    const auto without = stored()[5].toObject();
    pocket.handheld.model = "Made Up 1000";
    CHECK(changeDevices(root, pocket, DeviceChange::rememberSync) && loadDevices(root)[5].handheld.model == "Made Up 1000");
    auto with = stored()[5].toObject();
    CHECK(with.take("handheldModel") == "Made Up 1000" && with == without);
    pocket.name = "h1000";
    pocket.handheld = {};
    CHECK(changeDevices(root, pocket, DeviceChange::edit) && loadDevices(root)[5].handheld.model == "Made Up 1000");
    CHECK(changeDevices(root, pocket, DeviceChange::remove) && stored() == rows);

    // Whether memos go too is another. A list from before has none, which is off, and other kinds of handheld don't get it.
    auto old = without;
    old.remove("sendMemos");
    CHECK(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(QJsonObject{{"version", 1}, {"devices", QJsonArray{old}}}).toJson()) > 0);
    file.close();
    pocket = loadDevices(root).value(0);
    CHECK(pocket.id == "pocket" && !pocket.sendMemos);
    pocket.sendMemos = true;
    CHECK(changeDevices(root, pocket, DeviceChange::edit) && loadDevices(root)[0].sendMemos);
    pocket.sendMemos = false;
    pocket.lastSync = QDateTime::currentDateTimeUtc();
    CHECK(changeDevices(root, pocket, DeviceChange::rememberSync) && loadDevices(root)[0].sendMemos);
    CHECK(changeDevices(root, pocket, DeviceChange::edit) && !loadDevices(root)[0].sendMemos && stored()[0].toObject().value("sendMemos") == false);
    pocket.mode = Mode::activeSync;
    pocket.sendMemos = true;
    CHECK(changeDevices(root, pocket, DeviceChange::edit) && !stored()[0].toObject().contains("sendMemos"));
    return QFile::remove(file.fileName());
}

#ifdef FRONDLY_POCKET_PC
// Like the others in the dialog, with a USB port in place of addresses.
bool pocketPcChoice(const QString& root) {
    const PocketPcPort older{"3-3.2", false, {}, 0, "/dev/ttyUSB1"}, newer{"3-1", true, {}, 0, "/dev/ttyUSB0"};
    QComboBox box;
    fillPocketPcPorts(&box, {newer, older}, false, {});
    CHECK(box.count() == 2 && box.currentText() == "Any" && box.itemData(1).toString() == "3-3.2");
    const PocketPcPort extra{"3-2:1.2 (1234:5678)", false, {}, 2, "/dev/ttyUSB2", true};
    for (bool mobile : {false, true}) {
        fillPocketPcPorts(&box, {extra}, mobile, {});
        CHECK(box.currentText() == "Any" && box.itemData(1).toString() == extra.socket);
        fillPocketPcPorts(&box, {extra}, mobile, extra.socket);
        CHECK(box.currentData().toString() == extra.socket);
    }
    // The saved one stays while it's unplugged.
    fillPocketPcPorts(&box, {}, false, "3-9");
    CHECK(box.currentText() == "USB port 3-9" && box.currentData().toString() == "3-9");
    fillPocketPcPorts(&box, {newer, older}, true, {});
    CHECK(box.count() == 2 && box.currentText() == "Any" && box.itemData(1).toString() == "3-1");

    bool passed = false;
    const auto steps = [&] {
        auto* dialog = QApplication::activeModalWidget();
        dialog->findChild<QLineEdit*>("deviceName")->setText("iPAQ");
        auto* family = dialog->findChild<QComboBox*>("deviceFamily");
        CHECK(!dialog->findChild<QComboBox*>("deviceUsbPort")->isVisible());
        family->setCurrentIndex(family->findText("Pocket PC 2003"));
        advance(dialog);
        CHECK(dialog->findChild<QComboBox*>("deviceConnection")->currentText() == "USB cable");
        CHECK(dialog->findChild<QComboBox*>("deviceUsbPort")->isVisible() && !dialog->findChild<QComboBox*>("deviceSerialPort")->isVisible());
        CHECK(!dialog->findChild<QLineEdit*>("deviceHost")->isVisible() && !dialog->findChild<QLineEdit*>("devicePeer")->isVisible());
        finishSetup(dialog);
        return true;
    };
    QTimer::singleShot(0, [&] {
        passed = steps();
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    const auto saved = configureDevice(nullptr, root, nullptr);
    CHECK(passed && saved && saved->mode == Mode::pocketPc && saved->serialPort.isEmpty() && saved->host.isEmpty());
    return true;
}

// On for a profile without memos or a Palm. Another profile changes it until it's clicked.
bool memosChoice() {
    QTemporaryDir folder;
    const auto root = folder.path();
    std::string error;
    frondSync::SyncLibrary library;
    CHECK(library.Open(root.toStdString(), error));
    QMap<QString, SavedDevice> on;
    for (const char* name : {"Empty", "Memos", "Palm"}) {
        frondSync::ProfileInfo info;
        frondSync::SyncProfile store;
        CHECK(library.CreateProfile(name, info, error) && store.Open(library.ProfilePath(info), error));
        auto& device = on[name];
        device.id = device.name = name;
        device.mode = Mode::pocketPc;
        device.profileId = info.id;
        device.profilePcId = store.PcId();
        if (device.name != "Memos") continue;
        frondSync::PimRecord memo;
        memo.kind = frondSync::PimKind::memos;
        memo.fields = {{"text", "Shovel"}};
        CHECK(store.SavePimRecord(memo, error));
    }
    auto palm = on["Palm"];
    palm.mode = Mode::palmUsb;
    CHECK(changeDevices(root, palm, DeviceChange::add));

    bool passed = false;
    QCheckBox* box{};
    const auto show = [&](const std::function<bool(QDialog*)>& steps, const SavedDevice* existing) {
        passed = false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            box = dialog ? dialog->findChild<QCheckBox*>("deviceSendMemos") : nullptr;
            passed = box && steps(dialog);
            if (passed) finishSetup(dialog);
            if (auto* open = qobject_cast<QDialog*>(QApplication::activeModalWidget())) open->reject();
        });
        return configureDevice(nullptr, root, existing);
    };
    // The box after picking a profile.
    const auto with = [&](QDialog* dialog, const QString& name) {
        auto* profile = dialog->findChild<QComboBox*>("deviceProfile");
        profile->setCurrentIndex(profile->findText(name));
        return box->isChecked();
    };
    const auto pocketPc = [](QDialog* dialog) {
        dialog->findChild<QLineEdit*>("deviceName")->setText("iPAQ");
        auto* family = dialog->findChild<QComboBox*>("deviceFamily");
        family->setCurrentIndex(family->findText("Pocket PC 2003"));
    };
    auto saved = show([&](QDialog* dialog) {
        CHECK(!box->isVisible());
        dialog->findChild<QComboBox*>("deviceFamily")->setCurrentIndex(1);
        CHECK(!box->isVisible());
        pocketPc(dialog);
        advance(dialog);
        advance(dialog);
        CHECK(box->isVisible() && box->text().remove('&') == "Send this profile's memos to the handheld");
        CHECK(with(dialog, "Empty") && !with(dialog, "Memos") && !with(dialog, "Palm") && with(dialog, "New profile…") && !with(dialog, "Memos"));
        CHECK(with(dialog, "Empty"));
        return true;
    }, nullptr);
    CHECK(passed && saved && saved->sendMemos);
    // Clicked, which another profile doesn't change.
    saved = show([&](QDialog* dialog) {
        pocketPc(dialog);
        CHECK(!with(dialog, "Memos"));
        box->click();
        CHECK(with(dialog, "Empty") && with(dialog, "Palm"));
        return true;
    }, nullptr);
    CHECK(passed && saved && saved->sendMemos);
    // Not for another kind of handheld.
    saved = show([&](QDialog* dialog) {
        pocketPc(dialog);
        CHECK(with(dialog, "Empty"));
        dialog->findChild<QComboBox*>("deviceFamily")->setCurrentIndex(1);
        dialog->findChild<QComboBox*>("deviceConnection")->setCurrentIndex(1);
        return true;
    }, nullptr);
    CHECK(passed && saved && saved->mode == Mode::windowsMobileUsb && !saved->sendMemos);

    // A saved one keeps what it has with its own profile.
    const auto& off = on["Empty"];
    saved = show([&](QDialog* dialog) {
        CHECK(box->isVisible() && !box->isChecked());
        return !with(dialog, "Memos") && !with(dialog, "Empty");
    }, &off);
    CHECK(passed && saved && !saved->sendMemos);
    auto sends = on["Memos"];
    sends.sendMemos = true;
    saved = show([&](QDialog* dialog) { return box->isChecked() && !with(dialog, "Palm") && with(dialog, "Memos"); }, &sends);
    CHECK(passed && saved && saved->sendMemos);
    // A Palm changed to a Pocket PC isn't in its own way.
    saved = show([&](QDialog* dialog) {
        pocketPc(dialog);
        return box->isChecked();
    }, &palm);
    CHECK(passed && saved && saved->sendMemos);
    return true;
}

// Windows Mobile has addresses or a USB port.
bool windowsMobileChoice(const QString& root) {
    bool passed = false;
    const auto show = [&](const std::function<bool(QDialog*)>& steps, const SavedDevice* existing) {
        passed = false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            passed = dialog && steps(dialog);
            if (auto* open = qobject_cast<QDialog*>(QApplication::activeModalWidget())) open->reject();
        });
        return configureDevice(nullptr, root, existing);
    };
    const auto box = [](QDialog* dialog, const char* name) { return dialog->findChild<QComboBox*>(name); };
    // Whether only the addresses show, or only the USB port.
    const auto shows = [&](QDialog* dialog, bool addresses) {
        return dialog->findChild<QLineEdit*>("deviceHost")->isVisible() == addresses && dialog->findChild<QLineEdit*>("devicePeer")->isVisible() == addresses &&
               box(dialog, "deviceUsbPort")->isVisible() != addresses && !box(dialog, "deviceSerialPort")->isVisible();
    };
    const auto save = [](QDialog* dialog) { finishSetup(dialog); };
    auto saved = show([&](QDialog* dialog) {
        dialog->findChild<QLineEdit*>("deviceName")->setText("rx");
        box(dialog, "deviceFamily")->setCurrentIndex(box(dialog, "deviceFamily")->findText("Windows Mobile"));
        advance(dialog);
        auto* connection = box(dialog, "deviceConnection");
        CHECK(connection->count() == 3 && connection->itemData(2).toInt() == int(Mode::windowsMobileIr) && connection->itemText(0).contains("PPP, RNDIS") && connection->itemText(1) == "USB cable");
        CHECK(connection->currentIndex() == 0 && shows(dialog, true));
        connection->setCurrentIndex(1);
        CHECK(shows(dialog, false) && box(dialog, "deviceUsbPort")->currentText() == "Any");
        advance(dialog);
        advance(dialog);
        auto* test = dialog->findChild<QCheckBox*>("testReadOnly");
        CHECK(test && test->isVisible());
        test->click();
        save(dialog);
        return true;
    }, nullptr);
    CHECK(passed && saved && saved->testReadOnly && saved->mode == Mode::windowsMobileUsb && saved->serialPort.isEmpty() && saved->host.isEmpty() && saved->peer.isEmpty());

    // Its port stays while it's unplugged, and isn't offered for the older kind.
    saved->serialPort = "3-9";
    const auto edited = show([&](QDialog* dialog) {
        CHECK(box(dialog, "deviceFamily")->currentText() == "Windows Mobile" && box(dialog, "deviceConnection")->currentText() == "USB cable");
        auto* cable = box(dialog, "deviceUsbPort");
        CHECK(shows(dialog, false) && cable->currentData() == "3-9");
        box(dialog, "deviceFamily")->setCurrentIndex(2);
        CHECK(shows(dialog, false) && cable->findData("3-9") < 0 && cable->currentText() == "Any");
        box(dialog, "deviceFamily")->setCurrentIndex(1);
        CHECK(shows(dialog, true));
        box(dialog, "deviceConnection")->setCurrentIndex(1);
        CHECK(cable->currentData() == "3-9");
        save(dialog);
        return true;
    }, &*saved);
    CHECK(passed && edited && edited->mode == Mode::windowsMobileUsb && edited->serialPort == "3-9");

    // Changed to addresses, which leaves nothing of the USB port.
    const auto network = show([&](QDialog* dialog) {
        box(dialog, "deviceConnection")->setCurrentIndex(0);
        dialog->findChild<QLineEdit*>("deviceHost")->setText("192.168.1.2");
        dialog->findChild<QLineEdit*>("devicePeer")->setText("192.168.1.3");
        save(dialog);
        return true;
    }, &*saved);
    CHECK(passed && network && network->mode == Mode::activeSync && network->peer == "192.168.1.3" && network->serialPort != "3-9");
    return true;
}
#endif

bool infraredSetup(const QString& root) {
    const auto pin = QString("ab").repeated(32);
    for (auto mode : {Mode::palmIr,Mode::pocketPcIr,Mode::windowsMobileIr}) {
        for (bool network : {false,true}) {
            SavedDevice device;
            device.mode = mode;
            device.id = "ir";
            device.name = "IR";
            device.serialPort = network ? "" : "ttyACM8";
            device.host = network ? "pollen.local" : "";
            device.peer = network ? pin : "";
            CHECK(changeDevices(root,device,DeviceChange::add));
            auto restored = loadDevices(root).last();
            CHECK(restored.mode == mode && restored.serialPort == device.serialPort &&
                  restored.host == device.host && restored.peer == device.peer);
            CHECK(changeDevices(root,device,DeviceChange::remove));
#if defined(FRONDLY_SERIAL) && defined(FRONDLY_POCKET_PC)
            bool correct = false;
            QTimer::singleShot(0,[&] {
                auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                correct = d->findChild<QComboBox*>("deviceSerialPort")->isVisible() != network &&
                    d->findChild<QLineEdit*>("pollenFingerprint")->isVisible() == network;
                d->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
                if (d->isVisible()) d->reject();
            });
            auto edited = configureDevice(nullptr,root,&restored);
            CHECK(correct && edited && edited->mode == mode && edited->serialPort == device.serialPort &&
                  edited->host == device.host && edited->peer == device.peer);
#endif
        }
    }
    return true;
}

bool question() {
    CHECK(handheldQuestionText("My Palm", "Home", dan, {"palm:00005678:Sam", "Sam"})
              .startsWith("My Palm syncs with “Dan”, but “Sam” connected."));
    CHECK(handheldQuestionText("My Palm", "Home", dan, {"palm:0000abcd:Dan", "Dan"})
              .startsWith("My Palm syncs with “Dan (00001234)”, but “Dan (0000ABCD)” connected."));
    CHECK(handheldQuestionText("My Palm", "Home", dan, {}).contains("is new or was reset"));
    // An older Pocket PC.
    const Handheld sam{"winmo:cdcdcdcdcdcdcdcdcdcdcdcdcdcdcdcd", "Sam", "Made Up 1000"};
    const auto first = handheldQuestionText("iPAQ", "Home", {}, sam);
    CHECK(first.startsWith("“Sam (Made Up 1000)” connected for the first time.") && first.contains("Use it as iPAQ? Its records sync with the Home profile."));
    CHECK(handheldQuestionText("iPAQ", "Home", {"winmo:00", "Eve"}, sam).contains("Its records sync"));
    CHECK(handheldQuestionText("rx", "Home", {}, sam).contains("Use it as rx? Its records sync with the Home profile."));
    // Two with one name, the saved one with and without its model.
    CHECK(handheldQuestionText("iPAQ", "Home", {"winmo:abababababababababababababababab", "Sam"}, sam)
              .startsWith("iPAQ syncs with “Sam (ABABABAB)”, but “Sam (Made Up 1000) (CDCDCDCD)” connected."));
    CHECK(handheldQuestionText("iPAQ", "Home", {"winmo:abababababababababababababababab", "Sam", "Made Up 1000"}, sam)
              .startsWith("iPAQ syncs with “Sam (Made Up 1000) (ABABABAB)”, but “Sam (Made Up 1000) (CDCDCDCD)” connected."));
    // Two with one ID.
    CHECK(handheldQuestionText("iPAQ", "Home", {sam.key, "Sam", "Made Up 2000"}, sam)
              .startsWith("iPAQ syncs with “Sam (Made Up 2000)”, but “Sam (Made Up 1000)” connected."));
    CHECK(handheldName("Ren\xe9") == QString::fromUtf8("René"));
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir data;
    if (!data.isValid() || !savedDevices(data.path()) || !usbDevice(data.path()) || !devicesFrom060(data.path()) || !damagedDevices(data.path()) || !changes(data.path()) || !serialPorts()) return 1;
    if (!infraredSetup(data.path())) return 1;
    if (!expected(data.path()) || !question() || !dialogErrors(data.path())) return 1;
#ifdef FRONDLY_SERIAL
    if (!savedPort(data.path())) return 1;
#endif
#ifdef FRONDLY_POCKET_PC
    if (!pocketPcChoice(data.path()) || !memosChoice() || !windowsMobileChoice(data.path())) return 1;
#endif
#ifdef FRONDLY_PALM_USB
    if (!usbChoice(data.path())) return 1;
#endif
    return 0;
}
