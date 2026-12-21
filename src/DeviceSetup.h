#pragma once

#include <optional>

#include <QDateTime>
#include <QList>
#include <QString>

#include "DeviceConnection.h"

class QWidget;
namespace frondSync { class SyncLibrary; }

struct SavedDevice {
    QString id, name, serialPort, host, peer;
    DeviceConnection::Mode mode{DeviceConnection::Mode::palmNetwork};
    qint64 profileId{};
    uint32_t profilePcId{};
    QDateTime lastSync;
};

QList<SavedDevice> loadDevices(const QString& syncRoot);
enum class DeviceChange { add, edit, remove, rememberSync };
std::optional<QList<SavedDevice>> changeDevices(const QString& syncRoot, const SavedDevice& device, DeviceChange change);
std::optional<SavedDevice> configureDevice(QWidget* parent, const QString& syncRoot, const SavedDevice* existing);
QString deviceConnectionName(DeviceConnection::Mode mode);

QString deviceProfileName(frondSync::SyncLibrary& library, const SavedDevice& device);
