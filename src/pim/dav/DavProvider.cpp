#include "DavProvider.h"

#include "../PimICalendar.h"
#include "../PimVCard.h"

#include <QAuthenticator>
#include <QCoreApplication>
#include <QDomDocument>
#include <QEventLoop>
#include <QHostAddress>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QScopedValueRollback>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QUuid>

namespace frondly::pim {
namespace {
using frondSync::PimKind;

constexpr qsizetype maximumResponse = 16 * 1024 * 1024;
constexpr auto dav = "DAV:";
constexpr auto cardDav = "urn:ietf:params:xml:ns:carddav";
constexpr auto calDav = "urn:ietf:params:xml:ns:caldav";

constexpr auto discoveryBody =
    R"(<?xml version="1.0" encoding="utf-8"?>
<d:propfind xmlns:d="DAV:" xmlns:a="urn:ietf:params:xml:ns:carddav" xmlns:c="urn:ietf:params:xml:ns:caldav">
<d:prop><d:current-user-principal/><a:addressbook-home-set/><c:calendar-home-set/><d:resourcetype/>
<d:displayname/><d:current-user-privilege-set/><c:supported-calendar-component-set/></d:prop></d:propfind>)";

constexpr auto membersBody =
    R"(<?xml version="1.0" encoding="utf-8"?>
<d:propfind xmlns:d="DAV:"><d:prop><d:resourcetype/><d:getetag/></d:prop></d:propfind>)";

QString key(const char* uri, const char* name) { return QLatin1String(uri) + '|' + QLatin1String(name); }

QDomElement namespacedChild(const QDomElement& element, const char* uri, const char* name)
{
    for (auto child = element.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        if (child.namespaceURI() == QLatin1String(uri) && child.localName() == QLatin1String(name)) return child;
    }
    return {};
}

int statusNumber(const QString& line)
{
    const auto parts = line.simplified().split(' ');
    return parts.size() >= 2 && parts.first().startsWith(QStringLiteral("HTTP/")) ? parts.at(1).toInt() : 0;
}

struct Entry {
    QString href;
    QMap<QString, QDomElement> props;
    int responseStatus{0};
    bool privilegesDenied{};
};

Error multistatus(const QByteArray& bytes, QList<Entry>& result)
{
    if (bytes.contains("<!DOCTYPE") || bytes.contains('\0'))
        return {Status::failed, QStringLiteral("The DAV server returned an unsupported XML document.")};
    QDomDocument document;
    const auto parsed = document.setContent(bytes, QDomDocument::ParseOption::UseNamespaceProcessing);
    if (!parsed || document.documentElement().namespaceURI() != QLatin1String(dav) ||
        document.documentElement().localName() != QStringLiteral("multistatus"))
        return {Status::failed, QStringLiteral("The DAV server returned an invalid multistatus response.")};
    for (auto response = document.documentElement().firstChildElement(); !response.isNull();
         response = response.nextSiblingElement()) {
        if (response.namespaceURI() != QLatin1String(dav) || response.localName() != QStringLiteral("response")) continue;
        Entry entry;
        entry.href = namespacedChild(response, dav, "href").text().trimmed();
        entry.responseStatus = statusNumber(namespacedChild(response, dav, "status").text());
        if (entry.href.isEmpty())
            return {Status::failed, QStringLiteral("A DAV response has no resource URL.")};
        for (auto propstat = response.firstChildElement(); !propstat.isNull(); propstat = propstat.nextSiblingElement()) {
            if (propstat.namespaceURI() != QLatin1String(dav) || propstat.localName() != QStringLiteral("propstat"))
                continue;
            const auto code = statusNumber(namespacedChild(propstat, dav, "status").text());
            const auto properties = namespacedChild(propstat, dav, "prop");
            if (code == 403 && !namespacedChild(properties, dav, "current-user-privilege-set").isNull())
                entry.privilegesDenied = true;
            if (code < 200 || code >= 300) continue;
            for (auto property = properties.firstChildElement(); !property.isNull(); property = property.nextSiblingElement())
                entry.props.insert(property.namespaceURI() + '|' + property.localName(), property);
        }
        result.append(std::move(entry));
    }
    return {};
}

QUrl normalized(QUrl url)
{
    const auto defaultPort = url.scheme() == QStringLiteral("https") ? 443 : 80;
    if (url.port() == defaultPort) url.setPort(-1);
    return url.adjusted(QUrl::NormalizePathSegments | QUrl::RemoveFragment);
}

QUrl directory(QUrl url)
{
    auto path = url.path(QUrl::FullyEncoded);
    if (!path.endsWith('/')) url.setPath(path + '/', QUrl::StrictMode);
    return normalized(url);
}

bool safeUrl(const QUrl& url)
{
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment() || url.hasQuery())
        return false;
    const auto path = url.path(QUrl::FullyEncoded).toLower();
    if (path.contains(QStringLiteral("%2f")) || path.contains(QStringLiteral("%5c")) || path.contains(QStringLiteral("%00")))
        return false;
    if (url.scheme() == QStringLiteral("https")) return true;
    if (url.scheme() != QStringLiteral("http")) return false;
    return url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0 ||
           QHostAddress(url.host()).isLoopback();
}

int effectivePort(const QUrl& url) { return url.port(url.scheme() == QStringLiteral("https") ? 443 : 80); }

bool sameOrigin(const QUrl& first, const QUrl& second)
{
    return first.scheme() == second.scheme() && first.host().compare(second.host(), Qt::CaseInsensitive) == 0 &&
           effectivePort(first) == effectivePort(second);
}

QUrl linkedUrl(const QUrl& base, const QString& href)
{
    const auto reference = QUrl::fromEncoded(href.toUtf8(), QUrl::StrictMode);
    const auto resolved = base.resolved(reference);
    if (href.isEmpty() || !reference.isValid() || !safeUrl(resolved) || !sameOrigin(base, resolved)) return {};
    return normalized(resolved);
}

bool directChild(const QUrl& collection, const QUrl& resource)
{
    const auto folder = directory(collection).path(QUrl::FullyEncoded);
    const auto path = resource.path(QUrl::FullyEncoded);
    return sameOrigin(collection, resource) && path.startsWith(folder) && path.size() > folder.size() &&
           !path.mid(folder.size()).contains('/');
}

bool strongTag(const QByteArray& bytes)
{
    if (bytes.size() < 2 || bytes.front() != '"' || bytes.back() != '"') return false;
    for (qsizetype i = 1; i < bytes.size() - 1; ++i) {
        const auto character = static_cast<unsigned char>(bytes.at(i));
        if (character <= 0x20 || character == 0x7f || character == '"') return false;
    }
    return true;
}

QString translate(const char* text) { return QCoreApplication::translate("DavProvider", text); }

QString urlId(const QUrl& url) { return QString::fromLatin1(normalized(url).toEncoded()); }

QString collectionId(PimKind kind, const QUrl& url)
{
    return QLatin1String(frondSync::PimKindName(kind)) + '|' + urlId(directory(url));
}

QUrl collectionUrl(const Collection& collection)
{
    const auto prefix = QLatin1String(frondSync::PimKindName(collection.kind)) + '|';
    if (!collection.id.startsWith(prefix)) return {};
    return QUrl::fromEncoded(collection.id.mid(prefix.size()).toLatin1(), QUrl::StrictMode);
}

struct HttpResponse {
    int status{0};
    QByteArray body;
    QByteArray etag;
    QUrl url;
    Error error;
    bool sent{true};
    QByteArray links{};
};

// The server never saw the request.
bool notSent(QNetworkReply::NetworkError error)
{
    return error == QNetworkReply::ConnectionRefusedError || error == QNetworkReply::HostNotFoundError ||
           error == QNetworkReply::SslHandshakeFailedError || error == QNetworkReply::ProxyConnectionRefusedError ||
           error == QNetworkReply::ProxyNotFoundError;
}

// Sorts the reply to a PUT or DELETE that the server didn't accept.
Error refusal(const HttpResponse& response)
{
    const int code = response.status;
    auto error = response.error;
    if (!code) {
        error.status = response.sent ? Status::retryLater : Status::unavailable;
    } else if (code == 401 || code == 407) {
        error.status = Status::unauthorized;
    } else if (code == 429) {
        error.status = Status::unavailable;
    } else if (code == 404 || code == 410) {
        error = {Status::conflict, translate("The DAV object no longer exists.")};
    } else if (code == 412) {
        error.status = Status::conflict;
    } else if (code == 408 || (code >= 502 && code <= 504)) {
        error.status = Status::retryLater;
    } else if (code >= 500 || code < 300) {
        error.status = Status::unconfirmed;
    } else {
        error = {Status::rejected, translate("The DAV server refused this record (HTTP %1).").arg(code)};
    }
    return error;
}

QUrl createdUrl(const QUrl& collection, PimKind kind, const QUuid& uid)
{
    return directory(collection).resolved(QUrl(uid.toString(QUuid::WithoutBraces) +
                                               (kind == PimKind::contacts ? QStringLiteral(".vcf") : QStringLiteral(".ics"))));
}

class DavProvider final : public Provider {
public:
    DavProvider(const QUrl& endpoint, QString username, QString password)
        : endpoint_(endpoint), username_(std::move(username)), password_(std::move(password))
    {
        QObject::connect(&network_, &QNetworkAccessManager::authenticationRequired, &network_,
                         [this](QNetworkReply* reply, QAuthenticator* authenticator) {
            if (username_.isEmpty() || !safeUrl(reply->url().adjusted(QUrl::RemoveQuery)) || !sameOrigin(endpoint_, reply->url())) return;
            authenticator->setUser(username_);
            authenticator->setPassword(password_);
        });
    }

    Error collections(QString& accountId, QList<Collection>& result) override;
    Error snapshot(const Collection& collection, Snapshot& result) override;
    Error write(const Collection& collection, const WriteRequest& request, RemoteRecord& result) override;
    std::optional<frondSync::PimRecord> projected(const Collection& collection, const frondSync::PimRecord& record) const override;
    QStringList createdIds(const Collection& collection, const QString& createKey) const override;

private:
    HttpResponse request(const QByteArray& method, QUrl url, const QByteArray& data = {},
                         const QByteArray& contentType = {}, const QByteArray& depth = {},
                         const QByteArray& condition = {}, bool create = false);
    Error find(const QUrl& url, QByteArray depth, const QByteArray& body, QList<Entry>& result, QUrl* effective = nullptr);
    Error discover(const QUrl& url, QList<Collection>& result, bool& recognized);
    Error read(const Collection& collection, const QUrl& resource, RemoteRecord& result, QByteArray* payload = nullptr);
    bool trusted(const QUrl& url) const { return safeUrl(url) && sameOrigin(endpoint_, url); }

    QUrl endpoint_;
    QString username_, password_;
    QNetworkAccessManager network_;
    QMap<QString, QMap<QString, RemoteRecord>> members_;
    bool writing_{};  // A write and the reads around it finish after a stop, so its result is known.
};

HttpResponse DavProvider::request(const QByteArray& method, QUrl url, const QByteArray& data,
                                  const QByteArray& contentType, const QByteArray& depth,
                                  const QByteArray& condition, bool create)
{
    HttpResponse outcome;
    const auto cancelled = [this] { return !writing_ && QThread::currentThread()->isInterruptionRequested(); };
    const Error stop{Status::unavailable, translate("Desktop sync stopped.")};
    // Servers change or weaken the ETag of a compressed reply, and it has to match the stored one.
    bool plain = true;
    for (int redirect = 0; redirect < 5; ++redirect) {
        if (cancelled()) {
            outcome.error = stop;
            return outcome;
        }
        if (!trusted(method == "PROPFIND" ? url.adjusted(QUrl::RemoveQuery) : url)) {
            outcome.error = {Status::failed, translate("The DAV URL must use HTTPS or an HTTP loopback address and stay on the configured server.")};
            return outcome;
        }
        QNetworkRequest requested(url);
        requested.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        if (plain) requested.setRawHeader("Accept-Encoding", "identity");
        if (!contentType.isEmpty()) requested.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
        if (!depth.isEmpty()) requested.setRawHeader("Depth", depth);
        if (create) requested.setRawHeader("If-None-Match", "*");
        if (!condition.isEmpty()) requested.setRawHeader("If-Match", condition);
        auto* reply = network_.sendCustomRequest(requested, method, data);
        outcome.body.clear();
        bool exceededLimit = false;
        const auto receive = [&] {
            if (reply->bytesAvailable() > maximumResponse - outcome.body.size()) {
                exceededLimit = true;
                reply->abort();
            } else if (!exceededLimit && reply->isReadable()) {
                outcome.body += reply->readAll();
            }
        };
        QEventLoop wait;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, reply, &QNetworkReply::abort);
        QObject::connect(reply, &QNetworkReply::readyRead, &wait, receive);
        QObject::connect(reply, &QNetworkReply::finished, &wait, &QEventLoop::quit);
        timeout.start(25000);
        QTimer interruption;
        QObject::connect(&interruption, &QTimer::timeout, reply, [reply, cancelled] {
            if (cancelled()) reply->abort();
        });
        interruption.start(200);
        if (!reply->isFinished()) wait.exec(QEventLoop::ExcludeUserInputEvents);
        receive();
        outcome.url = url;
        outcome.sent = !notSent(reply->error());
        outcome.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        outcome.etag = reply->rawHeader("ETag");
        outcome.links = reply->rawHeader("Link");
        const auto next = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        const auto encoding = reply->rawHeader("Content-Encoding").trimmed().toLower();
        const auto networkError = reply->error();
        const auto detail = reply->errorString();
        reply->deleteLater();
        if (exceededLimit) {
            outcome.error = {Status::failed, translate("The DAV response exceeds the size limit.")};
            return outcome;
        }
        if (cancelled()) {
            outcome.status = 0;
            outcome.error = stop;
            return outcome;
        }
        if (!timeout.isActive()) {
            outcome.error = {Status::retryLater, translate("The DAV server did not reply in time.")};
            return outcome;
        }
        if (!next.isEmpty()) {
            // Only discovery can follow redirects. The exact resource address is part of a write or read acknowledgement.
            if (method != "PROPFIND" || url.hasQuery()) {
                outcome.error = {Status::failed, translate("The DAV resource redirected away from its stored address.")};
                return outcome;
            }
            url = linkedUrl(url, QString::fromLatin1(next.toEncoded()));
            continue;
        }
        if (plain && !encoding.isEmpty() && encoding != "identity" && (method == "PROPFIND" || method == "GET")) {
            // This server compresses anyway. Qt only unpacks a reply when it chose the encodings itself.
            plain = false;
            continue;
        }
        if (outcome.status == 401 || outcome.status == 403) {
            outcome.error = {Status::unauthorized, translate("The DAV server denied access. Check the username, password and collection permissions.")};
        } else if (outcome.status == 409 || outcome.status == 412) {
            outcome.error = {Status::conflict, translate("The DAV object changed before the operation could be applied.")};
        } else if (outcome.status == 423 || outcome.status == 429 || outcome.status >= 500) {
            outcome.error = {Status::retryLater, translate("The DAV server is temporarily unavailable (HTTP %1).").arg(outcome.status)};
        } else if (outcome.status && (outcome.status < 200 || outcome.status >= 300)) {
            outcome.error = {Status::failed, translate("The DAV server returned HTTP %1.").arg(outcome.status)};
        } else if (networkError != QNetworkReply::NoError) {
            outcome.error = {Status::failed, translate("The DAV request failed: %1").arg(detail)};
        }
        return outcome;
    }
    return {0, {}, {}, {}, {Status::failed, translate("The DAV server redirected too many times.")}};
}

Error DavProvider::find(const QUrl& url, QByteArray depth, const QByteArray& body, QList<Entry>& result, QUrl* effective)
{
    // Accept continuation queries only on the original collection. A partial list can't prove a deletion.
    QUrl page = url, base;
    QSet<QUrl> visited;
    qsizetype bytes = 0;
    const Error incomplete{Status::retryLater, translate("The DAV listing was incomplete. Sync again.")};
    for (int n = 0; n < 128; ++n) {
        if (visited.contains(page)) return incomplete;
        visited.insert(page);
        const auto response = request("PROPFIND", page, body, "application/xml; charset=utf-8", depth);
        if (response.error.status != Status::ok) return response.error;
        bytes += response.body.size();
        if (response.status != 207 || bytes > maximumResponse) return incomplete;
        if (!n) {
            base = response.url;
            if (effective) *effective = base;
        }
        const auto start = result.size();
        if (auto error = multistatus(response.body, result); error.status != Status::ok) return error;
        if (n && result.size() == start) return incomplete;
        if (response.links.isEmpty()) return {};
        static const QRegularExpression link(
            R"link(\s*<([^<>]+)>\s*;\s*rel\s*=\s*(?:"([^"]+)"|([a-z]+))\s*(,|$))link",
            QRegularExpression::CaseInsensitiveOption);
        const auto header = QString::fromLatin1(response.links);
        QUrl next;
        for (qsizetype pos = 0; pos < header.size();) {
            const auto match = link.match(header, pos, QRegularExpression::NormalMatch, QRegularExpression::AnchorAtOffsetMatchOption);
            if (!match.hasMatch()) return incomplete;
            pos = match.capturedEnd();
            if (pos == header.size() && match.captured(4) == ",") return incomplete;
            if (!(match.captured(2) + match.captured(3)).split(' ').contains("next", Qt::CaseInsensitive)) continue;
            if (!next.isEmpty()) return incomplete;
            next = base.resolved(QUrl::fromEncoded(match.captured(1).toLatin1(), QUrl::StrictMode));
            if (!next.isValid() || !next.hasQuery() || next.adjusted(QUrl::RemoveQuery) != base) return incomplete;
        }
        if (next.isEmpty()) return {};
        page = next;
    }
    return incomplete;
}

bool hasPrivilege(const QDomElement& privileges, const char* name)
{
    for (auto child = privileges.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        if (child.namespaceURI() != QLatin1String(dav) || child.localName() != QStringLiteral("privilege")) continue;
        if (!namespacedChild(child, dav, name).isNull()) return true;
    }
    return false;
}

void addCollections(const QUrl& base, const QList<Entry>& entries, QList<Collection>& result)
{
    for (const auto& entry : entries) {
        if (entry.responseStatus >= 400) continue;
        const auto url = linkedUrl(base, entry.href);
        if (url.isEmpty()) continue;
        const auto type = entry.props.value(key(dav, "resourcetype"));
        if (type.isNull()) continue;
        const auto label = entry.props.value(key(dav, "displayname")).text().trimmed();
        const auto privileges = entry.props.value(key(dav, "current-user-privilege-set"));
        const bool fullWrite = privileges.isNull() || hasPrivilege(privileges, "all") || hasPrivilege(privileges, "write");
        const bool writable = fullWrite || (hasPrivilege(privileges, "write-content") && hasPrivilege(privileges, "bind"));
        const bool deletable = fullWrite || hasPrivilege(privileges, "unbind");
        const auto add = [&](PimKind kind) {
            const auto id = collectionId(kind, url);
            for (const auto& existing : result) {
                if (existing.id == id) return;
            }
            auto name = label;
            if (name.isEmpty()) name = url.path(QUrl::FullyDecoded);
            result.append({id, name, kind, writable && !entry.privilegesDenied, deletable && !entry.privilegesDenied});
        };
        if (!namespacedChild(type, cardDav, "addressbook").isNull()) add(PimKind::contacts);
        if (namespacedChild(type, calDav, "calendar").isNull()) continue;
        const auto components = entry.props.value(key(calDav, "supported-calendar-component-set"));
        QSet<QString> supported;
        for (auto item = components.firstChildElement(); !item.isNull(); item = item.nextSiblingElement()) {
            if (item.namespaceURI() == QLatin1String(calDav) && item.localName() == QStringLiteral("comp"))
                supported.insert(item.attribute(QStringLiteral("name")).toUpper());
        }
        if (components.isNull() || supported.contains(QStringLiteral("VEVENT"))) add(PimKind::calendar);
        if (components.isNull() || supported.contains(QStringLiteral("VTODO"))) add(PimKind::tasks);
        if (components.isNull() || supported.contains(QStringLiteral("VJOURNAL"))) add(PimKind::memos);
    }
}

Error DavProvider::discover(const QUrl& url, QList<Collection>& result, bool& recognized)
{
    QUrl effective;
    QList<Entry> initial;
    auto error = find(url, "0", discoveryBody, initial, &effective);
    if (error.status != Status::ok) return error;
    recognized = true;
    addCollections(effective, initial, result);
    QList<QUrl> homes;
    QList<QUrl> principals;
    const auto collect = [](const QUrl& base, const QDomElement& property, QList<QUrl>& urls) {
        for (auto href = property.firstChildElement(); !href.isNull(); href = href.nextSiblingElement()) {
            if (href.namespaceURI() != QLatin1String(dav) || href.localName() != QStringLiteral("href")) continue;
            const auto target = linkedUrl(base, href.text().trimmed());
            if (!target.isEmpty() && !urls.contains(target)) urls.append(target);
        }
    };
    for (const auto& entry : initial) {
        collect(effective, entry.props.value(key(dav, "current-user-principal")), principals);
        collect(effective, entry.props.value(key(cardDav, "addressbook-home-set")), homes);
        collect(effective, entry.props.value(key(calDav, "calendar-home-set")), homes);
    }
    Error missing;
    for (const auto& principal : principals) {
        QList<Entry> entries;
        QUrl actual;
        error = find(principal, "0", discoveryBody, entries, &actual);
        if (error.status != Status::ok) { missing = error; continue; }
        for (const auto& entry : entries) {
            collect(actual, entry.props.value(key(cardDav, "addressbook-home-set")), homes);
            collect(actual, entry.props.value(key(calDav, "calendar-home-set")), homes);
        }
    }
    if (homes.isEmpty() && result.isEmpty()) homes.append(effective);
    for (const auto& home : homes) {
        QList<Entry> entries;
        QUrl actual;
        error = find(home, "1", discoveryBody, entries, &actual);
        if (error.status == Status::ok) addCollections(actual, entries, result);
        else missing = error;
    }
    return result.isEmpty() ? missing : Error{};
}

Error DavProvider::collections(QString& accountId, QList<Collection>& result)
{
    if (!trusted(endpoint_)) return {Status::failed, translate("Enter an HTTPS DAV URL or an HTTP loopback URL.")};
    result.clear();
    bool recognized = false;
    auto latest = discover(endpoint_, result, recognized);
    if (latest.status == Status::unauthorized) return latest;
    if (result.isEmpty() && (endpoint_.path().isEmpty() || endpoint_.path() == QStringLiteral("/"))) {
        for (const auto& route : {QStringLiteral("/.well-known/carddav"), QStringLiteral("/.well-known/caldav")}) {
            auto fallback = endpoint_;
            fallback.setPath(route);
            const auto error = discover(fallback, result, recognized);
            if (error.status == Status::unauthorized && result.isEmpty()) return error;
            if (error.status != Status::ok && latest.status == Status::ok) latest = error;
        }
    }
    if (!recognized || (result.isEmpty() && latest.status != Status::ok)) return latest;
    if (result.isEmpty()) return {Status::failed, translate("No address books, calendars or task lists were found at this DAV URL.")};
    accountId = urlId(directory(endpoint_)) + '|' + QString::fromLatin1(QUrl::toPercentEncoding(username_));
    return {};
}

Error DavProvider::read(const Collection& collection, const QUrl& resource, RemoteRecord& result, QByteArray* payload)
{
    const auto response = request("GET", resource);
    if (response.status == 404 || response.status == 410)
        return {Status::conflict, translate("The DAV object no longer exists.")};
    if (response.error.status != Status::ok) return response.error;
    if (response.status != 200) return {Status::failed, translate("The DAV server returned no resource content.")};
    result = {};
    result.id = urlId(resource);
    result.revision = QString::fromUtf8(response.etag);
    result.record.kind = collection.kind;
    QString decodeError;
    result.supported = collection.kind == PimKind::contacts ? decodeVCard(response.body, result.record, decodeError)
                       : decodeICalendar(response.body, collection.kind, result.record, decodeError);
    // Keep revisions for reporting, while refusing writes without a strong validator.
    if (result.supported && (!strongTag(response.etag) || result.revision.toUtf8() != response.etag)) {
        result.supported = false;
        decodeError = translate("The DAV server gave no usable revision.");
    }
    if (!result.supported) result.problem = decodeError;
    result.otherKind = !result.supported && collection.kind != PimKind::contacts && holdsOtherKind(response.body, collection.kind);
    if (payload) *payload = response.body;
    return {};
}

Error DavProvider::snapshot(const Collection& collection, Snapshot& result)
{
    result = {};
    result.complete = false;
    const auto url = collectionUrl(collection);
    if (!trusted(url)) return {Status::failed, translate("The DAV collection address is invalid.")};
    QList<Entry> entries;
    QUrl effective;
    auto error = find(url, "1", membersBody, entries, &effective);
    if (error.status != Status::ok) return error;
    if (urlId(directory(effective)) != urlId(directory(url)))
        return {Status::conflict, translate("The DAV collection moved. Select it again before syncing.")};
    bool sawCollection = false;
    QSet<QString> ids;
    QMap<QString, RemoteRecord> cache;
    const auto previous = members_.constFind(collection.id);
    for (const auto& entry : entries) {
        const auto resource = linkedUrl(effective, entry.href);
        if (resource.isEmpty() || (entry.responseStatus && (entry.responseStatus < 200 || entry.responseStatus >= 300)))
            return {Status::failed, translate("The DAV collection returned an incomplete resource listing.")};
        if (urlId(directory(resource)) == urlId(directory(url))) {
            sawCollection = !namespacedChild(entry.props.value(key(dav, "resourcetype")), dav, "collection").isNull();
            continue;
        }
        const auto type = entry.props.value(key(dav, "resourcetype"));
        if (!namespacedChild(type, dav, "collection").isNull()) continue;
        const auto id = urlId(resource);
        if (!directChild(url, resource) || type.isNull() || ids.contains(id))
            return {Status::failed, translate("The DAV collection returned a resource outside its direct listing.")};
        ids.insert(id);
        const auto etag = entry.props.value(key(dav, "getetag")).text().trimmed();
        RemoteRecord record;
        const auto old = previous == members_.cend() ? nullptr : &previous.value();
        const auto known = old ? old->constFind(id) : QMap<QString, RemoteRecord>::const_iterator{};
        if (old && known != old->cend() && strongTag(etag.toUtf8()) && known->revision == etag) {
            record = known.value();
        } else {
            error = read(collection, resource, record);
            if (error.status != Status::ok) return error;
            if (strongTag(etag.toUtf8()) && record.revision != etag)
                return {Status::retryLater, translate("The DAV collection changed while Frondly was reading it. Sync again.")};
        }
        cache.insert(id, record);
        // A shared calendar can contain events, tasks and journals. Wrong-kind resources stay
        // in the list as unsupported to prevent mistaken deletes and are never written in this collection.
        result.records.append(std::move(record));
    }
    result.complete = sawCollection;
    if (!result.complete)
        return {Status::failed, translate("The DAV server did not include the requested collection in its listing.")};
    members_.insert(collection.id, std::move(cache));
    return {};
}

std::optional<frondSync::PimRecord> DavProvider::projected(const Collection& collection,
                                                           const frondSync::PimRecord& record) const
{
    QString error;
    frondSync::PimRecord result;
    const auto uid = QStringLiteral("frondly");
    const bool stored = collection.kind == PimKind::contacts
        ? decodeVCard(encodeVCard(record, uid, {}, error), result, error)
        : decodeICalendar(encodeICalendar(record, uid, {}, error), collection.kind, result, error);
    return stored ? std::optional(result) : std::nullopt;
}

QStringList DavProvider::createdIds(const Collection& collection, const QString& createKey) const
{
    const auto uid = QUuid::fromString(createKey);
    const auto url = collectionUrl(collection);
    if (uid.isNull() || !url.isValid()) return {};
    return {urlId(createdUrl(url, collection.kind, uid))};
}

Error DavProvider::write(const Collection& collection, const WriteRequest& operation, RemoteRecord& result)
{
    const QScopedValueRollback writing(writing_, true);
    const auto url = collectionUrl(collection);
    if (!trusted(url)) return {Status::rejected, translate("The DAV collection address is invalid.")};
    const bool create = operation.operation == WriteRequest::Operation::create;
    const bool remove = operation.operation == WriteRequest::Operation::remove;
    if (!remove && operation.record.kind != collection.kind)
        return {Status::unsupported, translate("The record kind does not match the DAV collection.")};
    if ((!remove && !collection.writable) || (remove && !collection.deletable))
        return {Status::unsupported, translate("The DAV collection does not allow this write.")};
    const auto uid = QUuid::fromString(operation.createKey);
    const bool addressBook = collection.kind == PimKind::contacts;
    const auto resource = create ? createdUrl(url, collection.kind, uid)
                                 : QUrl::fromEncoded(operation.id.toLatin1(), QUrl::StrictMode);
    const auto expected = operation.expectedRevision.toUtf8();
    if (!trusted(resource) || !directChild(url, resource) || (create && uid.isNull()) ||
        (!create && !strongTag(expected)))
        return {Status::conflict, translate("The DAV operation has no safe resource address or revision.")};
    if (remove) {
        const auto response = request("DELETE", resource, {}, {}, {}, expected);
        if (response.status == 404 || response.status == 410 || (response.status >= 200 && response.status < 300)) {
            result = {};
            result.id = urlId(resource);
            result.record.kind = collection.kind;
            result.record.deleted = true;
            return {};
        }
        return refusal(response);
    }
    QByteArray previous;
    if (!create) {
        RemoteRecord original;
        const auto error = read(collection, resource, original, &previous);
        if (error.status != Status::ok) return beforeWrite(error, operation.retry);
        if (!original.supported) return {Status::unsupported, translate("The DAV object cannot be updated without losing data.")};
        if (original.revision != operation.expectedRevision)
            return {Status::conflict, translate("The DAV object changed before Frondly could update it.")};
    }
    QString failed;
    const auto stable = uid.toString(QUuid::WithoutBraces);
    const auto bytes = addressBook ? encodeVCard(operation.record, stable, previous, failed)
                      : encodeICalendar(operation.record, stable, previous, failed);
    if (bytes.isEmpty())
        return {Status::unsupported, failed.isEmpty() ? translate("This record cannot be represented on the DAV server.") : failed};
    const auto contentType = addressBook ? "text/vcard; charset=utf-8" : "text/calendar; charset=utf-8";
    const auto response = request("PUT", resource, bytes, contentType, {}, create ? QByteArray{} : expected, create);
    if (response.status < 200 || response.status >= 300) {
        auto refused = refusal(response);
        if (create && (response.status == 404 || response.status == 410)) refused.status = Status::rejected;
        const bool definite = refused.status == Status::rejected;
        // An attempt whose reply was lost can already be stored. Qt can also send a request again on a new connection.
        if (response.status != 412 && !(definite && create && operation.retry)) return refused;
        RemoteRecord current;
        QByteArray stored;
        auto error = read(collection, resource, current, &stored);
        if (error.status == Status::conflict) return refused;
        if (error.status != Status::ok) return create ? afterWrite(error) : refused;
        const auto uidOf = [&](const QByteArray& text) {
            return addressBook ? vCardUid(text) : iCalendarUid(text, collection.kind);
        };
        frondSync::PimRecord proposed;
        const bool readable = addressBook ? decodeVCard(bytes, proposed, failed)
                            : decodeICalendar(bytes, collection.kind, proposed, failed);
        if (current.supported && readable && uidOf(stored) == uidOf(bytes) && proposed.fields == current.record.fields &&
            proposed.category == current.record.category && proposed.secret == current.record.secret) {
            result = current;
            return {};
        }
        if (!create) return refused;
        return {Status::conflict, translate("A different DAV object already occupies the reserved address.")};
    }
    auto error = afterWrite(read(collection, resource, result));
    if (error.status == Status::ok && (!result.supported ||
        (strongTag(response.etag) && result.revision.toUtf8() != response.etag)))
        return {Status::unconfirmed, translate("The DAV server stored an object that Frondly cannot verify.")};
    return error;
}
}  // namespace

std::unique_ptr<Provider> makeDavProvider(const QUrl& endpoint, const QString& username, const QString& password)
{
    return std::make_unique<DavProvider>(endpoint, username, password);
}
}  // namespace frondly::pim
