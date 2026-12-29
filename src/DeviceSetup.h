#pragma once

#include <optional>

#include <QDateTime>
#include <QList>
#include <QString>

#include "DeviceConnection.h"

class QComboBox;
class QWidget;
namespace frondSync { class SyncLibrary; }

struct SavedDevice {
    QString id, name, host, peer;
    QString serialPort;  // USB socket for a cable, empty for any, or the serial port for a cradle
    DeviceConnection::Mode mode{DeviceConnection::Mode::palmNetwork};
    qint64 profileId{};
    uint32_t profilePcId{};
    QDateTime lastSync;
    Handheld handheld;  // empty until the first sync
    bool sendMemos{false};  // the profile's own memos go to a Pocket PC 2003
    bool testReadOnly{false};  // First connection requested on the last setup page. Never saved.
};

QList<SavedDevice> loadDevices(const QString& syncRoot);
// Moves a damaged device list to another name beside it, so a new one can be saved. Returns what to tell the user,
// or nothing if the list is fine.
QString setAsideDamagedDevices(const QString& syncRoot);
enum class DeviceChange { add, edit, remove, rememberSync };
std::optional<QList<SavedDevice>> changeDevices(const QString& syncRoot, const SavedDevice& device, DeviceChange change);
std::optional<SavedDevice> configureDevice(QWidget* parent, const QString& syncRoot, const SavedDevice* existing);

struct SerialPort {
    QString name, description;
    bool usb{};
};
// USB ports first and built-in ones without a description last.
void sortSerialPorts(QList<SerialPort>& ports);
// The USB ports with a newer or older Pocket PC, after a choice for the only one. Keeps the current choice, plugged in or not.
void fillPocketPcPorts(QComboBox* box, const QList<PocketPcPort>& ports, bool newer, const QString& current);
// Fills the list and keeps the current choice, plugged in or not.
void fillSerialPorts(QComboBox* box, QList<SerialPort> ports, const QString& current);
// The port's name, also when it was typed in.
QString chosenSerialPort(const QComboBox* box);

QString deviceConnectionName(DeviceConnection::Mode mode);

QString deviceProfileName(frondSync::SyncLibrary& library, const SavedDevice& device);
// The saved handheld, or for a device without one, the only one of its kind assigned to the profile.
Handheld expectedHandheld(frondSync::SyncLibrary& library, const QString& syncRoot, const SavedDevice& device);
// The handheld's folder the profile's files sync with, or nothing until they have.
QString handheldFilesFolder(frondSync::SyncLibrary& library, const QString& syncRoot, const SavedDevice& device);
QString handheldQuestionText(const QString& device, const QString& profile, const Handheld& expected, const Handheld& connected);
