#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrlQuery>

#include <cstdio>
#include <cstdlib>
#include <utility>

#include "ContactSlots.h"
#include "pim/google/GoogleOAuth.h"
#include "pim/google/GoogleProvider.h"
#include "pim/google/GoogleRecords.h"

using namespace frondly::pim;
using google::HttpReply;
using google::HttpRequest;
using frondSync::PimKind;

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); std::abort(); } } while (false)

namespace {

HttpReply reply(int status, const QJsonObject& body)
{
    return {status, QJsonDocument(body).toJson(QJsonDocument::Compact), false};
}

QJsonObject contact(const QString& id, const QString& etag, const QString& first)
{
    return {
        {"resourceName", id},
        {"metadata", QJsonObject{{"sources", QJsonArray{QJsonObject{{"type", "CONTACT"}, {"id", id}, {"etag", etag}}}}}},
        {"names", QJsonArray{QJsonObject{{"givenName", first}, {"middleName", "Keep"}, {"displayName", first}}}},
        {"organizations", QJsonArray{QJsonObject{{"name", "Example"}, {"department", "Keep"}}}}
    };
}

void contacts()
{
    auto entry = contact("people/c12", "rev1", "Dan");
    QJsonObject created;
    int posts = 0;
    int updates = 0;
    bool loseCreate = true;
    bool suppressCreate = false;
    bool brokenPage = false;
    auto send = [&](const HttpRequest& request) -> HttpReply {
        CHECK(request.url.scheme() == "https");
        CHECK(request.headers.first().second == "Bearer fake-token");
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub", "account-1"}});
        CHECK(request.url.host() == "people.googleapis.com");
        const QUrlQuery query(request.url);
        const QString path = request.url.path();
        if (path == "/v1/people/me/connections") {
            if (!query.hasQueryItem("pageToken"))
                return reply(200, {{"connections", QJsonArray{entry}}, {"nextPageToken", "next+&tail"}});
            CHECK(query.queryItemValue("pageToken", QUrl::FullyDecoded) == "next+&tail");
            if (brokenPage) return reply(200, {{"connections", QJsonArray{entry}}, {"nextPageToken", "next+&tail"}});
            return reply(200, {{"connections", created.isEmpty() ? QJsonArray{} : QJsonArray{created}}});
        }
        if (path == "/v1/people/c12") return reply(200, entry);
        if (path == "/v1/people/c12:updateContact") {
            ++updates;
            CHECK(request.method == "PATCH");
            CHECK(query.queryItemValue("updatePersonFields", QUrl::FullyDecoded) == "names");
            const auto changes = QJsonDocument::fromJson(request.body).object();
            CHECK(changes["metadata"] == entry["metadata"]);
            CHECK(!changes.contains("organizations"));
            const auto name = changes["names"].toArray().first().toObject();
            CHECK(name["middleName"] == "Keep" && !name.contains("displayName"));
            entry = contact("people/c12", "rev2", name["givenName"].toString());
            return reply(200, entry);
        }
        CHECK(request.method == "POST" && path == "/v1/people:createContact");
        ++posts;
        const auto changes = QJsonDocument::fromJson(request.body).object();
        if (!suppressCreate) {
            created = contact("people/new1", "rev3", "New person");
            created["clientData"] = changes.value("clientData");
        }
        return loseCreate ? HttpReply{} : reply(200, created);
    };

    auto provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    QString account;
    QList<Collection> books;
    CHECK(provider->collections(account, books).status == Status::ok && account == "google:account-1");
    CHECK(books.size() == 1 && !books[0].deletable);
    Snapshot snapshot;
    CHECK(provider->snapshot(books[0], snapshot).status == Status::ok && snapshot.complete);
    CHECK(snapshot.records.size() == 1 && snapshot.records[0].record.fields.at("firstName") == "Dan");
    WriteRequest update{WriteRequest::Operation::update, snapshot.records[0].record, "people/c12", "rev1", {}};
    update.record.fields["firstName"] = "Changed";
    RemoteRecord stored;
    CHECK(provider->write(books[0], update, stored).status == Status::ok && stored.revision == "rev2");
    CHECK(provider->write(books[0], update, stored).status == Status::conflict && updates == 1);
    WriteRequest create{WriteRequest::Operation::create, update.record, {}, {}, "test-create-1"};
    create.record.fields["firstName"] = "New person";
    CHECK(provider->write(books[0], create, stored).status == Status::retryLater && posts == 1);
    const auto savedContact = created;
    created["names"] = QJsonArray{QJsonObject{{"givenName", "Edited before retry"}}};
    provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    CHECK(provider->write(books[0], create, stored).status == Status::conflict && stored.id.isEmpty() && posts == 1);
    created = savedContact;
    provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    CHECK(provider->write(books[0], create, stored).status == Status::ok && stored.id == "people/new1" && posts == 1);
    suppressCreate = true;
    create.createKey = "different-unconfirmed-create";
    CHECK(provider->write(books[0], create, stored).status == Status::retryLater && posts == 2);
    // It isn't posted again, and other contacts can carry on.
    provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    CHECK(provider->write(books[0], create, stored).status == Status::unconfirmed && posts == 2);
    brokenPage = true;
    CHECK(provider->snapshot(books[0], snapshot).status != Status::ok && !snapshot.complete);
}

void preserveAddresses()
{
    auto entry = contact("people/address-test", "rev1", "With address");
    const QJsonObject second{{"formattedValue", "Custom street directions"}, {"countryCode", "CA"}, {"type", "work"}};
    entry["addresses"] = QJsonArray{QJsonObject{{"streetAddress", "Old street"}, {"poBox", "Keep"}}, second};
    WriteRequest edit{WriteRequest::Operation::update, google::contactRecord(entry).record, "people/address-test", "rev1", {}};
    edit.record.fields["street"] = "New street";
    QJsonObject patch;
    CHECK(google::contactChanges(entry, edit, patch).status == Status::ok);
    const auto addresses = patch["addresses"].toArray();
    CHECK(addresses.size() == 2 && addresses[1].toObject() == second);
    CHECK(addresses[0].toObject()["streetAddress"] == "New street" && addresses[0].toObject()["poBox"] == "Keep");
    edit.record.fields["street2"] = "Do not overwrite";
    CHECK(google::contactChanges(entry, edit, patch).status == Status::unsupported);
}

// Google fills in the whole name beside its parts.
void names()
{
    QJsonObject parts{{"givenName", "Dan"}, {"familyName", "Old"}, {"middleName", "Lee"}, {"honorificPrefix", "Dr."},
        {"honorificSuffix", "Jr."}, {"phoneticGivenName", "Dann"}, {"phoneticFamilyName", "Oald"}, {"phoneticFullName", "Dann Oald"}};
    const auto person = [](QJsonObject name, const QString& whole) {
        name["displayName"] = name["displayNameLastFirst"] = name["unstructuredName"] = whole;
        auto result = contact("people/name", "rev1", {});
        result["names"] = QJsonArray{name};
        return result;
    };
    auto entry = person(parts, "Dr. Dan Lee Old Jr.");
    int updates = 0;
    const auto provider = makeGoogleProvider("fake-token", PimKind::contacts, [&](const HttpRequest& request) -> HttpReply {
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub", "names"}});
        if (request.method == "PATCH") {
            ++updates;
            const auto name = QJsonDocument::fromJson(request.body).object()["names"].toArray().first().toObject();
            parts["givenName"] = "Dana";
            parts["familyName"] = "New";
            CHECK(name == parts);
            entry = person(name, "Dr. Dana Lee New Jr.");
        }
        return reply(200, entry);
    });
    WriteRequest edit{WriteRequest::Operation::update, google::contactRecord(entry).record, "people/name", "rev1", {}};
    edit.record.fields["firstName"] = "Dana";
    edit.record.fields["lastName"] = "New";
    QString account;
    QList<Collection> books;
    RemoteRecord stored;
    CHECK(provider->collections(account, books).status == Status::ok);
    CHECK(provider->write(books[0], edit, stored).status == Status::ok && updates == 1);
    CHECK(stored.record.fields.at("firstName") == "Dana" && stored.record.fields.at("lastName") == "New");

    // A name that Google has only as a whole.
    QJsonObject patch;
    entry = person({}, "Dan Old");
    edit.record = google::contactRecord(entry).record;
    CHECK(edit.record.fields.at("firstName") == "Dan Old");
    edit.record.fields["firstName"] = "Dana Old";
    CHECK(google::contactChanges(entry, edit, patch).status == Status::ok);
    CHECK((patch["names"].toArray() == QJsonArray{QJsonObject{{"givenName", "Dana Old"}}}));
    // Here the handheld's first name also holds the parts it can't tell apart.
    entry = person({{"middleName", "Lee"}, {"honorificPrefix", "Dr."}}, "Dr. Lee");
    edit.record = google::contactRecord(entry).record;
    edit.record.fields["firstName"] = "Dr. Leigh";
    CHECK(google::contactChanges(entry, edit, patch).status == Status::unsupported);
}

// A People API stand-in that keeps one contact and applies the fields named in each update.
void contactSlots()
{
    QJsonObject person;
    int revision = 0;
    const auto touch = [&] {
        person["resourceName"] = "people/slots";
        person["metadata"] = QJsonObject{{"sources", QJsonArray{QJsonObject{
            {"type", "CONTACT"}, {"id", "slots"}, {"etag", "rev" + QString::number(++revision)}}}}};
    };
    const auto send = [&](const HttpRequest& request) -> HttpReply {
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub", "slots"}});
        const auto path = request.url.path();
        if (path.endsWith("/connections"))
            return reply(200, {{"connections", person.isEmpty() ? QJsonArray{} : QJsonArray{person}}});
        if (request.method == "GET") return reply(200, person);
        const auto data = QJsonDocument::fromJson(request.body).object();
        if (request.method == "POST") {
            person = data;
        } else {
            const auto fields = QUrlQuery(request.url).queryItemValue("updatePersonFields", QUrl::FullyDecoded);
            for (const auto& field : fields.split(',')) person[field] = data.value(field);
        }
        touch();
        return reply(200, person);
    };
    const auto provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    const auto change = [&](const QStringList& lists, const QString& key, const QString& old, const QString& next) {
        int found = 0;
        for (const auto& list : lists) {
            auto items = person.value(list).toArray();
            for (qsizetype i = items.size() - 1; i >= 0; --i) {
                auto item = items[i].toObject();
                if (item.value(key) != old) continue;
                ++found;
                item[key] = next;
                if (next.isEmpty()) items.removeAt(i);
                else items.replace(i, item);
            }
            person[list] = items;
        }
        CHECK(found == 1);
        touch();
    };
    const auto append = [&](const QString& list, const QJsonObject& item) {
        auto items = person.value(list).toArray();
        items.append(item);
        person[list] = items;
        touch();
    };
    testContactSlots({provider.get(),
        [&] {
            QStringList result;
            for (const auto& item : person.value("phoneNumbers").toArray()) {
                const auto type = item.toObject().value("type").toString();
                result << (type == "mobile" ? QStringLiteral("cell") : type) + ' ' + item.toObject().value("value").toString();
            }
            for (const auto& item : person.value("emailAddresses").toArray())
                result << "email " + item.toObject().value("value").toString();
            return result;
        },
        [&] {
            QStringList result;
            for (const auto& item : person.value("addresses").toArray())
                result << item.toObject().value("streetAddress").toString();
            return result;
        },
        [&](const QString& note) {
            person["biographies"] = QJsonArray{QJsonObject{{"value", note}, {"contentType", "TEXT_PLAIN"}}};
            touch();
        },
        [&](const QString& old, const QString& next) { change({"phoneNumbers", "emailAddresses"}, "value", old, next); },
        [&](const QString& type, const QString& value) { append("phoneNumbers", {{"type", type}, {"value", value}}); },
        [&](const QString& old, const QString& next) { change({"addresses"}, "streetAddress", old, next); },
        [&](const QString& street) { append("addresses", {{"type", "work"}, {"streetAddress", street}}); }});
}

void refusedCreate()
{
    QJsonArray people;
    int status = 429;
    int posts = 0;
    int lists = 0;
    const auto stamped = [](const QString& id, QJsonObject person) {
        person["resourceName"] = id;
        person["metadata"] = contact(id, "rev1", {}).value("metadata");
        return person;
    };
    const auto send = [&](const HttpRequest& request) -> HttpReply {
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub", "quota"}});
        if (request.method == "GET") {
            ++lists;
            return reply(200, {{"connections", people}});
        }
        ++posts;
        if (status != 200) return reply(status, {{"error", QJsonObject{{"code", status}, {"status", status == 429 ? "RESOURCE_EXHAUSTED" : ""}}}});
        const auto created = stamped("people/quota" + QString::number(posts), QJsonDocument::fromJson(request.body).object());
        people.append(created);
        return reply(200, created);
    };
    auto provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    QString account;
    QList<Collection> books;
    CHECK(provider->collections(account, books).status == Status::ok);
    WriteRequest create{WriteRequest::Operation::create, {}, {}, {}, "quota-create"};
    create.record.kind = PimKind::contacts;
    create.record.fields["firstName"] = "Quota";
    RemoteRecord stored;
    const auto refused = provider->write(books[0], create, stored);
    CHECK(refused.status == Status::unavailable && !refused.message.contains("unconfirmed") && posts == 1);
    status = 200;
    provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    CHECK(provider->write(books[0], create, stored).status == Status::ok && posts == 2 && people.size() == 1);
    // The receipt and marker return the same contact.
    CHECK(provider->write(books[0], create, stored).status == Status::ok && posts == 2);

    // A refused contact leaves no receipt behind, so it can be sent once it's fixed.
    create.createKey = "quota-refused";
    for (const int code : {400, 403, 412}) {
        status = code;
        CHECK(provider->write(books[0], create, stored).status == Status::rejected);
    }
    CHECK(posts == 5);
    // A fault on their side might have kept it.
    status = 500;
    CHECK(provider->write(books[0], create, stored).status == Status::unconfirmed && posts == 6);
    status = 200;
    CHECK(provider->write(books[0], create, stored).status == Status::unconfirmed && posts == 6);
    posts = 2;

    // One list covers every new key in a run.
    provider = makeGoogleProvider("fake-token", PimKind::contacts, send);
    Snapshot snapshot;
    lists = 0;
    CHECK(provider->snapshot(books[0], snapshot).status == Status::ok && lists == 1);
    for (const auto* key : {"quota-a", "quota-b", "quota-c"}) {
        create.createKey = key;
        CHECK(provider->write(books[0], create, stored).status == Status::ok);
    }
    CHECK(posts == 5 && lists == 1);
    // A lost reply still needs a new list, in the same run too.
    status = 503;
    create.createKey = "quota-lost";
    CHECK(provider->write(books[0], create, stored).status == Status::retryLater && posts == 6);
    people.append(stamped("people/late", {{"names", QJsonArray{QJsonObject{{"givenName", "Quota"}}}},
        {"clientData", QJsonArray{QJsonObject{{"key", google::markerKey}, {"value", "quota-lost"}}}}}));
    status = 200;
    CHECK(provider->write(books[0], create, stored).status == Status::ok && stored.id == "people/late");
    CHECK(posts == 6 && lists == 2);
}

QJsonObject event(QString id, QString summary)
{
    return {{"id", id}, {"etag", "\"event-rev-1\""}, {"summary", summary},
            {"start", QJsonObject{{"dateTime", "2026-03-07T09:00:00-07:00"}, {"timeZone", "America/Edmonton"}}},
            {"end", QJsonObject{{"dateTime", "2026-03-07T09:45:00-07:00"}, {"timeZone", "America/Edmonton"}}}};
}

QByteArray header(const HttpRequest& request, const QByteArray& name)
{
    for (const auto& pair : request.headers) if (pair.first == name) return pair.second;
    return {};
}

void interruptedCalendar()
{
    int status = 401;
    auto attached = event("files", "Receipts");
    attached["attachments"] = QJsonArray{QJsonObject{{"title","Invoice"}}};
    auto send = [&](const HttpRequest& request) -> HttpReply {
        CHECK(request.method == "GET");
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub","one"}});
        if (request.url.path().endsWith("/calendarList"))
            return reply(200, {{"items", QJsonArray{QJsonObject{{"id","mine"},{"accessRole","owner"}}}}});
        if (!QUrlQuery(request.url).hasQueryItem("pageToken"))
            return reply(200, {{"items", QJsonArray{attached}}, {"nextPageToken", "second"}});
        if (status != 200) return reply(status, {});
        return reply(200, {{"items", QJsonArray{event("last","Last")}}});
    };
    for (auto expected : {Status::unauthorized, Status::unavailable, Status::ok}) {
        auto provider = makeGoogleProvider("fixture", PimKind::calendar, send);
        QString account;
        QList<Collection> collections;
        CHECK(provider->collections(account, collections).status == Status::ok && collections.size() == 1);
        Snapshot snapshot;
        CHECK(provider->snapshot(collections.first(), snapshot).status == expected);
        if (status == 200) {
            CHECK(snapshot.complete && snapshot.records.size() == 2);
            CHECK(!snapshot.records.first().supported && snapshot.records.first().problem.contains("attachments"));
            CHECK(snapshot.records.first().record.fields.at("summary") == "Receipts");
        } else CHECK(!snapshot.complete && snapshot.records.isEmpty());
        status = status == 401 ? 429 : 200;
    }
}

void repeats()
{
    auto native = event("repeat", "Initial");
    native["recurrence"] = QJsonArray{"RRULE:FREQ=WEEKLY;COUNT=6;BYDAY=SA"};
    WriteRequest edit{WriteRequest::Operation::update, google::eventRecord(native).record, "repeat", "\"event-rev-1\"", {}};
    // Windows Mobile sends the rule again in its own form.
    edit.record.fields["summary"] = "Edited";
    edit.record.fields["repeatWeekStart"] = "0";
    edit.record.fields.erase("repeatOccurrences");
    QJsonObject patch;
    CHECK(google::eventChanges(native, edit, {}, patch).status == Status::ok && patch.keys() == QStringList{"summary"});
    edit.record.fields["repeatOccurrences"] = "6";
    edit.record.fields.erase("repeatUntil");
    CHECK(google::eventChanges(native, edit, {}, patch).status == Status::ok);
    CHECK(patch["recurrence"].toArray().size() == 1 && !patch["recurrence"].toArray()[0].toString().contains("COUNT"));
}

void calendar()
{
    auto native = event("normal", "Initial");
    native["colorId"] = "3";
    native["recurrence"] = QJsonArray{"RRULE:FREQ=WEEKLY;COUNT=6;BYDAY=SA", "EXDATE;TZID=America/Edmonton:20260314T090000"};
    auto detachedMaster = event("detached", "Other series");
    detachedMaster["recurrence"] = QJsonArray{"RRULE:FREQ=WEEKLY;COUNT=4;BYDAY=SA"};
    QJsonObject detached{{"id", "exception"}, {"etag", "\"exception-rev\""}, {"recurringEventId", "detached"}, {"status", "cancelled"}};
    auto removeThis = event("single", "Delete only");
    QJsonObject created;
    int posts = 0;
    int patches = 0;
    auto send = [&](const HttpRequest& request) -> HttpReply {
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub", "account-1"}});
        CHECK(request.url.host() == "www.googleapis.com");
        const auto path = request.url.path();
        if (path.endsWith("/calendarList"))
            return reply(200, {{"items", QJsonArray{QJsonObject{{"id", "owner@example.test"}, {"summary", "Disposable"},
                                                              {"timeZone", "America/Edmonton"}, {"accessRole", "owner"}}}}});
        auto events = QJsonArray{native, detachedMaster, detached};
        if (!created.isEmpty()) events.append(created);
        if (!removeThis.isEmpty()) events.append(removeThis);
        if (request.method == "GET" && path.endsWith("/events")) return reply(200, {{"items", events}});
        if (request.method == "GET" && path.endsWith("/normal")) return reply(200, native);
        if (request.method == "GET" && path.endsWith("/single")) return removeThis.isEmpty() ? reply(404, {}) : reply(200, removeThis);
        if (request.method == "GET") return created.isEmpty() ? reply(404, {}) : reply(200, created);
        CHECK(QUrlQuery(request.url).queryItemValue("sendUpdates") == "none");
        if (request.method == "DELETE") {
            CHECK(path.endsWith("/single") && header(request, "If-Match") == "\"event-rev-1\"");
            removeThis = {};
            return reply(204, {});
        }
        const auto data = QJsonDocument::fromJson(request.body).object();
        if (request.method == "PATCH") {
            ++patches;
            CHECK(header(request, "If-Match") == "\"event-rev-1\"");
            CHECK(data.keys() == QStringList{"summary"});
            native["summary"] = data["summary"];
            native["etag"] = "\"event-rev-2\"";
            return reply(200, native);
        }
        CHECK(request.method == "POST" && data["id"].toString().size() == 64);
        ++posts;
        created = data;
        created["etag"] = "\"created\"";
        return {};
    };

    auto provider = makeGoogleProvider("fake-token", PimKind::calendar, send);
    QString account;
    QList<Collection> calendars;
    CHECK(provider->collections(account, calendars).status == Status::ok && calendars.size() == 1);
    Snapshot snapshot;
    CHECK(provider->snapshot(calendars[0], snapshot).status == Status::ok && snapshot.complete && snapshot.records.size() == 4);
    CHECK(snapshot.records[0].id == "normal" && snapshot.records[0].supported);
    CHECK(!snapshot.records[1].supported && !snapshot.records[2].supported);
    CHECK(snapshot.records[0].record.fields.at("exceptions") == "2026-03-14");
    WriteRequest patch{WriteRequest::Operation::update, snapshot.records[0].record, "normal", "\"event-rev-1\"", {}};
    patch.record.fields["summary"] = "Edited";
    RemoteRecord stored;
    CHECK(provider->write(calendars[0], patch, stored).status == Status::ok && patches == 1);
    CHECK(provider->write(calendars[0], patch, stored).status == Status::conflict && patches == 1);
    auto create = patch;
    create.operation = WriteRequest::Operation::create;
    create.createKey = "calendar-stable-key";
    create.id.clear();
    create.expectedRevision.clear();
    CHECK(provider->write(calendars[0], create, stored).status == Status::retryLater && posts == 1);
    const auto savedEvent = created;
    created["summary"] = "Edited before retry";
    provider = makeGoogleProvider("fake-token", PimKind::calendar, send);
    CHECK(provider->write(calendars[0], create, stored).status == Status::conflict && stored.id.isEmpty() && posts == 1);
    created = savedEvent;
    provider = makeGoogleProvider("fake-token", PimKind::calendar, send);
    CHECK(provider->write(calendars[0], create, stored).status == Status::ok && posts == 1);
    WriteRequest remove{WriteRequest::Operation::remove, snapshot.records[3].record, "single", "\"event-rev-1\"", {}};
    CHECK(provider->write(calendars[0], remove, stored).status == Status::ok && stored.id == "single");
    CHECK(provider->write(calendars[0], remove, stored).status == Status::ok && stored.id == "single");
}

// Google with one account that keeps contacts or events, and can lose replies and break reads.
struct FakeGoogle {
    enum class Fault { none, refuse, lose };  // refuse stores nothing, lose stores the record

    explicit FakeGoogle(PimKind kind)
        : provider(makeGoogleProvider("fake-token", kind, [this](const HttpRequest& request) { return answer(request); })) {}

    HttpReply answer(const HttpRequest& request)
    {
        CHECK(request.finish == (request.method != "GET"));
        const auto path = request.url.path();
        if (request.url.host() == "openidconnect.googleapis.com") return reply(200, {{"sub", "fake"}});
        if (path.endsWith("/calendarList"))
            return reply(200, {{"items", QJsonArray{QJsonObject{{"id", "main"}, {"timeZone", "America/Edmonton"}, {"accessRole", "owner"}}}}});
        const bool list = path.endsWith("/connections") || path.endsWith("/events");
        if (request.method == "GET" && list) {
            if (++lists == brokenList) return {200, "not JSON", false};
            QJsonArray rows;
            if (!hidden || lists > 1) for (const auto& row : std::as_const(records)) rows.append(row);
            return reply(200, {{path.endsWith("/events") ? "items" : "connections", rows}});
        }
        const auto id = path.section('/', -1);
        if (request.method == "GET") {
            if (std::exchange(brokenRead, false)) return {200, "not JSON", false};
            if (goneStatus && records.value(id).value("status") == "cancelled") return reply(goneStatus, {});
            return records.contains(id) ? reply(200, records[id]) : reply(404, {});
        }
        CHECK(request.method == "POST");
        ++posts;
        auto row = QJsonDocument::fromJson(request.body).object();
        if (fault == Fault::refuse) return reply(500, {});
        if (path.endsWith("/events")) {
            if (records.contains(row["id"].toString())) return reply(409, {});
            row["etag"] = "\"rev1\"";
            records[row["id"].toString()] = row;
        } else {
            const auto name = "people/made" + QString::number(posts);
            row["resourceName"] = name;
            row["metadata"] = ::contact(name, "rev1", {}).value("metadata");
            records[name] = row;
        }
        return fault == Fault::lose ? HttpReply{} : reply(200, row);
    }

    QMap<QString, QJsonObject> records;
    Fault fault{Fault::none};
    int posts{};
    int lists{};
    int brokenList{};    // The list in this run that can't be read.
    bool brokenRead{};
    bool hidden{};       // The first list in a run is out of date.
    int goneStatus{};    // What a read of a deleted event returns, or zero for the cancelled event.
    std::unique_ptr<Provider> provider;
};

struct GoogleSync : SlotSync {
    explicit GoogleSync(FakeGoogle& google) : SlotSync(*google.provider), google(google) {}

    void add(const std::map<std::string, std::string>& fields)
    {
        frondSync::PimRecord record;
        record.kind = source.collection.kind;
        record.fields = fields;
        std::string error;
        CHECK(local.SavePimRecord(record, error));
    }
    Outcome apply(Status expected = Status::ok, const Choices& choices = {})
    {
        const auto shown = preview();
        Outcome outcome;
        CHECK(applySync(profile, source, provider, false, shown.ticket, outcome, choices).status == expected);
        return outcome;
    }
    void choose(Choice choice)
    {
        const auto shown = preview();
        for (const auto& item : shown.conflicts + shown.items)
            for (const auto& option : item.options)
                if (option.choice == choice) return void(apply(Status::ok, {{item.key, choice}}));
        CHECK(!"The choice wasn't offered");
    }
    bool settled()
    {
        const auto shown = preview();
        return !shown.hasChanges() && shown.conflicts.isEmpty() && !shown.skipped;
    }

    FakeGoogle& google;
};

// An uncertain contact is never posted again by itself. After a discard, the user can.
void discardedContact()
{
    for (const auto choice : {Choice::retry, Choice::keepBoth}) {
        FakeGoogle google(PimKind::contacts);
        GoogleSync sync(google);
        sync.add({{"firstName", "Maybe"}});
        google.fault = FakeGoogle::Fault::refuse;
        CHECK(sync.apply().skipped.size() == 1 && google.posts == 1);
        google.fault = FakeGoogle::Fault::none;
        CHECK(sync.apply().skipped.size() == 1 && google.posts == 1);
        sync.edit({{"note", "Edited"}});
        CHECK(sync.apply().skipped.size() == 1 && google.posts == 1);
        sync.choose(Choice::discard);
        CHECK(google.posts == 1);
        if (choice == Choice::keepBoth) google.records["people/other"] = contact("people/other", "rev1", "Maybe");
        sync.choose(choice);
        CHECK(google.posts == 2 && sync.settled());
        const auto notes = google.records["people/made2"].value("biographies").toArray();
        CHECK(notes.first().toObject().value("value") == "Edited");
        CHECK(google.records.size() == (choice == Choice::keepBoth ? 2 : 1));
    }
}

// The event was created without a reply and then deleted in Google.
void cancelledEvent()
{
    for (const int goneStatus : {0, 410}) {
        for (const bool bare : {false, true}) {
            FakeGoogle google(PimKind::calendar);
            google.goneStatus = goneStatus;
            GoogleSync sync(google);
            sync.add({{"summary", "Lunch"}, {"date", "2026-03-02"}, {"startTime", "12:00"}, {"endTime", "13:00"}});
            google.fault = FakeGoogle::Fault::lose;
            sync.apply(Status::retryLater);
            google.fault = FakeGoogle::Fault::none;
            CHECK(google.records.size() == 1);
            auto& event = google.records.first();
            // Google only promises the ID of a deleted event.
            if (bare) event = {{"id", event["id"]}};
            event["status"] = "cancelled";
            const auto outcome = sync.apply();
            CHECK(outcome.skipped.size() == 1 && outcome.skipped[0].contains("deleted in Google") && google.posts == 1);
            sync.choose(Choice::discard);
            CHECK(!sync.preview().hasChanges());
            sync.choose(Choice::retry);
            CHECK(google.posts == 2 && google.records.size() == 2 && sync.settled());
        }
    }
}

// A record that arrived without a reply isn't sent twice when Google can't be read before the retry.
void failedRetryRead()
{
    for (const auto kind : {PimKind::contacts, PimKind::calendar}) {
        FakeGoogle google(kind);
        GoogleSync sync(google);
        if (kind == PimKind::contacts) sync.add({{"firstName", "Once"}});
        else sync.add({{"summary", "Once"}, {"date", "2026-03-02"}, {"startTime", "12:00"}, {"endTime", "13:00"}});
        google.fault = FakeGoogle::Fault::lose;
        sync.apply(Status::retryLater);
        google.fault = FakeGoogle::Fault::none;
        // The lists don't have it yet, so only the read before the write can find it.
        google.hidden = true;
        google.lists = 0;
        const auto shown = sync.preview();
        CHECK(shown.toDesktop == 1);
        google.lists = 0;
        google.brokenList = kind == PimKind::contacts ? 2 : 0;
        google.brokenRead = kind == PimKind::calendar;
        Outcome outcome;
        CHECK(applySync(sync.profile, sync.source, *google.provider, false, shown.ticket, outcome).status == Status::ok);
        CHECK(outcome.skipped.size() == 1 && google.posts == 1);
        google.brokenList = 0;
        google.lists = 0;
        const auto again = sync.preview();
        CHECK(again.toDesktop == 1 && again.items[0].options.size() == 1);
        google.lists = 0;
        outcome = {};
        CHECK(applySync(sync.profile, sync.source, *google.provider, false, again.ticket, outcome).status == Status::ok);
        CHECK(outcome.completed == 1 && google.posts == 1 && google.records.size() == 1);
        google.hidden = false;
        CHECK(sync.settled());
    }
}

void fallBackOverlap()
{
    for (const auto offset : {"-06:00", "-07:00"}) {
        auto test = event("fall-back", "Repeated local hour");
        test["start"] = QJsonObject{{"dateTime", QStringLiteral("2025-11-02T01:15:00") + offset},
                                    {"timeZone", "America/Edmonton"}};
        test["end"] = QJsonObject{{"dateTime", QStringLiteral("2025-11-02T01:30:00") + offset},
                                  {"timeZone", "America/Edmonton"}};
        CHECK(!google::eventRecord(test).supported);
    }
}

void oauth(bool microsoft)
{
    const auto scopes = microsoft ? QStringList{"User.Read", "Contacts.Read"} : google::scopes(PimKind::contacts);
    int lifetime = 3600;
    QString expectedChallenge;
    QString returnedRedirect;
    const auto send = [&](const HttpRequest& request) {
        CHECK(request.url == QUrl(microsoft ? "https://login.microsoftonline.com/common/oauth2/v2.0/token" : "https://oauth2.googleapis.com/token"));
        CHECK(request.method == "POST");
        const QUrlQuery body(QString::fromLatin1(request.body));
        CHECK(body.queryItemValue("code") == "fake-google-code");
        CHECK(microsoft ? !body.hasQueryItem("client_secret") : body.queryItemValue("client_secret") == "test-secret");
        CHECK(body.queryItemValue("redirect_uri", QUrl::FullyDecoded) == returnedRedirect);
        const auto verifier = body.queryItemValue("code_verifier").toLatin1();
        CHECK(verifier.size() >= 43);
        CHECK(QString::fromLatin1(QCryptographicHash::hash(verifier, QCryptographicHash::Sha256).toBase64(
            QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)) == expectedChallenge);
        return reply(200, {{"access_token", "ephemeral-test-token"}, {"token_type", "Bearer"},
                           {"expires_in", lifetime}, {"scope", scopes.join(' ')}});
    };
    enum { allowed, refused, gone } answer = allowed;
    QByteArray page;
    bool closed = false;
    const auto browser = [&](const QUrl& url) {
        CHECK(url.host() == (microsoft ? "login.microsoftonline.com" : "accounts.google.com"));
        const QUrlQuery query(url);
        CHECK(query.queryItemValue("code_challenge_method") == "S256");
        CHECK(query.queryItemValue("scope", QUrl::FullyDecoded) == scopes.join(' '));
        returnedRedirect = query.queryItemValue("redirect_uri", QUrl::FullyDecoded);
        expectedChallenge = query.queryItemValue("code_challenge");
        const auto state = query.queryItemValue("state");
        const QUrl redirect(returnedRedirect);
        CHECK(redirect.host() == (microsoft ? "localhost" : "127.0.0.1") && redirect.port() > 0);
        const auto callback = [&, redirect, state](const QString& suppliedState) {
            auto* socket = new QTcpSocket(QCoreApplication::instance());
            QObject::connect(socket, &QTcpSocket::connected, socket, [&, socket, redirect, suppliedState] {
                socket->write("GET /oauth2callback?state=" + suppliedState.toLatin1() +
                    (answer == allowed ? "&code=fake-google-code" : "&error=access_denied") + " HTTP/1.1\r\n"
                    "Host: " + redirect.authority().toLatin1() + "\r\n\r\n");
                if (answer != gone) return;
                socket->flush();
                socket->abort();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, [&, socket, last = suppliedState == state] {
                if (last) {
                    if (answer != gone) page = socket->readAll();
                    closed = true;
                }
                socket->deleteLater();
            });
            socket->connectToHost(redirect.host(), static_cast<quint16>(redirect.port()));
        };
        callback("wrong-state");
        QTimer::singleShot(40, QCoreApplication::instance(), [callback, state] { callback(state); });
        return true;
    };
    const google::OAuthClient client{"test-id.apps.googleusercontent.com", "test-secret", microsoft};
    google::Session session;
    for (const auto& [how, seconds] : {std::pair{allowed, 3600}, {refused, 3600}, {gone, 3600}, {allowed, 1}}) {
        lifetime = seconds;
        const bool valid = how == allowed && lifetime > 1;
        answer = how;
        page.clear();
        closed = false;
        CHECK(google::authorize(client, PimKind::contacts, browser, session, send, 30000).status ==
              (valid ? Status::ok : Status::unauthorized));
        CHECK(session.token == (valid ? "ephemeral-test-token" : ""));
        // The whole page is on its way by now, though nothing here has run the browser since.
        QElapsedTimer waited;
        waited.start();
        while (!closed && waited.elapsed() < 30000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        CHECK(closed);
        if (how != gone) CHECK(page.startsWith("HTTP/1.1 200 OK\r\n") && page.endsWith("\r\n\r\nReturn to Frondly to finish sign-in."));
    }
    CHECK(google::authorize(client, PimKind::contacts, [](const QUrl&) { return true; }, session, send, 20)
        .status == Status::unauthorized && session.token.isEmpty());
}

}  // namespace

int main(int argc, char** argv)
{
    QTemporaryDir receiptDirectory;
    CHECK(receiptDirectory.isValid());
    qputenv("XDG_DATA_HOME", receiptDirectory.path().toUtf8());
    qputenv("TZ", "America/Edmonton");
    QCoreApplication application(argc, argv);
    application.setOrganizationName("frondly-tests");
    application.setApplicationName("google-pim");
    contacts();
    names();
    preserveAddresses();
    contactSlots();
    refusedCreate();
    interruptedCalendar();
    repeats();
    calendar();
    discardedContact();
    cancelledEvent();
    failedRetryRead();
    fallBackOverlap();
    oauth(false);
    oauth(true);
}
