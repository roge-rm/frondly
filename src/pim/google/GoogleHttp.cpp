#include "GoogleHttp.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>

namespace frondly::pim::google {

QByteArray encodeParameters(const Parameters& parameters)
{
    QByteArray result;
    for (const auto& [key, value] : parameters) {
        if (!result.isEmpty()) result += '&';
        result += QUrl::toPercentEncoding(key) + '=' + QUrl::toPercentEncoding(value);
    }
    return result;
}

QUrl queryUrl(QUrl url, const Parameters& parameters)
{
    url.setQuery(QString::fromLatin1(encodeParameters(parameters)));
    return url;
}

HttpReply exchange(const HttpRequest& request)
{
    if (!request.url.isValid() || request.url.scheme() != "https" ||
        !request.url.userInfo().isEmpty() || request.url.hasFragment())
        return {};

    constexpr qsizetype maxReply = 12 * 1024 * 1024;
    QNetworkAccessManager manager;
    QNetworkRequest networkRequest(request.url);
    networkRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    networkRequest.setTransferTimeout(20000);
    for (const auto& [name, value] : request.headers) networkRequest.setRawHeader(name, value);

    auto* reply = manager.sendCustomRequest(networkRequest, request.method, request.body);
    QByteArray body;
    bool invalid = false;
    const auto read = [&] {
        const auto available = reply->bytesAvailable();
        if (available > maxReply - body.size()) {
            invalid = true;
            reply->abort();
            return;
        }
        if (available) body += reply->read(available);
    };
    QEventLoop loop;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, reply, &QNetworkReply::abort);
    deadline.start(30000);
    const auto cancelled = [&] { return !request.finish && QThread::currentThread()->isInterruptionRequested(); };
    QTimer interruption;
    QObject::connect(&interruption, &QTimer::timeout, reply, [reply, cancelled] {
        if (cancelled()) reply->abort();
    });
    interruption.start(200);
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, read);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    if (!reply->isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
    read();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool interrupted = cancelled();
    const auto error = reply->error();
    const bool unsent = error == QNetworkReply::ConnectionRefusedError || error == QNetworkReply::HostNotFoundError ||
        error == QNetworkReply::SslHandshakeFailedError || error == QNetworkReply::ProxyConnectionRefusedError ||
        error == QNetworkReply::ProxyNotFoundError;
    if (invalid || interrupted || reply->error() == QNetworkReply::OperationCanceledError ||
        (status >= 200 && status < 300 && reply->error() != QNetworkReply::NoError))
        return {0, {}, interrupted};
    return {status, body, interrupted, unsent};
}

}  // namespace frondly::pim::google
