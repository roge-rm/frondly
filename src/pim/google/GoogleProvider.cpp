#include "GoogleProvider.h"
#include "GoogleRecords.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include <optional>

#ifdef Q_OS_UNIX
#include <fcntl.h>
#include <unistd.h>
#endif

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using google::HttpRequest;
using google::HttpReply;
using google::Parameters;

QString tr(const char* value) { return QCoreApplication::translate("GooglePim", value); }

const auto peopleBase = QStringLiteral("https://people.googleapis.com/v1/");
const auto calendarBase = QStringLiteral("https://www.googleapis.com/calendar/v3/");
const auto contactsId = QStringLiteral("google-contacts");

bool contactId(const QString& id)
{
    static const QRegularExpression valid(QStringLiteral("^people/[A-Za-z0-9_-]{1,255}$"),
                                          QRegularExpression::DontCaptureOption);
    return valid.match(id).hasMatch();
}

bool pathPart(const QString& value)
{
    return !value.isEmpty() && value.size() <= 1024 && value != "." && value != ".." &&
        !value.contains('/') && !value.contains('\\') && !value.contains(QChar::Null);
}

bool headerValue(const QString& value)
{
    if (value.isEmpty() || value.size() > 8192) return false;
    for (const auto ch : value)
        if (ch.unicode() < 0x21 || ch.unicode() > 0x7e) return false;
    return true;
}

QString part(const QString& value)
{
    return QString::fromLatin1(QUrl::toPercentEncoding(value));
}

QString digest(const QString& value)
{
    return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex());
}

Error failure(const HttpReply& reply, bool mutation)
{
    const auto body = QJsonDocument::fromJson(reply.body).object().value("error").toObject();
    const auto reason = body.value("status").toString();
    bool conditionFailed = reason == "FAILED_PRECONDITION";
    bool quota = reason == "RESOURCE_EXHAUSTED";
    for (const auto& item : body.value("errors").toArray()) {
        const auto detail = item.toObject().value("reason").toString();
        conditionFailed |= detail == "failedPrecondition";
        quota |= detail == "rateLimitExceeded" || detail == "userRateLimitExceeded" || detail == "quotaExceeded" ||
            detail == "dailyLimitExceeded" || detail == "calendarUsageLimitsExceeded";
    }
    if (conditionFailed || reply.status == 412 || reply.status == 409)
        return {Status::conflict, tr("The Google record changed. Preview the sync again.")};
    const auto later = tr("Google could not confirm the request. Try the preview again later.");
    if (reply.unsent)
        return {Status::unavailable, reply.interrupted ? tr("Google sync was cancelled.") : tr("Google could not be reached.")};
    if (reply.status == 429 || (quota && reply.status < 500))
        return {Status::unavailable, tr("Google is limiting requests. Try the preview again later.")};
    if (reply.status == 0) return {Status::retryLater, reply.interrupted ? tr("Google sync was cancelled.") : later};
    // Other server errors can come from the one record.
    if (reply.status >= 500 || reply.status == 408)
        return {mutation && (reply.status < 502 || reply.status > 504) && reply.status != 408 ?
            Status::unconfirmed : Status::retryLater, later};
    if (reply.status == 401 || (!mutation && reply.status == 403))
        return {Status::unauthorized, tr("Google denied access. Sign in with the right account and permissions.")};
    if (reply.status == 404 || reply.status == 410)
        return {Status::conflict, tr("The Google collection or record is no longer available.")};
    if (mutation && reply.status == 403) return {Status::rejected, tr("Google doesn't allow this change.")};
    if (mutation && reply.status >= 300) return {Status::rejected, tr("Google rejected the fields in this record.")};
    return {mutation ? Status::unconfirmed : Status::failed, tr("The Google response could not be used.")};
}

Error object(const HttpReply& reply, QJsonObject& result, bool mutation = false)
{
    result = {};
    if (reply.status < 200 || reply.status >= 300) return failure(reply, mutation);
    const auto parsed = QJsonDocument::fromJson(reply.body);
    if (!parsed.isObject() || parsed.object().contains("error"))
        return {mutation ? Status::unconfirmed : Status::failed, tr("Google returned an invalid response.")};
    result = parsed.object();
    return {};
}

Error unknownCreate(Status status = Status::unconfirmed)
{
    return {status, tr("A Google contact create is unconfirmed. Check Google Contacts, then preview again. Frondly will not repeat the create.")};
}

bool sameCreatedRecord(const RemoteRecord& expected, const RemoteRecord& actual)
{
    return actual.supported && expected.record.kind == actual.record.kind &&
        expected.record.fields == actual.record.fields && expected.record.secret == actual.record.secret;
}

QString contactReceipt(const QString& account, const QString& key)
{
    const auto home = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return home.isEmpty() ? QString{} : QDir(home).filePath(QStringLiteral("google-contact-creates/") + digest(account + '\n' + key));
}

// A process claims a create key before POST. The empty receipt survives crashes
// and an uncertain POST is recovered only by finding the marker in Google.
Error reserveContactCreate(const QString& account, const QString& key, QString& path)
{
    path = contactReceipt(account, key);
    const auto directory = QFileInfo(path).path();
    if (path.isEmpty() || !QDir().mkpath(directory))
        return {Status::failed, tr("Could not save the Google contact create receipt.")};
    QFile receipt(path);
    if (!receipt.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return receipt.exists() ? unknownCreate() : Error{Status::failed, tr("Could not save the Google contact create receipt.")};
    if (!receipt.flush())
        return {Status::failed, tr("Could not save the Google contact create receipt.")};
#ifdef Q_OS_UNIX
    const int directoryHandle = ::open(directory.toLocal8Bit().constData(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    const bool synced = directoryHandle >= 0 && ::fsync(receipt.handle()) == 0 && ::fsync(directoryHandle) == 0;
    if (directoryHandle >= 0) ::close(directoryHandle);
    if (!synced) return {Status::failed, tr("Could not save the Google contact create receipt.")};
#endif
    return {};
}

class GoogleProvider final : public Provider {
public:
    GoogleProvider(QString token, PimKind kind, google::Exchange send)
        : token(std::move(token)), kind(kind), send(std::move(send)) {}

    Error collections(QString& accountId, QList<Collection>& result) override
    {
        result.clear();
        if (const auto error = identify(); error.status != Status::ok) return error;
        accountId = account;
        if (kind == PimKind::contacts) {
            result.append({contactsId, tr("Google Contacts"), PimKind::contacts, true, false});
            return {};
        }
        if (kind != PimKind::calendar) return {Status::unsupported, tr("Google sync supports contacts and calendar.")};
        QList<QJsonObject> rows;
        const auto error = list(calendarBase + "users/me/calendarList", {{"maxResults", "250"}}, "items", rows);
        if (error.status != Status::ok) return error;
        calendars.clear();
        for (const auto& row : rows) {
            const auto id = row.value("id").toString();
            const auto access = row.value("accessRole").toString();
            if (!pathPart(id) || calendars.contains(id))
                return {Status::failed, tr("Google returned an invalid calendar list.")};
            if (access != "owner" && access != "writer" && access != "reader") continue;
            calendars.insert(id, row);
            auto label = row.value("summaryOverride").toString();
            if (label.isEmpty()) label = row.value("summary").toString(id);
            const bool writable = access == "owner" || access == "writer";
            result.append({id, label, PimKind::calendar, writable, writable});
        }
        return {};
    }

    Error snapshot(const Collection& collection, Snapshot& result) override
    {
        result = {};
        result.complete = false;
        const auto error = validateCollection(collection);
        if (error.status != Status::ok) return error;
        QList<QJsonObject> rows;
        const auto loaded = kind == PimKind::contacts ? contacts(rows) : list(events(collection), {
            {"maxResults", "2500"}, {"singleEvents", "false"}, {"showDeleted", "true"}}, "items", rows);
        if (loaded.status != Status::ok) return loaded;
        QSet<QString> seen;
        QSet<QString> overrides;
        if (kind == PimKind::calendar)
            for (const auto& row : rows)
                if (const auto master = row.value("recurringEventId").toString(); !master.isEmpty()) overrides.insert(master);
        for (const auto& row : rows) {
            auto item = kind == PimKind::contacts ? google::contactRecord(row) : google::eventRecord(row);
            if ((kind == PimKind::contacts ? !contactId(item.id) : !pathPart(item.id)) || seen.contains(item.id))
                return {Status::failed, tr("Google returned an invalid or duplicate record ID.")};
            seen.insert(item.id);
            if (kind == PimKind::contacts && row.value("metadata").toObject().value("deleted").toBool()) continue;
            if (kind == PimKind::calendar) {
                if (row.value("status") == "cancelled" && row.value("recurringEventId").toString().isEmpty()) continue;
                if (overrides.contains(item.id)) {
                    item.supported = false;
                    item.problem = tr("The event has changed occurrences. Edit it in Google Calendar.");
                }
            }
            result.records.append(std::move(item));
        }
        blockedSeries.insert(collection.id, overrides);
        if (kind == PimKind::contacts) rememberCreates(rows);
        result.complete = true;
        return {};
    }

    Error write(const Collection& collection, const WriteRequest& request, RemoteRecord& result) override
    {
        result = {};
        const auto error = validateCollection(collection);
        if (error.status != Status::ok) return beforeWrite(error, request.retry);
        if (!collection.writable || request.record.kind != kind)
            return {Status::unsupported, tr("This Google collection cannot accept the record.")};
        return kind == PimKind::contacts ? changeContact(request, result) : changeEvent(collection, request, result);
    }

    std::optional<frondSync::PimRecord> projected(const Collection& collection, const frondSync::PimRecord& record) const override
    {
        const WriteRequest request{WriteRequest::Operation::create, record, {}, {}, {}};
        QJsonObject data;
        if (kind == PimKind::contacts) {
            if (google::contactChanges({}, request, data).status != Status::ok) return std::nullopt;
            return google::contactRecord(data).record;
        }
        const auto zone = calendars.value(collection.id).value("timeZone").toString();
        if (google::eventChanges({}, request, zone, data).status != Status::ok) return std::nullopt;
        data["id"] = data["etag"] = QStringLiteral("projected");
        const auto result = google::eventRecord(data);
        return result.supported ? std::optional(result.record) : std::nullopt;
    }

    QStringList createdIds(const Collection&, const QString& createKey) const override
    {
        if (createKey.isEmpty()) return {};
        if (kind == PimKind::calendar) return {digest(createKey)};
        return createdContacts ? QStringList(createdContacts->values(createKey)) : QStringList{};
    }

private:
    QString token;
    PimKind kind;
    google::Exchange send;
    QString account;
    QHash<QString, QJsonObject> calendars;
    QHash<QString, QSet<QString>> blockedSeries;
    std::optional<QMultiHash<QString, QString>> createdContacts;  // Create keys and contact IDs in the last list.

    HttpReply call(const QString& target, const QByteArray& method = "GET", const Parameters& query = {},
                   const QJsonObject& payload = {}, const QString& etag = {}) const
    {
        const bool interrupted = QThread::currentThread()->isInterruptionRequested();
        if (!headerValue(token) || interrupted) return {0, {}, interrupted, true};
        HttpRequest request{google::queryUrl(QUrl(target, QUrl::StrictMode), query), method,
                            {{"Authorization", "Bearer " + token.toUtf8()}, {"Accept", "application/json"}}, {}};
        request.finish = method != "GET";
        if (!etag.isEmpty()) request.headers.append({"If-Match", etag.toUtf8()});
        if (method == "POST" || method == "PATCH") {
            request.headers.emplaceBack("Content-Type", "application/json");
            request.body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        }
        return send(request);
    }

    Error identify()
    {
        if (!account.isEmpty()) return {};
        if (!headerValue(token)) return {Status::unauthorized, tr("Sign in to Google to load collections.")};
        QJsonObject data;
        const auto error = object(call(QStringLiteral("https://openidconnect.googleapis.com/v1/userinfo")), data);
        if (error.status != Status::ok) return error;
        const auto subject = data.value("sub").toString();
        if (subject.isEmpty() || subject.size() > 255 || !headerValue(subject))
            return {Status::unauthorized, tr("Google did not identify the signed-in account.")};
        account = QStringLiteral("google:") + subject;
        return {};
    }

    Error validateCollection(const Collection& collection)
    {
        if (collection.kind != kind)
            return {Status::unsupported, tr("Choose the matching Google collection.")};
        if (kind == PimKind::contacts && collection.id == contactsId) return identify();
        if (kind != PimKind::calendar || !pathPart(collection.id))
            return {Status::unsupported, tr("Choose the matching Google collection.")};
        if (!calendars.contains(collection.id)) {
            QString ignored;
            QList<Collection> available;
            const auto error = collections(ignored, available);
            if (error.status != Status::ok) return error;
        }
        if (!calendars.contains(collection.id)) return {Status::conflict, tr("This calendar is no longer available in Google.")};
        return {};
    }

    Error list(const QString& url, const Parameters& parameters, const QString& field, QList<QJsonObject>& rows) const
    {
        rows.clear();
        QSet<QString> seen;
        QString page;
        for (int count = 0; count < 512; ++count) {
            auto query = parameters;
            if (!page.isEmpty()) query.append({"pageToken", page});
            QJsonObject result;
            const auto error = object(call(url, "GET", query), result);
            if (error.status != Status::ok) return error;
            const auto values = result.value(field);
            const auto tokenValue = result.value("nextPageToken");
            if ((!values.isUndefined() && !values.isArray()) || (!tokenValue.isUndefined() && !tokenValue.isString()))
                return {Status::failed, tr("Google returned an invalid page.")};
            for (const auto& value : values.toArray()) {
                if (!value.isObject() || rows.size() >= 100000)
                    return {Status::failed, tr("The Google list is too large or could not be read.")};
                rows.append(value.toObject());
            }
            page = tokenValue.toString();
            if (page.isEmpty()) return {};
            if (page.size() > 8192 || seen.contains(page)) break;
            seen.insert(page);
        }
        return {Status::retryLater, tr("Google returned an incomplete list. No changes were made.")};
    }

    Error contacts(QList<QJsonObject>& rows) const
    {
        return list(peopleBase + "people/me/connections", {{"personFields", QLatin1String(google::contactFields)},
            {"sources", "READ_SOURCE_TYPE_CONTACT"}, {"pageSize", "1000"}}, "connections", rows);
    }

    QString events(const Collection& collection) const
    {
        return calendarBase + "calendars/" + part(collection.id) + "/events";
    }

    void rememberCreates(const QList<QJsonObject>& rows)
    {
        createdContacts.emplace();
        for (const auto& row : rows)
            for (const auto& item : row.value("clientData").toArray())
                if (item.toObject().value("key") == google::markerKey)
                    createdContacts->insert(item.toObject().value("value").toString(), row.value("resourceName").toString());
    }

    Error createContact(const WriteRequest& request, RemoteRecord& result)
    {
        QJsonObject patch;
        if (const auto error = google::contactChanges({}, request, patch); error.status != Status::ok) return error;
        if (patch.isEmpty()) return {Status::unsupported, tr("This record has no fields Google Contacts can store.")};
        // The list from this run's snapshot can only show that a key is unused. A receipt means an earlier
        // POST may have arrived, so that and a used key need a new list.
        QList<QJsonObject> rows;
        if (!createdContacts || createdContacts->contains(request.createKey) ||
            QFile::exists(contactReceipt(account, request.createKey))) {
            if (const auto error = contacts(rows); error.status != Status::ok) return beforeWrite(error, request.retry);
            rememberCreates(rows);
        }
        QJsonObject existing;
        for (const auto& row : rows) {
            if (!google::markedContact(row, request.createKey)) continue;
            if (!existing.isEmpty()) return {Status::conflict, tr("Google contains more than one copy of this contact.")};
            existing = row;
        }
        if (!existing.isEmpty()) {
            const auto recovered = google::contactRecord(existing);
            // Both copies are projected through the same mapper, ignoring Google-only fields.
            if (!sameCreatedRecord(google::contactRecord(patch), recovered))
                return {Status::conflict, tr("The contact changed in Google before Frondly confirmed its creation.")};
            result = recovered;
            return validResult(result, PimKind::contacts);
        }
        patch["clientData"] = QJsonArray{QJsonObject{{"key", google::markerKey}, {"value", request.createKey}}};
        QString receipt;
        if (const auto error = reserveContactCreate(account, request.createKey, receipt); error.status != Status::ok) return error;
        const auto reply = call(peopleBase + "people:createContact", "POST",
            {{"personFields", QLatin1String(google::contactFields)}, {"sources", "READ_SOURCE_TYPE_CONTACT"}}, patch);
        QJsonObject response;
        auto written = object(reply, response, true);
        if (written.status != Status::ok) {
            // A new contact has no revision that could have changed.
            if (written.status == Status::conflict) written.status = reply.status == 409 ? Status::unconfirmed : Status::rejected;
            if (written.status == Status::unconfirmed || written.status == Status::retryLater) return unknownCreate(written.status);
            QFile::remove(receipt);
            return written;
        }
        result = google::contactRecord(response);
        return validResult(result, PimKind::contacts);
    }

    Error changeContact(const WriteRequest& request, RemoteRecord& result)
    {
        if (request.operation == WriteRequest::Operation::remove)
            return {Status::unsupported, tr("Delete Google contacts in Google Contacts.")};
        if (request.operation == WriteRequest::Operation::create) {
            if (request.createKey.isEmpty() || request.createKey.size() > 128)
                return {Status::rejected, tr("The Google contact is missing its create key.")};
            return createContact(request, result);
        }
        if (!contactId(request.id) || !headerValue(request.expectedRevision))
            return {Status::conflict, tr("The Google contact has no usable revision.")};
        const Parameters readFields{{"personFields", QLatin1String(google::contactFields)},
                                    {"sources", "READ_SOURCE_TYPE_CONTACT"}};
        QJsonObject existing;
        const auto error = object(call(peopleBase + request.id, "GET", readFields), existing);
        if (error.status != Status::ok) return beforeWrite(error, request.retry);
        const auto before = google::contactRecord(existing);
        if (before.id != request.id || before.revision != request.expectedRevision)
            return {Status::conflict, tr("The Google contact changed. Preview the sync again.")};
        if (!before.supported) return {Status::unsupported, tr("This Google contact cannot be changed.")};
        QJsonObject patch;
        if (const auto issue = google::contactChanges(existing, request, patch); issue.status != Status::ok) return issue;
        if (patch.isEmpty()) {
            result = before;
            return {};
        }
        auto update = readFields;
        update.append({"updatePersonFields", patch.keys().join(',')});
        patch["metadata"] = QJsonObject{{"sources", existing.value("metadata").toObject().value("sources")}};
        QJsonObject response;
        const auto written = object(call(peopleBase + request.id + ":updateContact", "PATCH", update, patch),
                                    response, true);
        if (written.status != Status::ok) return written;
        result = google::contactRecord(response);
        return validResult(result, PimKind::contacts);
    }

    Error changeEvent(const Collection& collection, const WriteRequest& request, RemoteRecord& result)
    {
        const auto info = calendars.value(collection.id);
        const auto access = info.value("accessRole").toString();
        if (access != "owner" && access != "writer") return {Status::unsupported, tr("This Google calendar is read-only.")};
        const bool create = request.operation == WriteRequest::Operation::create;
        const bool remove = request.operation == WriteRequest::Operation::remove;
        if (create && (request.createKey.isEmpty() || request.createKey.size() > 128))
            return {Status::rejected, tr("The event is missing its create key.")};
        const auto id = create ? digest(request.createKey) : request.id;
        if (!pathPart(id) || (!create && !headerValue(request.expectedRevision)))
            return {Status::conflict, tr("The Google event has no usable revision.")};
        const auto url = events(collection) + '/' + part(id);
        const auto zone = info.value("timeZone").toString();
        QJsonObject patch;
        if (create) {
            const auto error = google::eventChanges({}, request, zone, patch);
            if (error.status != Status::ok) return error;
            patch["id"] = id;
            patch["extendedProperties"] = QJsonObject{{"private", QJsonObject{{google::markerKey, request.createKey}}}};
        }
        const auto details = call(url);
        QJsonObject existing;
        const Error deleted{Status::conflict, tr("The event was deleted in Google before Frondly confirmed it. "
                                                 "Discard it in the preview, then you can send it again.")};
        if (create && details.status == 410) return deleted;
        if (details.status == 404) {
            if (!create) {
                if (!remove) return failure(details, false);
                result.id = id;
                return {};
            }
        } else {
            const auto error = object(details, existing);
            if (error.status != Status::ok) return beforeWrite(error, request.retry);
            const auto before = google::eventRecord(existing);
            // Google keeps the ID of a deleted event, so it can't be used again.
            if (create && before.id == id && existing.value("status") == "cancelled") return deleted;
            if (create) {
                const auto marker = existing.value("extendedProperties").toObject().value("private").toObject()
                    .value(google::markerKey);
                if (before.id != id || marker != request.createKey)
                    return {Status::conflict, tr("A Google event already uses this record ID.")};
                auto proposed = patch;
                proposed["etag"] = QStringLiteral("pending");
                const auto expected = google::eventRecord(proposed);
                if (!expected.supported || !sameCreatedRecord(expected, before))
                    return {Status::conflict, tr("The event changed in Google before Frondly confirmed its creation.")};
                result = before;
                return validResult(result, PimKind::calendar);
            }
            if (before.id != id || before.revision != request.expectedRevision)
                return {Status::conflict, tr("The Google event changed. Preview the sync again.")};
            if (!before.supported || blockedSeries.value(collection.id).contains(id))
                return {Status::unsupported, tr("This Google event must be managed in Google Calendar.")};
        }
        const bool recurring = !existing.value("recurrence").toArray().isEmpty();
        if (remove) {
            if (recurring || !collection.deletable)
                return {Status::unsupported, tr("Delete recurring Google events in Google Calendar.")};
            const auto removed = call(url, "DELETE", {{"sendUpdates", "none"}}, {}, request.expectedRevision);
            if (removed.status != 204 && removed.status != 404 && removed.status != 410) return failure(removed, true);
            result.id = id;
            return {};
        }
        if (!create) {
            const auto error = google::eventChanges(existing, request, zone, patch);
            if (error.status != Status::ok) return error;
        }
        if (recurring && (patch.contains("recurrence") || patch.contains("start") || patch.contains("end")))
            return {Status::unsupported, tr("Change the timing of recurring Google events in Google Calendar.")};
        if (patch.isEmpty() && !create) {
            result = google::eventRecord(existing);
            return {};
        }
        QJsonObject saved;
        const auto reply = call(create ? events(collection) : url, create ? "POST" : "PATCH",
                                {{"sendUpdates", "none"}}, patch, create ? QString{} : request.expectedRevision);
        const auto written = object(reply, saved, true);
        if (written.status != Status::ok)
            return {create && written.status == Status::conflict && reply.status != 409 ? Status::rejected : written.status,
                    written.message};
        result = google::eventRecord(saved);
        return validResult(result, PimKind::calendar);
    }

    static Error validResult(const RemoteRecord& result, PimKind kind)
    {
        const bool valid = kind == PimKind::contacts ? contactId(result.id) : pathPart(result.id);
        if (!valid || !headerValue(result.revision) || !result.supported)
            return {Status::unconfirmed, tr("Google did not confirm the stored record. Preview the sync again.")};
        return {};
    }
};
}  // namespace

std::unique_ptr<Provider> makeGoogleProvider(const QString& accessToken, frondSync::PimKind kind,
                                             google::Exchange request)
{
    return std::make_unique<GoogleProvider>(accessToken, kind, std::move(request));
}

}  // namespace frondly::pim
