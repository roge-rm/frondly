#pragma once

#include <QCoreApplication>
#include <QDir>

inline QString frondlyHelperDirectory(const QString& name) {
    const QDir bin(QCoreApplication::applicationDirPath());
#ifdef FRONDLY_HELPER_DIR
    const auto installed = bin.absoluteFilePath(QStringLiteral(FRONDLY_HELPER_DIR) + '/' + name);
    if (QDir(installed).exists()) return QDir::cleanPath(installed);
#endif
    return bin.filePath(name);
}
