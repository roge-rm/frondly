#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>

#include <functional>

namespace frondly::pim::google {

struct HttpRequest {
    QUrl url;
    QByteArray method;
    QList<QPair<QByteArray, QByteArray>> headers;
    QByteArray body;
    bool finish{};  // Waits for the reply after a stop, so the result of a write is known.
};

struct HttpReply {
    int status{};
    QByteArray body;
    bool interrupted{};
    bool unsent{};  // Google never saw the request.
};

using Exchange = std::function<HttpReply(const HttpRequest&)>;
using Parameters = QList<QPair<QString, QString>>;

QByteArray encodeParameters(const Parameters& parameters);
QUrl queryUrl(QUrl url, const Parameters& parameters);
HttpReply exchange(const HttpRequest& request);

}  // namespace frondly::pim::google
