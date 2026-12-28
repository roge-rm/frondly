#include "GoogleOAuth.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>

namespace frondly::pim::google {
namespace {

QString tr(const char* value) { return QCoreApplication::translate("GoogleOAuth", value); }

QByteArray base64(const QByteArray& bytes)
{
    return bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

QString nonce()
{
    quint32 words[8];
    QRandomGenerator::system()->fillRange(words);
    return QString::fromLatin1(base64(QByteArray(reinterpret_cast<const char*>(words), sizeof(words))));
}

QByteArray response(bool ok, const QByteArray& body)
{
    return (ok ? QByteArray("HTTP/1.1 200 OK\r\n") : QByteArray("HTTP/1.1 400 Bad Request\r\n")) +
        "Cache-Control: no-store\r\nContent-Type: text/plain; charset=utf-8\r\n"
        "Content-Security-Policy: default-src 'none'\r\nReferrer-Policy: no-referrer\r\n"
        "Connection: close\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
}

}  // namespace

Error readDesktopClient(const QString& path, OAuthClient& client)
{
    client = {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > 64 * 1024)
        return {Status::failed, tr("Could not read the Google desktop OAuth client file.")};
    const auto installed = QJsonDocument::fromJson(file.read(64 * 1024 + 1)).object().value("installed").toObject();
    const auto id = installed.value("client_id").toString();
    const auto secret = installed.value("client_secret").toString();
    if (id.size() > 250 || !id.endsWith(".apps.googleusercontent.com") ||
        id.size() == qsizetype(sizeof(".apps.googleusercontent.com") - 1) ||
        id.contains(QChar::Space) || id.contains('\n') || id.contains('\r') ||
        secret.isEmpty() || secret.size() > 512 || secret.contains('\n') || secret.contains('\r'))
        return {Status::failed, tr("Choose the JSON file for a Google OAuth desktop app.")};
    client = {id, secret};
    return {};
}

QStringList scopes(frondSync::PimKind kind)
{
    using frondSync::PimKind;
    if (kind == PimKind::contacts) return {"openid", "https://www.googleapis.com/auth/contacts"};
    if (kind == PimKind::calendar) return {"openid", "https://www.googleapis.com/auth/calendar.calendarlist.readonly",
                                         "https://www.googleapis.com/auth/calendar.events"};
    return {};
}

Error authorize(const OAuthClient& client, frondSync::PimKind kind,
                const std::function<bool(const QUrl&)>& openBrowser, Session& session, const Exchange& send,
                int waitMilliseconds)
{
    session = {};
    auto requested = scopes(kind);
    if (client.microsoft && !requested.isEmpty())
        requested = {"User.Read", kind == frondSync::PimKind::contacts ? "Contacts.Read" : "Calendars.Read"};
    if (requested.isEmpty()) return {Status::unsupported, tr("This source supports contacts and calendar.")};
    if (QThread::currentThread()->isInterruptionRequested())
        return {Status::unauthorized, tr("Sign-in was cancelled.")};
    QTcpServer server;
    server.setMaxPendingConnections(8);
    if (!server.listen(QHostAddress::LocalHost, 0))
        return {Status::failed, tr("Could not open the local sign-in callback.")};
    const QString state = nonce();
    const auto verifier = nonce();
    const auto challenge = base64(QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256));
    const QString host = (client.microsoft ? QStringLiteral("localhost:%1") : QStringLiteral("127.0.0.1:%1")).arg(server.serverPort());
    const auto redirect = QStringLiteral("http://") + host + QStringLiteral("/oauth2callback");
    Parameters options{{"client_id", client.id}, {"redirect_uri", redirect}, {"response_type", "code"},
        {"scope", requested.join(' ')}, {"state", state}, {"code_challenge", QString::fromLatin1(challenge)},
        {"code_challenge_method", "S256"}, {"prompt", "select_account"}};
    if (!client.microsoft) options.append(QPair<QString, QString>{"access_type", "online"});
    const auto login = queryUrl(QUrl(client.microsoft ? "https://login.microsoftonline.com/common/oauth2/v2.0/authorize"
                                                      : "https://accounts.google.com/o/oauth2/v2/auth"), options);
    QEventLoop loop;
    QString code;
    bool denied = false;
    bool finished = false;
    QObject::connect(&server, &QTcpServer::newConnection, &loop, [&] {
        while (server.hasPendingConnections()) {
            auto* socket = server.nextPendingConnection();
            socket->setReadBufferSize(16384);
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(5000, socket, [socket] { socket->disconnectFromHost(); });
            const auto read = [&, socket] {
                const auto raw = socket->peek(16384);
                const auto reply = [socket](bool ok, const QString& body) {
                    socket->write(response(ok, body.toUtf8()));
                    socket->disconnectFromHost();
                };
                if (raw.size() == 16384) {
                    reply(false, tr("Sign-in request was too large."));
                    return;
                }
                if (!raw.contains("\r\n\r\n")) return;
                socket->readAll();
                const auto headers = raw.left(raw.indexOf("\r\n\r\n")).split('\n');
                const auto request = headers.value(0).trimmed().split(' ');
                const auto target = QUrl::fromEncoded(request.value(1), QUrl::StrictMode);
                int hosts = 0;
                bool validHost = false;
                for (const auto& header : headers.mid(1)) {
                    if (header.left(5).toLower() != "host:") continue;
                    ++hosts;
                    validHost = header.mid(5).trimmed() == host.toLatin1();
                }
                if (finished || hosts != 1 || !validHost || request.size() != 3 || request[0] != "GET" ||
                    !request[2].startsWith("HTTP/1.") || !target.isValid() || !target.isRelative() ||
                    !target.authority().isEmpty() || target.path() != "/oauth2callback" || target.hasFragment()) {
                    reply(false, tr("Invalid sign-in callback."));
                    return;
                }
                const QUrlQuery query(target);
                QHash<QString, QString> values;
                for (const auto& [key, value] : query.queryItems(QUrl::FullyDecoded)) {
                    if (values.contains(key)) {
                        reply(false, tr("Invalid sign-in callback."));
                        return;
                    }
                    values.insert(key, value);
                }
                if (values.value("state") != state || values.contains("code") == values.contains("error") ||
                    values.value("code").size() > 4096 || values.value("code").contains(QChar::Null)) {
                    reply(false, tr("Invalid sign-in callback."));
                    return;
                }
                code = values.value("code");
                denied = values.contains("error") || code.isEmpty();
                finished = true;
                reply(true, tr("Return to Frondly to finish sign-in."));
                loop.quit();
            };
            QObject::connect(socket, &QTcpSocket::readyRead, &loop, read);
            read();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    deadline.start(waitMilliseconds);
    QTimer interruption;
    QObject::connect(&interruption, &QTimer::timeout, &loop, [&] {
        if (QThread::currentThread()->isInterruptionRequested()) loop.quit();
    });
    interruption.start(200);
    if (!openBrowser(login)) return {Status::failed, tr("Could not open the browser for sign-in.")};
    if (!finished) loop.exec();
    // Returning drops the connections, so the pages still being sent go out first. A browser that is gone can't hold this up.
    const QDeadlineTimer sending(1000);
    for (auto* socket : server.findChildren<QTcpSocket*>()) {
        if (socket->state() == QAbstractSocket::ClosingState) socket->waitForDisconnected(int(sending.remainingTime()));
    }
    server.close();
    if (!finished || denied || QThread::currentThread()->isInterruptionRequested())
        return {Status::unauthorized, tr("Sign-in expired or was cancelled. Try again.")};

    Parameters grant{{"code", code}, {"client_id", client.id}, {"redirect_uri", redirect},
                     {"code_verifier", verifier}, {"grant_type", "authorization_code"}};
    if (!client.microsoft) grant.append({"client_secret", client.secret});
    const auto reply = send({QUrl(client.microsoft ? "https://login.microsoftonline.com/common/oauth2/v2.0/token"
                                                  : "https://oauth2.googleapis.com/token"), "POST",
        {{"Content-Type", "application/x-www-form-urlencoded"}}, encodeParameters(grant)});
    const auto body = QJsonDocument::fromJson(reply.body).object();
    const auto token = body.value("access_token").toString();
    const int seconds = body.value("expires_in").toInt();
    const auto granted = body.value("scope").toString().split(' ', Qt::SkipEmptyParts);
    if (reply.status != 200 || token.isEmpty() || token.size() > 8192 || token.contains('\r') || token.contains('\n') ||
        body.value("token_type").toString().compare("Bearer", Qt::CaseInsensitive) != 0 ||
        seconds < 60 || seconds > 86400)
        return {Status::unauthorized, tr("The service did not grant a usable sign-in. Check the OAuth app settings.")};
    for (const auto& scope : requested) {
        if (!granted.contains(scope))
            return {Status::unauthorized, tr("Grant the requested permissions to sync this collection.")};
    }
    session = {token, QDateTime::currentDateTimeUtc().addSecs(seconds - 30)};
    return {};
}

}  // namespace frondly::pim::google
