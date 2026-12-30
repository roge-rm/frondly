#pragma once

#include <device/PsionDevice.h>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QDateTime>

namespace psionFiles {
inline QString error(const frondDevice::Error& e) {
    return e.message.empty() ? QString::fromLatin1(frondDevice::ErrorCodeName(e.code))
                             : QString::fromStdString(e.message);
}

inline QString download(frondDevice::Session& device, const frondDevice::Path& path,
                        const QString& target, std::optional<uint64_t> expected) {
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly)) return file.errorString();
    const auto result = device.Read(path, [&](const uint8_t* data, size_t size) {
        return file.write(reinterpret_cast<const char*>(data), qint64(size)) == qint64(size);
    });
    if (file.error() != QFileDevice::NoError) return file.errorString();
    if (!result.ok()) return error(result.error);
    if (result.value != uint64_t(file.pos()) || (expected && result.value != *expected))
        return QObject::tr("The file size changed. Refresh the folder and try again.");
    if (!file.commit()) return file.errorString();
    return QObject::tr("Saved %1").arg(target);
}

inline QString backup(frondDevice::Session& device, const frondDevice::Path& drive, const QString& parent) {
    const auto volumes = device.Volumes();
    if (!volumes.ok()) return error(volumes.error);
    bool present = false;
    for (const auto& volume : volumes.value)
        if (volume.id == drive.volume && volume.present && !volume.locked && volume.media == drive.media)
            present = true;
    if (!present) return QObject::tr("The drive changed or is locked. Check the drive list.");
    QTemporaryDir dir(parent + "/Psion-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + "-XXXXXX");
    if (!dir.isValid()) return dir.errorString();
    const auto result = device.Backup({drive.volume, dir.path().toStdString(), false});
    if (!result.ok()) return error(result.error);
    dir.setAutoRemove(false);
    return (result.value.skipped.empty() ? QObject::tr("Backup saved in %1")
                                         : QObject::tr("Partial backup saved in %1"))
        .arg(dir.path()) + "\n" + QString::fromStdString(result.value.message);
}
}
