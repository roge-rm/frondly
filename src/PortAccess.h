#pragma once

// What to tell someone when a serial, USB or network port can't be opened, with the fix where there is one.

#include <algorithm>
#include <vector>

#include <QAbstractSocket>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#ifdef Q_OS_LINUX
#include <grp.h>
#include <pwd.h>
#include <unistd.h>
#endif

struct PortAccess {
    enum class Member { no, afterLogin, yes };
    bool allowed{false};  // whether this user can read and write it
    QString group;        // the one that can use it
    Member member{Member::no};
};

inline QString portBusy(const QString& port) {
    return QCoreApplication::translate("PortAccess", "Another program is using %1.").arg(port);
}

inline QString portDenied(const QString& path, const PortAccess& access) {
    const auto denied = QCoreApplication::translate("PortAccess", "Frondly isn't allowed to use %1.").arg(path);
    // Being in the group already didn't help.
    if (access.group.isEmpty() || access.member == PortAccess::Member::yes) return denied;
    if (access.member == PortAccess::Member::afterLogin)
        return denied + ' ' + QCoreApplication::translate("PortAccess", "You're in the %1 group now, so log out and back in.").arg(access.group);
    return denied + ' ' + QCoreApplication::translate("PortAccess", "Add yourself to the %1 group with this command, then log out and back in.")
        .arg(access.group) + QStringLiteral("\nsudo usermod -aG %1 $USER").arg(access.group);
}

// Why a TCP or UDP port can't be listened on. program is the path of the running program, or empty where setcap can't help.
inline QString listenProblem(quint16 port, QAbstractSocket::SocketError error, const QString& reason, QString program) {
    if (error == QAbstractSocket::AddressInUseError) return portBusy(QCoreApplication::translate("PortAccess", "port %1").arg(port));
    if (error != QAbstractSocket::SocketAccessError || port >= 1024 || program.isEmpty())
        return QCoreApplication::translate("PortAccess", "Could not listen on port %1: %2").arg(port).arg(reason);
    static const QRegularExpression special(QStringLiteral("[^A-Za-z0-9_./+:@%=-]"));
    if (program.contains(special)) program = '\'' + program.replace('\'', "'\\''") + '\'';
    return QCoreApplication::translate("PortAccess", "Frondly isn't allowed to use port %1. Run this command, then start Frondly again.").arg(port) +
           "\nsudo setcap cap_net_bind_service=ep " + program;
}

// The running program for listenProblem.
inline QString setcapProgram() {
#ifdef Q_OS_LINUX
    return QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
#else
    return {};
#endif
}

#ifdef Q_OS_LINUX
inline PortAccess portAccess(const QString& path) {
    PortAccess result;
    result.allowed = !::access(QFile::encodeName(path).constData(), R_OK | W_OK);
    result.group = QFileInfo(path).group();
    // udev hasn't set it yet.
    if (result.group.isEmpty() || result.group == "root") result.group = "dialout";
    const auto* group = getgrnam(result.group.toLocal8Bit().constData());
    if (!group) return result;
    const auto id = group->gr_gid;
    std::vector<gid_t> groups(size_t(std::max(0, getgroups(0, nullptr))));
    if (!groups.empty()) groups.resize(size_t(std::max(0, getgroups(int(groups.size()), groups.data()))));
    groups.push_back(getegid());
    if (std::find(groups.begin(), groups.end(), id) != groups.end()) {
        result.member = PortAccess::Member::yes;
    } else if (const auto* user = getpwuid(getuid())) {
        int count = 0;
        getgrouplist(user->pw_name, user->pw_gid, nullptr, &count);
        std::vector<gid_t> saved(size_t(std::max(count, 1)));
        if (getgrouplist(user->pw_name, user->pw_gid, saved.data(), &count) >= 0 &&
            std::find(saved.begin(), saved.end(), id) != saved.end())
            result.member = PortAccess::Member::afterLogin;
    }
    return result;
}
#endif
