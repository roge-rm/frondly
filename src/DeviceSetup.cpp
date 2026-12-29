#include "DeviceSetup.h"
#ifdef FRONDLY_PALM_USB
#include "PalmUsb.h"
#endif
#include "sync/ActiveSyncFiles.h"

#include <QCollator>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QLockFile>

#include <QPushButton>
#include <QSaveFile>
#include <QStackedWidget>
#include <QUrl>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <tuple>
#ifdef FRONDLY_SERIAL
#include <QSerialPortInfo>
#endif

#include "sync/SyncStore.h"

namespace {

using Mode = DeviceConnection::Mode;

// Older versions reject the whole list over a zero profile ID. A zero PC ID keeps sync disabled.
constexpr qint64 readOnlyProfile = 9007199254740991LL;  // Largest safe JSON integer.

QString deviceFile(const QString& syncRoot) {
    return QDir(syncRoot).filePath("devices.json");
}

// A USB cable is saved as a serial cradle on this port. Frondly 0.5.0 drops the whole list over a mode it doesn't know.
const QString usbPort = QStringLiteral("usb:");

// An older Pocket PC is saved as ActiveSync with this and its USB port, for the same reason. 0.6.0 then asks for addresses.
const QString pocketPcPort = QStringLiteral("pocket-pc-usb:");
// The same for Windows Mobile 5 and later on a USB cable.
const QString windowsMobilePort = QStringLiteral("windows-mobile-usb:");

QString modeKey(Mode mode) {
    switch (mode) {
        case Mode::palmIr:
        case Mode::palmUsb:
        case Mode::palmSerial: return "palm-serial";
        case Mode::pocketPcIr:
        case Mode::windowsMobileIr:
        case Mode::pocketPc:
        case Mode::windowsMobileUsb:
        case Mode::activeSync: return "active-sync";
        case Mode::palmNetwork: return "palm-network";
    }
    return {};
}

std::optional<Mode> readMode(const QString& key) {
    for (const auto mode : {Mode::palmNetwork, Mode::palmSerial, Mode::activeSync}) {
        if (key == modeKey(mode)) return mode;
    }
    return std::nullopt;
}

bool validAddress(const QHostAddress& address) {
    return address.protocol() == QAbstractSocket::IPv4Protocol && address != QHostAddress::AnyIPv4 &&
           !address.isMulticast() && address != QHostAddress::Broadcast;
}

std::optional<QList<SavedDevice>> readDevices(const QString& syncRoot, bool* damaged = nullptr) {
    QFile file(deviceFile(syncRoot));
    if (!file.exists()) return QList<SavedDevice>{};
    if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
    const auto bytes = file.readAll();
    if (file.error() != QFileDevice::NoError) return std::nullopt;
    const auto data = QJsonDocument::fromJson(bytes).object();
    // A list from a newer Frondly isn't damaged.
    if (damaged) *damaged = data.value("version").toInt() <= 1;
    if (data.value("version").toInt() != 1 || !data.value("devices").isArray()) return std::nullopt;

    QList<SavedDevice> devices;
    QSet<QString> ids;
    for (const auto& value : data.value("devices").toArray()) {
        const auto row = value.toObject();
        const auto mode = readMode(row.value("mode").toString());
        SavedDevice device;
        device.id = row.value("id").toString();
        device.name = row.value("name").toString();
        device.profileId = row.value("profileId").toInteger();
        device.profilePcId = uint32_t(row.value("profilePcId").toInteger());
        if (!mode || device.id.isEmpty() || device.name.isEmpty() || device.profileId <= 0 || ids.contains(device.id))
            return std::nullopt;
        if (device.profileId == readOnlyProfile && !device.profilePcId) device.profileId = 0;
        device.mode = *mode;
        device.serialPort = row.value("serialPort").toString();
        if (device.mode == Mode::palmSerial && device.serialPort.startsWith("pollen-palm:")) {
            device.mode = Mode::palmIr;
            device.serialPort.remove(0,12);
        } else if (device.mode == Mode::activeSync && device.serialPort.startsWith("pollen-ppc:")) {
            device.mode = Mode::pocketPcIr;
            device.serialPort.remove(0,11);
        } else if (device.mode == Mode::activeSync && device.serialPort.startsWith("pollen-wm:")) {
            device.mode = Mode::windowsMobileIr;
            device.serialPort.remove(0,10);
        }
        if (device.mode == Mode::palmSerial && device.serialPort == usbPort) {
            device.mode = Mode::palmUsb;
            device.serialPort = row.value("palmSocket").toString();
        }
        if (device.mode == Mode::activeSync && device.serialPort.startsWith(pocketPcPort)) {
            device.mode = Mode::pocketPc;
            device.serialPort.remove(0, pocketPcPort.size());
        } else if (device.mode == Mode::activeSync && device.serialPort.startsWith(windowsMobilePort)) {
            device.mode = Mode::windowsMobileUsb;
            device.serialPort.remove(0, windowsMobilePort.size());
        }
        device.host = row.value("host").toString();
        device.peer = row.value("peer").toString();
        device.lastSync = QDateTime::fromString(row.value("lastSync").toString(), Qt::ISODate);
        device.handheld = {row.value("handheld").toString(), row.value("handheldName").toString(), row.value("handheldModel").toString()};
        device.sendMemos = DeviceConnection::legacy(device.mode) && row.value("sendMemos").toBool();
        ids.insert(device.id);
        devices.append(device);
    }
    return devices;
}

bool builtIn(const SerialPort& port) {
    return !port.usb && port.description.isEmpty() && port.name.startsWith("ttyS");
}

QString portLabel(const SerialPort& port) {
    if (port.name.startsWith("rfcomm")) return QCoreApplication::translate("DeviceSetup", "%1 (Bluetooth)").arg(port.name);
    const auto description = builtIn(port) ? QCoreApplication::translate("DeviceSetup", "Built-in serial port") : port.description;
    return description.isEmpty() ? port.name : QStringLiteral("%1 (%2)").arg(port.name, description);
}

#ifdef FRONDLY_SERIAL
QList<SerialPort> serialPorts() {
    QList<SerialPort> ports;
    for (const auto& info : QSerialPortInfo::availablePorts()) {
        auto description = info.description().trimmed();
        if (description.isEmpty()) description = info.manufacturer().trimmed();
        ports.append({info.portName(), description, info.hasVendorIdentifier()});
    }
#ifdef Q_OS_LINUX
    for (const auto& name : QDir("/dev").entryList({"rfcomm[0-9]*"}, QDir::System)) {
        if (std::none_of(ports.begin(), ports.end(), [&](const auto& port) { return port.name == name; }))
            ports.append({name, {}, false});
    }
#endif
    return ports;
}
#endif

}  // namespace

void sortSerialPorts(QList<SerialPort>& ports) {
    // The C locale has no numeric order, so ttyUSB10 would come before ttyUSB2.
    QCollator order(QLocale(QLocale::English));
    order.setNumericMode(true);
    std::stable_sort(ports.begin(), ports.end(), [&](const auto& a, const auto& b) {
        const auto rank = [](const SerialPort& port) { return port.usb ? 0 : builtIn(port) ? 2 : 1; };
        return std::make_tuple(rank(a), order.compare(a.name, b.name)) < std::make_tuple(rank(b), 0);
    });
}

void fillSerialPorts(QComboBox* box, QList<SerialPort> ports, const QString& current) {
    sortSerialPorts(ports);
    box->clear();
    for (const auto& port : ports) box->addItem(portLabel(port), port.name);
    if (current.isEmpty()) {
        if (ports.size() > 1) box->setCurrentIndex(-1);
        return;
    }
    if (const int index = box->findData(current); index >= 0) box->setCurrentIndex(index);
    else box->setCurrentText(current);
}

static void fillUsbSockets(QComboBox* box, const QStringList& sockets, const QString& current) {
    const auto label = [](const QString& socket) { return QCoreApplication::translate("DeviceSetup", "USB port %1").arg(socket); };
    box->clear();
    box->addItem(QCoreApplication::translate("DeviceSetup", "Any"), QString{});
    for (const auto& socket : sockets) box->addItem(label(socket), socket);
    if (box->findData(current) < 0) box->addItem(label(current), current);
    box->setCurrentIndex(box->findData(current));
}

void fillPocketPcPorts(QComboBox* box, const QList<PocketPcPort>& ports, bool newer, const QString& current) {
    QStringList sockets;
    for (const auto& port : ports)
        if (port.manual || port.newer == newer) sockets.append(port.socket);
    fillUsbSockets(box, sockets, current);
}

QString chosenSerialPort(const QComboBox* box) {
    const auto text = box->currentText().trimmed();
    const int index = box->findText(text, Qt::MatchFixedString);
    return index >= 0 ? box->itemData(index).toString() : text;
}

QString deviceConnectionName(DeviceConnection::Mode mode) {
    switch (mode) {
        case Mode::palmIr:
        case Mode::pocketPcIr:
        case Mode::windowsMobileIr: return QObject::tr("Infrared via Pollen");
        case Mode::palmSerial: return QObject::tr("Serial cradle");
        case Mode::pocketPc:
        case Mode::windowsMobileUsb:
        case Mode::palmUsb: return QObject::tr("USB cable");
        case Mode::activeSync: return QObject::tr("ActiveSync over IP");
        case Mode::palmNetwork: return QObject::tr("Network HotSync");
    }
    return {};
}

QList<SavedDevice> loadDevices(const QString& syncRoot) {
    return readDevices(syncRoot).value_or(QList<SavedDevice>{});
}

QString setAsideDamagedDevices(const QString& syncRoot) {
    if (readDevices(syncRoot)) return {};
    const auto tr = [](const char* text) { return QCoreApplication::translate("DeviceSetup", text); };
    const auto unread = tr("The saved handhelds could not be read from %1.").arg(QDir::toNativeSeparators(deviceFile(syncRoot)));
    QLockFile lock(deviceFile(syncRoot) + ".lock");
    if (!lock.tryLock(1000)) return unread;
    // Another window may have replaced it in the meantime.
    bool damaged = false;
    if (readDevices(syncRoot, &damaged)) return {};
    if (!damaged) return unread;
    const auto stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    auto kept = QDir(syncRoot).filePath("devices-damaged-" + stamp + ".json");
    for (int i = 2; QFile::exists(kept); ++i)
        kept = QDir(syncRoot).filePath(QStringLiteral("devices-damaged-%1-%2.json").arg(stamp).arg(i));
    if (!QFile::rename(deviceFile(syncRoot), kept)) return unread;
    return tr("The list of saved handhelds is damaged. Add your handhelds again. The damaged list was kept as %1.")
        .arg(QDir::toNativeSeparators(kept));
}

std::optional<QList<SavedDevice>> changeDevices(const QString& syncRoot, const SavedDevice& device, DeviceChange change) {
    if (!QDir().mkpath(syncRoot)) return std::nullopt;
    QLockFile lock(deviceFile(syncRoot) + ".lock");
    if (!lock.tryLock(100)) return std::nullopt;
    auto devices = readDevices(syncRoot);
    if (!devices) return std::nullopt;
    auto row = std::find_if(devices->begin(), devices->end(), [&](const auto& saved) { return saved.id == device.id; });
    if (change == DeviceChange::add) {
        if (row != devices->end()) return std::nullopt;
        devices->append(device);
    } else {
        if (row == devices->end()) return std::nullopt;
        switch (change) {
        case DeviceChange::edit: {
            auto edited = device;
            if (row->profilePcId == device.profilePcId && row->mode == device.mode &&
                row->serialPort == device.serialPort && row->host == device.host && row->peer == device.peer)
                edited.lastSync = row->lastSync;
            else edited.lastSync = {};
            const bool sameProfile = row->profileId == device.profileId && row->profilePcId == device.profilePcId;
            edited.handheld = sameProfile ? row->handheld : Handheld{};
            *row = std::move(edited);
            break;
        }
        case DeviceChange::remove: devices->erase(row); break;
        case DeviceChange::rememberSync:
            if (row->profileId != device.profileId || row->profilePcId != device.profilePcId || row->mode != device.mode ||
                row->serialPort != device.serialPort || row->host != device.host || row->peer != device.peer)
                return std::nullopt;
            if (!row->lastSync.isValid() || row->lastSync < device.lastSync) row->lastSync = device.lastSync;
            if (!device.handheld.key.isEmpty()) row->handheld = device.handheld;
            break;
        case DeviceChange::add: break;
        }
    }
    QJsonArray rows;
    for (const auto& device : *devices) {
        QJsonObject saved{
            {"id", device.id}, {"name", device.name}, {"mode", modeKey(device.mode)},
            {"profileId", device.profileId ? device.profileId : readOnlyProfile}, {"profilePcId", qint64(device.profilePcId)},
            {"serialPort", device.mode == Mode::palmIr ? "pollen-palm:" + device.serialPort
                : device.mode == Mode::pocketPcIr ? "pollen-ppc:" + device.serialPort
                : device.mode == Mode::windowsMobileIr ? "pollen-wm:" + device.serialPort
                : device.mode == Mode::palmUsb ? usbPort
                : device.mode == Mode::pocketPc ? pocketPcPort + device.serialPort
                : device.mode == Mode::windowsMobileUsb ? windowsMobilePort + device.serialPort : device.serialPort},
            {"host", device.host}, {"peer", device.peer}, {"lastSync", device.lastSync.toUTC().toString(Qt::ISODate)}
        };
        if (device.mode == Mode::palmUsb && !device.serialPort.isEmpty()) saved.insert("palmSocket", device.serialPort);
        if (!device.handheld.key.isEmpty()) {
            saved.insert("handheld", device.handheld.key);
            saved.insert("handheldName", device.handheld.name);
            if (!device.handheld.model.isEmpty()) saved.insert("handheldModel", device.handheld.model);
        }
        if (DeviceConnection::legacy(device.mode)) saved.insert("sendMemos", device.sendMemos);
        rows.append(saved);
    }
    QSaveFile file(deviceFile(syncRoot));
    const auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"devices", rows}}).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) return std::nullopt;
    return devices;
}

std::optional<SavedDevice> configureDevice(QWidget* parent, const QString& syncRoot, const SavedDevice* existing) {
    const auto tr = [](const char* text) { return QCoreApplication::translate("DeviceSetup", text); };
    QDialog dialog(parent);
    dialog.setWindowTitle(existing ? tr("Edit device") : tr("Add device"));
    dialog.setMinimumWidth(470);
    auto* layout = new QVBoxLayout(&dialog);
    auto* pages = new QStackedWidget(&dialog);
    layout->addWidget(pages);
    const auto page = [&](const QString& title) {
        auto* pane = new QWidget;
        pages->addWidget(pane);
        auto* fields = new QFormLayout(pane);
        fields->setRowWrapPolicy(QFormLayout::WrapLongRows);
        if (!existing) {
            auto* heading = new QLabel(title);
            heading->setObjectName("deviceTitle");
            fields->addRow(heading);
        }
        return fields;
    };
    auto* identity = page(tr("1 of 4 · Handheld"));
    auto* form = existing ? identity : page(tr("2 of 4 · Connection"));
    auto* data = existing ? identity : page(tr("3 of 4 · Personal data"));
    QLabel* summary = nullptr;
    QCheckBox* test = nullptr;
    if (!existing) {
        auto* ready = page(tr("4 of 4 · Ready"));
        summary = new QLabel;
        summary->setTextFormat(Qt::PlainText);
        summary->setWordWrap(true);
        test = new QCheckBox(tr("Connect read-only after saving"));
        test->setObjectName("testReadOnly");
        ready->addRow(summary);
        ready->addRow(test);
    }

    auto* family = new QComboBox(&dialog);
    family->setObjectName("deviceFamily");
    family->addItem(tr("Palm"));
    family->addItem(tr("Windows Mobile"));
#ifdef FRONDLY_POCKET_PC
    family->addItem(tr("Pocket PC 2003"));
#else
    if (existing && DeviceConnection::legacy(existing->mode)) family->addItem(tr("Pocket PC 2003"));
#endif
    identity->addRow(tr("&Handheld"), family);

    auto* name = new QLineEdit(&dialog);
    name->setObjectName("deviceName");
    identity->addRow(tr("&Device name"), name);

    auto* connection = new QComboBox(&dialog);
    connection->setObjectName("deviceConnection");
    form->addRow(tr("&Connection"), connection);
    auto* details = new QGroupBox(tr("Connection details"));
    form->addRow(details);
    form = new QFormLayout(details);
    form->setRowWrapPolicy(QFormLayout::WrapLongRows);

    auto* bridge = new QComboBox(&dialog);
    bridge->setObjectName("pollenTransport");
#ifdef FRONDLY_SERIAL
    bridge->addItem(tr("USB"),false);
#endif
    bridge->addItem(tr("Network"),true);
    form->addRow(tr("Pollen connection"),bridge);
    auto* address = new QLineEdit(&dialog);
    address->setObjectName("pollenAddress");
    form->addRow(tr("Pollen host or address"),address);
    auto* fingerprint = new QLineEdit(&dialog);
    fingerprint->setObjectName("pollenFingerprint");
    form->addRow(tr("Certificate SHA-256"),fingerprint);
    if (existing && DeviceConnection::infrared(existing->mode)) {
        bridge->setCurrentIndex(bridge->findData(!existing->host.isEmpty()));
        address->setText(existing->host);
        fingerprint->setText(existing->peer);
    }

    auto* portRow = new QWidget(&dialog);
    auto* portLayout = new QHBoxLayout(portRow);
    portLayout->setContentsMargins(0, 0, 0, 0);
    auto* port = new QComboBox(portRow);
    port->setEditable(true);
    port->lineEdit()->setPlaceholderText(tr("Choose or enter a serial port"));
    port->setInsertPolicy(QComboBox::NoInsert);
    // It would finish a typed name as the port with its description.
    port->setCompleter(nullptr);
    port->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    port->setObjectName("deviceSerialPort");
    auto* refreshPorts = new QPushButton(tr("Refresh ports"), portRow);
    portLayout->addWidget(port, 1);
    portLayout->addWidget(refreshPorts);
    form->addRow(tr("Serial &port"), portRow);
    if (auto* label = qobject_cast<QLabel*>(form->labelForField(portRow))) label->setBuddy(port);

    // A port the user picked or saved. The first one in the list is only a suggestion.
    bool portChosen = existing && (existing->mode == Mode::palmSerial || DeviceConnection::infrared(existing->mode)) && !existing->serialPort.isEmpty();
    const auto fillPorts = [port,tr](const QString& current) {
#ifdef FRONDLY_SERIAL
        fillSerialPorts(port, serialPorts(), current);
#else
        fillSerialPorts(port, {}, current);
#endif
        port->lineEdit()->setPlaceholderText(port->count() ? tr("Choose or enter a serial port") : tr("No ports found. Enter a port or refresh."));
    };
    fillPorts(portChosen ? existing->serialPort : QString{});
    QObject::connect(port, &QComboBox::activated, &dialog, [&] { portChosen = true; });
    QObject::connect(port->lineEdit(), &QLineEdit::textEdited, &dialog, [&] { portChosen = true; });
    QObject::connect(refreshPorts, &QPushButton::clicked, &dialog, [&] { fillPorts(portChosen ? chosenSerialPort(port) : QString{}); });

    auto* cableRow = new QWidget(&dialog);
    auto* cableLayout = new QHBoxLayout(cableRow);
    cableLayout->setContentsMargins(0, 0, 0, 0);
    auto* cable = new QComboBox(cableRow);
    cable->setObjectName("deviceUsbPort");
    auto* refreshCables = new QPushButton(tr("Refresh ports"), cableRow);
    cableLayout->addWidget(cable, 1);
    cableLayout->addWidget(refreshCables);
    form->addRow(tr("&USB port"), cableRow);
    if (auto* label = qobject_cast<QLabel*>(form->labelForField(cableRow))) label->setBuddy(cable);
    // The kind of handheld the list is for.
    auto cableMode = existing && existing->mode == Mode::windowsMobileUsb ? Mode::windowsMobileUsb : Mode::pocketPc;
    const auto fillCables = [cable, &cableMode](const QString& current) {
        if (cableMode == Mode::palmUsb) {
            QStringList sockets;
#ifdef FRONDLY_PALM_USB
            for (const auto& port : palmUsbPorts()) sockets.append(port.socket());
            sockets.removeDuplicates();
#endif
            fillUsbSockets(cable, sockets, current);
            return;
        }
        const bool newer = cableMode == Mode::windowsMobileUsb;
#ifdef FRONDLY_POCKET_PC
        fillPocketPcPorts(cable, pocketPcPorts(), newer, current);
#else
        fillPocketPcPorts(cable, {}, newer, current);
#endif
    };
    const auto savedCable = [existing, &cableMode] { return existing && existing->mode == cableMode ? existing->serialPort : QString{}; };
    fillCables(savedCable());
    QObject::connect(refreshCables, &QPushButton::clicked, &dialog, [=] { fillCables(cable->currentData().toString()); });

    auto* cableStatus = new QLabel(&dialog);
    cableStatus->setObjectName("muted");
    form->addRow(cableStatus);
    auto* host = new QLineEdit(&dialog);
    host->setObjectName("deviceHost");
    form->addRow(tr("Computer &IPv4 address"), host);
    auto* peer = new QLineEdit(&dialog);
    peer->setObjectName("devicePeer");
    form->addRow(tr("Handheld IPv4 &address"), peer);

    auto* profile = new QComboBox(&dialog);
    profile->setObjectName("deviceProfile");
    data->addRow(tr("Sync pro&file"), profile);
    auto* newProfile = new QLineEdit(&dialog);
    newProfile->setObjectName("newDeviceProfile");
    data->addRow(tr("New profile &name"), newProfile);
    auto* memos = new QCheckBox(tr("Send this profile's &memos to the handheld"), &dialog);
    memos->setObjectName("deviceSendMemos");
    data->addRow(QString{}, memos);
    if (!existing) QObject::connect(name, &QLineEdit::textChanged, &dialog, [newProfile](const QString& text) {
        if (!newProfile->isModified()) newProfile->setText(text.trimmed());
    });

    auto* errorLabel = new QLabel(&dialog);
    errorLabel->setWordWrap(true);
    errorLabel->setTextFormat(Qt::PlainText);
    errorLabel->setObjectName("deviceSetupError");
    errorLabel->hide();
    layout->addWidget(errorLabel);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto fail = [=](const QString& error, QWidget* input = nullptr) {
        errorLabel->setText(error);
        errorLabel->show();
        if (input) input->setFocus();
    };

    frondSync::SyncLibrary library;
    std::string error;
    if (!library.Open(syncRoot.toStdString(), error)) {
        fail(QString::fromStdString(error));
        buttons->button(QDialogButtonBox::Save)->setEnabled(false);
    } else {
        for (const auto& item : library.Profiles())
            profile->addItem(QString::fromStdString(item.name), qlonglong(item.id));
    }
    profile->addItem(tr("New profile…"), qlonglong(0));
    constexpr qlonglong noProfile = -2;
    profile->addItem(tr("Read-only, choose later"), noProfile);
    if (existing) {
        name->setText(existing->name);
        if (!DeviceConnection::infrared(existing->mode)) {
            host->setText(existing->host);
            peer->setText(existing->peer);
        }
        family->setCurrentIndex(DeviceConnection::legacy(existing->mode) ? 2 : DeviceConnection::usesActiveSync(existing->mode) ? 1 : 0);
        const int index = profile->findData(qlonglong(existing->profileId));
        if (!existing->profileId) profile->setCurrentIndex(profile->findData(noProfile));
        else if (index >= 0 && !deviceProfileName(library, *existing).isEmpty()) profile->setCurrentIndex(index);
        else {
            profile->insertItem(0, tr("Select a profile"), qlonglong(-1));
            profile->setCurrentIndex(0);
        }
    }

    // On, unless the profile has memos already or a Palm that brings them.
    const auto suggestMemos = [&] {
        const auto id = profile->currentData().toLongLong();
        if (id <= 0) return id == 0;
        const auto info = library.FindProfile(id);
        frondSync::SyncProfile store;
        std::vector<frondSync::PimRecord> records;
        std::string problem;
        if (!info || !store.Open(library.ProfilePath(*info), problem)) return false;
        if (existing && DeviceConnection::legacy(existing->mode) && existing->profileId == id && existing->profilePcId == store.PcId())
            return existing->sendMemos;
        for (const auto& saved : loadDevices(syncRoot))
            if ((!existing || saved.id != existing->id) && saved.profileId == id && saved.profilePcId == store.PcId() &&
                !DeviceConnection::usesActiveSync(saved.mode)) return false;
        return store.ReadPimRecords(frondSync::PimKind::memos, false, records, problem) && records.empty();
    };
    bool memosChosen = false;  // in this dialog
    QObject::connect(memos, &QCheckBox::clicked, &dialog, [&] { memosChosen = true; });
    const auto showMemoSwitch = [&] {
        bool show = DeviceConnection::legacy(Mode(connection->currentData().toInt()));
        if (show && existing && profile->currentData().toLongLong() == existing->profileId) {
            const auto info = library.FindProfile(existing->profileId);
            frondSync::SyncProfile store;
            std::string problem;
            if (info && store.Open(library.ProfilePath(*info),problem) &&
                store.HasDeviceValue("frondly-rules:" + existing->id.toStdString(),"rules")) show = false;
        }
        data->setRowVisible(memos,show);
    };
    const auto updateProfile = [&] {
        showMemoSwitch();
        data->setRowVisible(newProfile, profile->currentData().toLongLong() == 0);
        memos->setEnabled(profile->currentData().toLongLong() != noProfile);
        if (!memosChosen) memos->setChecked(suggestMemos());
    };
    const auto updateCable = [=] {
        const auto mode = Mode(connection->currentData().toInt());
        const bool usb = mode == Mode::palmUsb || DeviceConnection::usesPocketPcCable(mode);
        cableStatus->setText(mode == Mode::palmUsb ? tr("No cable detected. Start HotSync to make the port visible.")
                                                  : tr("No compatible cable detected."));
        form->setRowVisible(cableStatus,usb && cable->count()==1);
    };
    QObject::connect(refreshCables,&QPushButton::clicked,&dialog,updateCable);
    const auto updateConnection = [=, &cableMode] {
        const auto mode = Mode(connection->currentData().toInt());
        const bool network = mode == Mode::palmNetwork || mode == Mode::activeSync;
        const bool ir = DeviceConnection::infrared(mode);
        const bool tls = bridge->currentData().toBool();
        details->setTitle(network ? tr("Advanced · Network addresses") : ir ? tr("Pollen") : tr("Connection port"));
        form->setRowVisible(bridge,ir);
        form->setRowVisible(address,ir && tls);
        form->setRowVisible(fingerprint,ir && tls);
        const bool usb = mode == Mode::palmUsb || DeviceConnection::usesPocketPcCable(mode);
        if (usb && mode != cableMode) {
            cableMode = mode;
            fillCables(savedCable());
            if (!existing && cable->count()==2) cable->setCurrentIndex(1);
        }
        form->setRowVisible(portRow, mode == Mode::palmSerial || (ir && !tls));
        form->setRowVisible(cableRow, usb);
        updateCable();
        form->setRowVisible(host, network);
        form->setRowVisible(peer, network);
        showMemoSwitch();
    };
    const auto fillConnections = [=] {
        connection->clear();
        if (family->currentIndex() == 1) {
            connection->addItem(tr("ActiveSync over IP (PPP, RNDIS or network)"), int(Mode::activeSync));
#ifdef FRONDLY_POCKET_PC
            connection->addItem(deviceConnectionName(Mode::windowsMobileUsb), int(Mode::windowsMobileUsb));
#endif
        } else if (family->currentIndex() == 2) {
            connection->addItem(deviceConnectionName(Mode::pocketPc), int(Mode::pocketPc));
        } else {
#ifdef FRONDLY_SERIAL
            connection->addItem(tr("Serial cradle or Bluetooth"), int(Mode::palmSerial));
#endif
#ifdef FRONDLY_PALM_USB
            connection->addItem(deviceConnectionName(Mode::palmUsb), int(Mode::palmUsb));
#endif
            connection->addItem(deviceConnectionName(Mode::palmNetwork), int(Mode::palmNetwork));
        }
        const auto ir = family->currentIndex() == 0 ? Mode::palmIr
            : family->currentIndex() == 1 ? Mode::windowsMobileIr : Mode::pocketPcIr;
#ifndef FRONDLY_POCKET_PC
        if (ir == Mode::palmIr)
#endif
            connection->addItem(deviceConnectionName(ir),int(ir));
        updateConnection();
    };
    fillConnections();
    if (existing) {
        const int index = connection->findData(int(existing->mode));
        if (index >= 0) connection->setCurrentIndex(index);
        else {
            // This build doesn't have it.
            connection->addItem(deviceConnectionName(existing->mode), int(existing->mode));
            connection->setCurrentIndex(connection->count() - 1);
        }
    }
    updateConnection();
    updateProfile();
    QObject::connect(family, &QComboBox::currentIndexChanged, &dialog, fillConnections);
    QObject::connect(bridge, &QComboBox::currentIndexChanged, &dialog, updateConnection);
    QObject::connect(connection, &QComboBox::currentIndexChanged, &dialog, updateConnection);
    QObject::connect(profile, &QComboBox::currentIndexChanged, &dialog, updateProfile);
    if (buttons->button(QDialogButtonBox::Save)->isEnabled()) {
        for (auto* input : {name, host, peer, newProfile}) QObject::connect(input, &QLineEdit::textChanged, errorLabel, &QWidget::hide);
        for (auto* input : {family, connection, port, cable, profile}) QObject::connect(input, &QComboBox::currentTextChanged, errorLabel, &QWidget::hide);
    }

    std::optional<SavedDevice> result;
    auto* save = buttons->button(QDialogButtonBox::Save);
    auto* back = buttons->addButton(tr("Back"), QDialogButtonBox::ActionRole);
    auto* next = buttons->addButton(tr("Next"), QDialogButtonBox::ActionRole);
    next->setObjectName("setupNext");
    back->setObjectName("setupBack");
    next->setEnabled(save->isEnabled());
    const auto showPage = [&](int index) {
        pages->setCurrentIndex(index);
        const bool finalStep = existing || index == 3;
        back->setVisible(!existing && index > 0);
        next->setVisible(!finalStep);
        save->setVisible(finalStep);
        (finalStep ? save : next)->setDefault(true);
        if (save->isEnabled()) errorLabel->hide();
        if (!existing) {
            if (!index) name->setFocus();
            if (index == 1) connection->setFocus();
            if (index == 2) profile->setFocus();
        }
    };
    QObject::connect(back,&QPushButton::clicked,&dialog,[&]{showPage(pages->currentIndex()-1);});
    const auto proceed = [&] {
        const int step = pages->currentIndex();
        SavedDevice device = existing ? *existing : SavedDevice{};
        device.name = name->text().trimmed();
        device.mode = Mode(connection->currentData().toInt());
        device.serialPort = device.mode == Mode::palmSerial ? chosenSerialPort(port) : QString{};
        device.sendMemos = DeviceConnection::legacy(device.mode) && memos->isChecked();
        device.profileId = profile->currentData().toLongLong();
        if (device.name.isEmpty()) return fail(tr("Enter a handheld name."), name);
        if (!existing && step == 0) return showPage(1);
        if (DeviceConnection::infrared(device.mode)) {
            device.host.clear();
            device.peer.clear();
            if (bridge->currentData().toBool()) {
                QUrl url;
                url.setHost(address->text().trimmed());
                if (url.host().isEmpty()) return fail(tr("Enter Pollen’s host name or IP address."),address);
                device.host = url.host();
                device.peer = fingerprint->text().trimmed().remove(':').remove(' ').toLower();
                if (!QRegularExpression("^[0-9a-f]{64}$").match(device.peer).hasMatch())
                    return fail(tr("Enter the SHA-256 fingerprint shown on Pollen."),fingerprint);
            } else {
                device.serialPort = chosenSerialPort(port);
                if (!portChosen || device.serialPort.isEmpty()) return fail(tr("Select Pollen’s USB serial port."),port);
            }
        } else if (device.mode == Mode::palmSerial) {
#ifndef FRONDLY_SERIAL
            return fail(tr("Choose a network connection. This build has no serial support."), connection);
#else
            if (device.serialPort.isEmpty()) return fail(tr("Select a serial port."), port);
#endif
        } else if (device.mode == Mode::palmUsb) {
#ifndef FRONDLY_PALM_USB
            return fail(tr("Choose another connection. This build can't use the USB cable."), connection);
#endif
            device.serialPort = cable->currentData().toString();
            device.host.clear();
            device.peer.clear();
        } else if (DeviceConnection::usesPocketPcCable(device.mode)) {
            device.serialPort = cable->currentData().toString();
            device.host.clear();
            device.peer.clear();
        } else {
            const QHostAddress computer(host->text().trimmed()), handheld(peer->text().trimmed());
            if (!validAddress(computer)) return fail(tr("Enter the computer’s IPv4 address."), host);
            if (!validAddress(handheld)) return fail(tr("Enter the handheld’s IPv4 address."), peer);
            device.host = computer.toString();
            device.peer = handheld.toString();
        }
        if (!existing && step == 1) return showPage(2);
        if (!existing && step == 2) {
            if (!device.profileId && newProfile->text().trimmed().isEmpty()) return fail(tr("Name the new profile."),newProfile);
            const QString destination = device.profileId == noProfile ? tr("Read-only, no sync profile")
                : tr("Sync profile: %1").arg(device.profileId ? profile->currentText() : newProfile->text().trimmed());
            const QString instruction = DeviceConnection::infrared(device.mode)
                ? tr("Point the handheld at Pollen and start an infrared connection.")
                : !DeviceConnection::usesActiveSync(device.mode) ? tr("Start HotSync on the Palm when Frondly is listening.")
                : DeviceConnection::usesPocketPcCable(device.mode) ? tr("Connect the handheld with its USB cable.")
                : tr("Start ActiveSync on the handheld.");
            auto route = connection->currentText();
            if (!device.serialPort.isEmpty()) route += " · " + device.serialPort;
            else if (!device.host.isEmpty()) {
                route += " · " + device.host;
                if (!DeviceConnection::infrared(device.mode)) route += " ↔ " + device.peer;
            }
            summary->setText(tr("%1 · %2\n%3\n%4\n\n%5").arg(device.name,family->currentText(),route,destination,instruction));
            return showPage(3);
        }
        device.testReadOnly = test && test->isChecked();
        if (device.profileId == noProfile) {
            device.profileId = device.profilePcId = 0;
            device.sendMemos = false;
        } else {
            if (device.profileId < 0) return fail(tr("Select a sync profile."), profile);
            if (device.profileId == 0) {
                const auto profileName = newProfile->text().trimmed();
                if (profileName.isEmpty()) return fail(tr("Name the new profile."), newProfile);
                frondSync::ProfileInfo created;
                if (!library.CreateProfile(profileName.toStdString(), created, error)) {
                    if (!existing) showPage(2);
                    return fail(QString::fromStdString(error), newProfile);
                }
                device.profileId = created.id;
            }
            const auto chosen = library.FindProfile(device.profileId);
            frondSync::SyncProfile store;
            if (!chosen) return fail(tr("That profile was removed. Reopen device setup to choose another."), profile);
            if (!store.Open(library.ProfilePath(*chosen), error)) return fail(QString::fromStdString(error), profile);
            device.profilePcId = store.PcId();
        }
        if (device.id.isEmpty()) device.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        result = device;
        dialog.accept();
    };
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, proceed);
    QObject::connect(next, &QPushButton::clicked, &dialog, proceed);
    showPage(0);
    name->setFocus();
    dialog.exec();
    return result;
}

QString deviceProfileName(frondSync::SyncLibrary& library, const SavedDevice& device) {
    if (!device.profilePcId) return {};
    const auto entry = library.FindProfile(device.profileId);
    if (!entry) return {};
    frondSync::SyncProfile profile;
    std::string error;
    if (!profile.Open(library.ProfilePath(*entry), error) || profile.PcId() != device.profilePcId) return {};
    return QString::fromStdString(entry->name);
}

Handheld expectedHandheld(frondSync::SyncLibrary& library, const QString& syncRoot, const SavedDevice& device) {
    // Another Frondly window may have saved it since the list was loaded.
    for (const auto& saved : loadDevices(syncRoot))
        if (saved.id == device.id && saved.profilePcId == device.profilePcId && !saved.handheld.key.isEmpty())
            return saved.handheld;
    if (!device.handheld.key.isEmpty()) return device.handheld;
    // The first one is asked about.
    if (DeviceConnection::legacy(device.mode)) return {};
    const QString kind = DeviceConnection::usesActiveSync(device.mode) ? "winmo:" : "palm:";
    // An older Pocket PC has the same kind of key.
    QSet<QString> others;
    for (const auto& saved : loadDevices(syncRoot))
        if (saved.id != device.id && DeviceConnection::legacy(saved.mode)) others.insert(saved.handheld.key);
    Handheld only;
    for (const auto& assignment : library.Assignments()) {
        const auto key = QString::fromStdString(assignment.deviceKey);
        if (assignment.profileId != device.profileId || !key.startsWith(kind) || others.contains(key)) continue;
        if (!only.key.isEmpty()) return {};
        only = {key, handheldName(assignment.userName)};
    }
    return only;
}

QString handheldFilesFolder(frondSync::SyncLibrary& library, const QString& syncRoot, const SavedDevice& device) {
    const auto key = expectedHandheld(library, syncRoot, device).key;
    const auto info = library.FindProfile(device.profileId);
    frondSync::SyncProfile profile;
    std::string error;
    if (key.isEmpty() || !info || !profile.Open(library.ProfilePath(*info), error) || profile.PcId() != device.profilePcId) return {};
    return QString::fromStdString(frondSync::ActiveSyncGuestFolder(profile, key.toStdString()));
}

QString handheldQuestionText(const QString& device, const QString& profile, const Handheld& expected, const Handheld& connected) {
    const auto tr = [](const char* text) { return QCoreApplication::translate("DeviceSetup", text); };
    const auto winmo = [](const Handheld& handheld) { return handheld.key.startsWith("winmo:"); };
    const auto name = [&](const Handheld& handheld) {
        return !handheld.name.isEmpty() ? handheld.name : winmo(handheld) ? tr("Windows Mobile") : tr("Palm");
    };
    const auto title = [&](const Handheld& handheld, bool withId) {
        auto text = name(handheld);
        // A Palm key is "palm:", eight hex digits and the name. A Windows Mobile one ends in the device's ID.
        if (!handheld.model.isEmpty()) text += " (" + handheld.model + ')';
        if (withId) text += " (" + (winmo(handheld) ? handheld.key.right(8) : handheld.key.mid(5, 8)).toUpper() + ")";
        return text;
    };
    if (connected.key.isEmpty())
        return tr("%1 syncs with “%2”. The Palm that connected is new or was reset and has no user name.\n\n"
                  "Use it from now on? It gets a new user ID and syncs with the %3 profile.")
            .arg(device, title(expected, false), profile);
    if (expected.key.isEmpty())
        return tr("“%2” connected for the first time.\n\n"
                  "Use it as %1? Its records sync with the %3 profile.")
            .arg(device, title(connected, false), profile);
    // A handheld saved without its model can have the same name. With the same ID only the models differ.
    const bool withId = name(expected) == name(connected) && expected.key != connected.key;
    return tr("%1 syncs with “%2”, but “%3” connected.\n\n"
              "Use “%3” from now on? Its records sync with the %4 profile.")
        .arg(device, title(expected, withId), title(connected, withId), profile);
}
