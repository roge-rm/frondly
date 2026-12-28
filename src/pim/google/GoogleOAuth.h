#pragma once

#include <QDateTime>
#include <QStringList>

#include "GoogleHttp.h"
#include "../PimProvider.h"

class QUrl;

namespace frondly::pim::google {

struct OAuthClient {
    QString id;
    QString secret;
    bool microsoft{};
};

struct Session {
    QString token;
    QDateTime expires;
};

Error readDesktopClient(const QString& path, OAuthClient& client);
QStringList scopes(frondSync::PimKind kind);

// Only the local callback listener receives the code. The browser handles consent.
Error authorize(const OAuthClient& client, frondSync::PimKind kind,
                const std::function<bool(const QUrl&)>& openBrowser, Session& session,
                const Exchange& send = exchange, int waitMilliseconds = 180000);

}  // namespace frondly::pim::google
