#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

inline QString frondlyHelperDirectory(const QString& name) {
    const QDir bin(QCoreApplication::applicationDirPath());
#ifdef FRONDLY_HELPER_DIR
    const auto installed = bin.absoluteFilePath(QStringLiteral(FRONDLY_HELPER_DIR) + '/' + name);
    if (QDir(installed).exists()) return QDir::cleanPath(installed);
#endif
    return bin.filePath(name);
}

// The engine only looks beside the program for its conduit helper. Call this before any threads start.
inline void findPalmConduitHost() {
    if (!qEnvironmentVariableIsEmpty("FROND_PALM_CONDUIT_HOST")) return;
    const QDir helpers(frondlyHelperDirectory(QStringLiteral("installer-shims")));
    for (const auto* name : {"x86/PalmConduitHost.exe", "PalmConduitHost.exe"}) {
        const QFileInfo host(helpers.filePath(QString::fromLatin1(name)));
        if (!host.isFile()) continue;
        qputenv("FROND_PALM_CONDUIT_HOST", QFile::encodeName(host.absoluteFilePath()));
        return;
    }
}
