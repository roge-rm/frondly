#include <algorithm>
#include <QCoreApplication>
#include <QMap>
#include <QStringList>

#include <cstdio>
#include <cstdlib>

#include "ContactSlots.h"
#include "DavServer.h"
#include "pim/dav/DavProvider.h"

using namespace frondly::pim;
using frondSync::PimKind;

namespace {

// tests/radicale.py supplies the temporary server and checks both writes.
void radicale(quint16 port) {
    const QUrl home(QString("http://127.0.0.1:%1/lab/").arg(port));
    for (const bool contact : {true, false}) {
        const auto url = home.resolved(QUrl(contact ? "people/" : "notes/"));
        auto provider = makeDavProvider(url, "lab", "example");
        QString account;
        QList<Collection> books;
        CHECK(provider->collections(account, books).status == Status::ok);
        const auto kind = contact ? PimKind::contacts : PimKind::memos;
        const auto book = std::find_if(books.begin(), books.end(), [kind](const auto& b) { return b.kind == kind; });
        CHECK(book != books.end() && book->writable);
        Snapshot snapshot;
        CHECK(provider->snapshot(*book, snapshot).status == Status::ok && snapshot.complete);
        CHECK(snapshot.records.size() == 1 && snapshot.records.first().supported);
        auto record = snapshot.records.first();
        auto& field = record.record.fields[contact ? "note" : "text"];
        CHECK(field == "From desktop");
        field = "From Frondly";
        WriteRequest change{WriteRequest::Operation::update, record.record, record.id, record.revision, {}};
        RemoteRecord saved;
        CHECK(provider->write(*book, change, saved).status == Status::ok);
        CHECK(provider->write(*book, change, saved).status == Status::conflict);
        CHECK(provider->snapshot(*book, snapshot).status == Status::ok && snapshot.complete);
        CHECK(snapshot.records.size() == 1 && snapshot.records.first().record.fields.at(contact ? "note" : "text") == field);
    }
    // Keep a linked profile and a pending local edit across the server changes.
    auto provider = makeDavProvider(home.resolved(QUrl("people/")), "lab", "example");
    SlotSync sync(*provider);
    sync.run(1, 0);
    sync.edit({{"note", "Pending"}});
    const auto ticket = sync.preview(true).ticket;
    auto step = [](const char* name) {
        std::puts(name);
        std::fflush(stdout);
        CHECK(std::getchar() == '\n');
    };
    for (const auto phase : {"offline", "denied", "missing"}) {
        step(phase);
        Snapshot snapshot;
        const auto status = provider->snapshot(sync.source.collection, snapshot).status;
        CHECK(status != Status::ok && !snapshot.complete);
        if (QByteArray(phase) == "denied") CHECK(status == Status::unauthorized);
        Preview preview;
        CHECK(previewSync(sync.profile, sync.source, *provider, true, preview).status != Status::ok);
        CHECK(!preview.deletions);
        Outcome outcome;
        CHECK(applySync(sync.profile, sync.source, *provider, true, ticket, outcome).status != Status::ok);
        CHECK(!outcome.completed && sync.only().fields.at("note") == "Pending");
    }
    step("restored");
    sync.run(0, 1);
    sync.run(0, 0);
    CHECK(sync.only().fields.at("note") == "Pending");
}

void provider() {
    Server server;
    server.put("/book/one.vcf", card("one", "One"));
    const auto dav = makeDavProvider(server.url(), {}, {});
    QString account;
    QList<Collection> books;
    CHECK(dav->collections(account, books).status == Status::ok && books.size() == 1);
    Snapshot snapshot;
    CHECK(dav->snapshot(books[0], snapshot).status == Status::ok && snapshot.records.size() == 1);
    const auto one = snapshot.records[0];

    WriteRequest update{WriteRequest::Operation::update, one.record, one.id, one.revision, {}};
    update.record.fields["note"] = "First";
    RemoteRecord stored;
    CHECK(dav->write(books[0], update, stored).status == Status::ok && stored.revision == "\"2\"");
    CHECK(server.writes == QStringList{"PUT \"1\""});
    // The stale revision is caught before the PUT.
    CHECK(dav->write(books[0], update, stored).status == Status::conflict && server.writes.size() == 1);
    // The desktop changes between the check and the PUT.
    update.expectedRevision = "\"2\"";
    server.refuse = 412;
    update.record.fields["note"] = "Second";
    CHECK(dav->write(books[0], update, stored).status == Status::conflict);

    const QMap<int, Status> sorted{{400, Status::rejected}, {403, Status::rejected}, {409, Status::rejected},
        {413, Status::rejected}, {415, Status::rejected}, {422, Status::rejected}, {423, Status::rejected}, {302, Status::rejected},
        {401, Status::unauthorized}, {429, Status::unavailable}, {500, Status::unconfirmed}, {503, Status::retryLater}};
    WriteRequest create{WriteRequest::Operation::create, one.record, {}, {}, "11111111-2222-3333-4444-555555555555"};
    WriteRequest remove{WriteRequest::Operation::remove, one.record, one.id, "\"2\"", {}};
    for (auto it = sorted.cbegin(); it != sorted.cend(); ++it) {
        server.refuse = it.key();
        for (const auto& request : {create, update, remove})
            if (const auto error = dav->write(books[0], request, stored); error.status != it.value()) {
                std::fprintf(stderr, "HTTP %d gave status %d\n", it.key(), int(error.status));
                std::exit(1);
            }
    }
    CHECK(server.stored.size() == 1 && server.stored["/book/one.vcf"].etag == "\"2\"");
    server.refuse = 0;

    // A refused repeat only counts when the first attempt isn't stored either.
    server.down = true;
    CHECK(dav->write(books[0], create, stored).status == Status::retryLater);
    server.down = false;
    create.retry = true;
    server.refuse = 403;
    CHECK(dav->write(books[0], create, stored).status == Status::rejected);
    server.refuse = 0;
    server.vanish = true;
    CHECK(dav->write(books[0], create, stored).status == Status::retryLater && server.stored.size() == 2);
    server.vanish = server.down = false;
    server.refuse = 403;
    CHECK(dav->write(books[0], create, stored).status == Status::ok);
    CHECK(QStringList{stored.id} == dav->createdIds(books[0], create.createKey) && server.stored.size() == 2);
    server.refuse = 0;
    CHECK(dav->write(books[0], create, stored).status == Status::ok && server.stored.size() == 2);
    // Qt repeats a request on a new connection, and the second one gets a 412.
    server.drop = true;
    update.expectedRevision = "\"2\"";
    CHECK(dav->write(books[0], update, stored).status == Status::ok && server.stored["/book/one.vcf"].etag == stored.revision);
    create.createKey = "99999999-2222-3333-4444-555555555555";
    create.retry = false;
    CHECK(dav->write(books[0], create, stored).status == Status::ok && server.stored.size() == 3);
    server.drop = false;
    server.put(stored.id.mid(stored.id.indexOf("/book/")).toLatin1(), card(create.createKey.toLatin1(), "Somebody else"));
    CHECK(dav->write(books[0], create, stored).status == Status::conflict && server.stored.size() == 3);

    // Nothing is sent without a connection.
    QUrl closed;
    {
        Server gone;
        closed = gone.url();
    }
    const auto nobody = makeDavProvider(closed, {}, {});
    const Collection book{"contacts|" + closed.toString(), "Closed", PimKind::contacts};
    CHECK(nobody->write(book, create, stored).status == Status::unavailable);
}

// Discovery follows a redirect on the same server. A resource that moved is never read or written.
void redirected() {
    Server server;
    server.put("/book/one.vcf", card("one", "One"));
    QUrl old = server.url();
    old.setPath("/old/");
    server.redirects["/old/"] = "/book/";
    const auto dav = makeDavProvider(old, {}, {});
    QString account;
    QList<Collection> books;
    CHECK(dav->collections(account, books).status == Status::ok && books.size() == 1);
    Snapshot snapshot;
    CHECK(dav->snapshot(books[0], snapshot).status == Status::ok && snapshot.records.size() == 1);
    const auto one = snapshot.records[0];
    server.redirects["/book/one.vcf"] = "/book/two.vcf";
    server.put("/book/two.vcf", card("two", "Two"));
    RemoteRecord stored;
    WriteRequest update{WriteRequest::Operation::update, one.record, one.id, one.revision, {}};
    update.record.fields["note"] = "Moved";
    CHECK(dav->write(books[0], update, stored).status != Status::ok && server.writes.isEmpty());
    Snapshot again;
    CHECK(makeDavProvider(old, {}, {})->snapshot(books[0], again).status != Status::ok);

    // Never to another server.
    Server other;
    server.redirects["/old/"] = other.url().toEncoded();
    CHECK(makeDavProvider(old, {}, {})->collections(account, books).status != Status::ok && !other.requests);
}

void compressed() {
    for (const auto packing : {Server::Gzip::suffix, Server::Gzip::weak, Server::Gzip::always}) {
        for (const bool calendar : {false, true}) {
            Server server;
            server.packing = packing;
            server.calendar = calendar;
            const QByteArray name = calendar ? "/book/one.ics" : "/book/one.vcf";
            server.put(name, calendar ? "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:VEVENT\r\nUID:one\r\n"
                "DTSTAMP:20260301T120000Z\r\nDTSTART:20260302T091500\r\nDTEND:20260302T100000\r\nSUMMARY:One\r\n"
                "END:VEVENT\r\nEND:VCALENDAR\r\n" : card("one", "One"));
            const auto dav = makeDavProvider(server.url(), {}, {});
            QString account;
            QList<Collection> found;
            CHECK(dav->collections(account, found).status == Status::ok && !found.isEmpty());
            CHECK(found[0].kind == (calendar ? PimKind::calendar : PimKind::contacts));
            Snapshot snapshot;
            const auto error = dav->snapshot(found[0], snapshot);
            if (error.status != Status::ok) std::fprintf(stderr, "Compressed: %s\n", qPrintable(error.message));
            CHECK(error.status == Status::ok && snapshot.records.size() == 1);
            const auto one = snapshot.records[0];
            const char* key = calendar ? "summary" : "firstName";
            if (!one.supported) std::fprintf(stderr, "Compressed: %s\n", qPrintable(one.problem));
            CHECK(one.supported && one.revision == "\"1\"" && one.record.fields.at(key) == "One");
            WriteRequest update{WriteRequest::Operation::update, one.record, one.id, one.revision, {}};
            update.record.fields[key] = "Two";
            RemoteRecord stored;
            CHECK(dav->write(found[0], update, stored).status == Status::ok && stored.record.fields.at(key) == "Two");
            CHECK(server.stored[name].body.contains("Two") && server.writes == QStringList{"PUT \"1\""});
            CHECK((server.packed > 0) == (packing == Server::Gzip::always));
        }
    }
}

struct Local {
    frondSync::PimRecord contact(const char* name, const std::map<std::string, std::string>& fields = {}) {
        frondSync::PimRecord record;
        record.kind = PimKind::contacts;
        record.fields = fields;
        record.fields["firstName"] = name;
        std::string error;
        CHECK(sync.local.SavePimRecord(record, error));
        return record;
    }
    Outcome apply(Status expected = Status::ok, const Choices& choices = {}) {
        Outcome outcome;
        const auto shown = sync.preview();
        const auto error = applySync(sync.profile, sync.source, sync.provider, false, shown.ticket, outcome, choices);
        if (error.status != expected) std::fprintf(stderr, "Status %d: %s\n", int(error.status), qPrintable(error.message));
        CHECK(error.status == expected);
        return outcome;
    }
    SlotSync& sync;
};

void engine() {
    Server server;
    const auto dav = makeDavProvider(server.url(), {}, {});
    SlotSync sync(*dav);
    Local local{sync};

    // A refused create is reported and holds nothing back.
    local.contact("Refused");
    server.refuse = 403;
    auto outcome = local.apply();
    CHECK(outcome.completed == 0 && outcome.skipped.size() == 1 && outcome.skipped[0].startsWith("Refused: "));
    server.refuse = 0;
    server.put("/book/other.vcf", card("other", "Other"));
    auto shown = sync.preview();
    CHECK(shown.toDesktop == 1 && shown.toFrondly == 1 && shown.items.size() == 2);
    CHECK(shown.items[0].options.isEmpty());
    CHECK(local.apply().completed == 2 && server.stored.size() == 2);

    // The reply to a create is lost and the contact is renamed on the desktop before the next sync.
    local.contact("Lost");
    server.vanish = true;
    Outcome lost;
    CHECK(applySync(sync.profile, sync.source, *dav, false, sync.preview().ticket, lost).status == Status::retryLater);
    server.vanish = server.down = false;
    CHECK(server.stored.size() == 3 && !lost.completed);
    for (auto it = server.stored.begin(); it != server.stored.end(); ++it)
        if (it->body.contains("Lost")) server.put(it.key(), QByteArray(it->body).replace("Lost", "Renamed"));
    shown = sync.preview();
    CHECK(!shown.hasChanges() && shown.conflicts.size() == 1);
    CHECK(local.apply(Status::ok, {{shown.conflicts[0].key, Choice::keepDesktop}}).completed == 1);
    CHECK(!sync.preview().hasChanges() && sync.preview().conflicts.isEmpty() && server.stored.size() == 3);
    CHECK(sync.local.PimRecords(PimKind::contacts).size() == 3);
}

// The desktop numbers the phones without the handheld's gaps, so the reply can't be matched slot by slot.
void lostUpdate() {
    Server server;
    const auto dav = makeDavProvider(server.url(), {}, {});
    SlotSync sync(*dav);
    Local local{sync};
    local.contact("Gaps", {{"phone1", "111"}, {"phone4", "444"}, {"phoneLabel1", "0"}, {"phoneLabel2", "1"},
                           {"phoneLabel4", "7"}, {"displayPhone", "3"}, {"custom1", "Palm only"}});
    CHECK(local.apply().completed == 1);
    sync.edit({{"phone4", "4444"}, {"title", "Edited"}, {"custom1", "Still Palm only"}});
    Outcome lost;
    const auto edited = sync.preview();
    server.vanish = true;
    CHECK(applySync(sync.profile, sync.source, *dav, false, edited.ticket, lost).status == Status::retryLater && !lost.completed);
    server.vanish = server.down = false;
    CHECK(server.stored.first().body.contains("4444"));
    const auto shown = sync.preview();
    CHECK(shown.conflicts.isEmpty() && shown.links == 1 && shown.toDesktop == 0);
    const auto writes = server.writes.size();
    local.apply();
    CHECK(server.writes.size() == writes && !sync.preview().hasChanges());
    CHECK(sync.only().fields.at("phone4") == "4444" && sync.only().fields.at("custom1") == "Still Palm only");
}

QByteArray calendarText(const QByteArray& items) {
    return "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\n" + items + "END:VCALENDAR\r\n";
}

QByteArray calendarItem(const QByteArray& type, const QByteArray& lines) {
    return "BEGIN:" + type + "\r\nUID:item\r\nDTSTAMP:20260301T120000Z\r\n" + lines + "END:" + type + "\r\n";
}

QByteArray response(QByteArray path, QByteArray properties) {
    return "<d:response><d:href>" + path + "</d:href><d:propstat><d:prop>" + properties +
           "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>";
}

QByteArray listing(QByteArray items) {
    return "<d:multistatus xmlns:d=\"DAV:\" xmlns:c=\"urn:ietf:params:xml:ns:caldav\" "
           "xmlns:a=\"urn:ietf:params:xml:ns:carddav\">" + items + "</d:multistatus>";
}

void discovery() {
    Server server;
    const QByteArray root = "/remote.php/dav/", principal = root + "principals/users/dan/";
    const auto home = root + "calendars/dan/";
    server.listings[root] = listing(response(root, "<d:current-user-principal><d:href>" + principal +
                                            "</d:href></d:current-user-principal>"));
    server.listings[principal] = listing(response(principal, "<c:calendar-home-set><d:href>" + home +
                                                 "</d:href></c:calendar-home-set>"));
    const QByteArray calendar = "<d:resourcetype><d:collection/><c:calendar/></d:resourcetype>"
                                "<c:supported-calendar-component-set><c:comp name=\"VEVENT\"/></c:supported-calendar-component-set>";
    server.listings[home] = listing(response(home + "personal/", calendar) +
        response(home + "shared/", calendar + "<d:current-user-privilege-set><d:privilege><d:read/>"
            "</d:privilege></d:current-user-privilege-set>"));
    auto nextcloud = makeDavProvider(server.url().resolved(QUrl(QString::fromLatin1(root))), {}, {});
    QString account;
    QList<Collection> books;
    CHECK(nextcloud->collections(account, books).status == Status::ok && books.size() == 2);
    CHECK(books[0].kind == PimKind::calendar && books[1].kind == PimKind::calendar && books[0].writable);
    CHECK(!books[1].writable && !books[1].deletable && books[0].id != books[1].id);

    const QByteArray notes = "/dan/journal/";
    const QByteArray journal = "<d:resourcetype><d:collection/><c:calendar/></d:resourcetype>"
        "<c:supported-calendar-component-set><c:comp name=\"VJOURNAL\"/></c:supported-calendar-component-set>";
    server.listings[notes] = listing(response(notes, journal) + response(notes + "one.ics", "<d:resourcetype/>"));
    server.put(notes + "one.ics", calendarText(calendarItem("VJOURNAL", "SUMMARY:First\r\nDESCRIPTION:First\r\n")));
    auto radicale = makeDavProvider(server.url().resolved(QUrl("/dan/journal/")), {}, {});
    CHECK(radicale->collections(account, books).status == Status::ok && books.size() == 1 && books[0].kind == PimKind::memos);
    Snapshot snapshot;
    CHECK(radicale->snapshot(books[0], snapshot).status == Status::ok && snapshot.records.size() == 1);
    auto memo = snapshot.records.first();
    CHECK(memo.supported && memo.record.fields.at("text") == "First");
    memo.record.fields["text"] = "Second";
    RemoteRecord saved;
    CHECK(radicale->write(books[0], {WriteRequest::Operation::update, memo.record, memo.id, memo.revision, {}}, saved).status == Status::ok);
    CHECK(saved.record.fields.at("text") == "Second" && server.writes.size() == 1);
}

void paged() {
    Server server;
    auto dav = makeDavProvider(server.url(), {}, {});
    QString account;
    QList<Collection> books;
    CHECK(dav->collections(account, books).status == Status::ok);
    server.put("/book/a.vcf", card("a", "A"));
    server.put("/book/b.vcf", card("b", "B"));
    server.listings["/book/"] = listing(response("/book/", "<d:resourcetype><d:collection/></d:resourcetype>") +
                                       response("/book/a.vcf", "<d:resourcetype/>"));
    server.listings["/book/?page=2"] = listing(response("/book/b.vcf", "<d:resourcetype/>"));
    server.links["/book/"] = "<?page=2>; rel=\"next\"";
    Snapshot result;
    CHECK(dav->snapshot(books.first(), result).status == Status::ok && result.complete && result.records.size() == 2);
    for (const auto link : {"<?page=2>; rel=next", "</other/?page=3>; rel=next", "broken"}) {
        server.links["/book/?page=2"] = link;
        CHECK(dav->snapshot(books.first(), result).status != Status::ok && !result.complete);
    }
    CHECK(server.writes.isEmpty());
}

// Events and tasks in one calendar. Each kind leaves the other alone.
void sharedCalendar() {
    Server server;
    server.calendar = true;
    const auto dav = makeDavProvider(server.url(), {}, {});
    SlotSync sync(*dav);
    CHECK(sync.source.collection.kind == PimKind::calendar);
    const QByteArray times = "DTSTART:20260302T091500\r\nDTEND:20260302T100000\r\n";
    server.put("/book/event.ics", calendarText(calendarItem("VEVENT", times + "SUMMARY:Event\r\n")));
    sync.run(1, 0);
    server.put("/book/task.ics", calendarText(calendarItem("VTODO", "SUMMARY:Task\r\n")));
    server.put("/book/journal.ics", calendarText(calendarItem("VJOURNAL", "SUMMARY:Note\r\n")));
    server.put("/book/series.ics", calendarText(
        calendarItem("VEVENT", "RECURRENCE-ID:20260309T091500\r\n" + times + "SUMMARY:Moved\r\n") +
        calendarItem("VEVENT", times + "RRULE:FREQ=WEEKLY;COUNT=4\r\nSUMMARY:Series\r\n")));
    auto shown = sync.preview(true);
    CHECK(!shown.hasChanges() && shown.conflicts.isEmpty() && shown.skipped == 1 && shown.items.size() == 1);
    CHECK(shown.items[0].name.startsWith("Series") && shown.items[0].reason.contains("changed occurrences"));

    // An event without a title isn't taken for one of the others.
    frondSync::PimRecord untitled;
    untitled.kind = PimKind::calendar;
    untitled.fields = {{"date", "2026-05-05"}, {"startTime", "09:00"}, {"endTime", "09:30"}};
    std::string error;
    CHECK(sync.local.SavePimRecord(untitled, error));
    shown = sync.preview();
    CHECK(shown.toDesktop == 1 && shown.conflicts.isEmpty());

    // A linked event that turns into a task isn't deleted.
    server.put("/book/event.ics", calendarText(calendarItem("VTODO", "SUMMARY:Event\r\n")));
    shown = sync.preview(true);
    CHECK(shown.deletions == 0 && shown.skipped == 2);
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) == "--radicale") {
        const auto port = QString::fromLocal8Bit(argv[2]).toUShort();
        CHECK(port);
        radicale(port);
        return 0;
    }
    CHECK(argc == 1);
    discovery();
    paged();
    provider();
    redirected();
    compressed();
    engine();
    lostUpdate();
    sharedCalendar();
    return 0;
}
