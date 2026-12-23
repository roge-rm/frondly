#include <QCoreApplication>
#include <QHostAddress>
#include <QMap>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>

#include <cstdio>
#include <cstdlib>

#include "ContactSlots.h"
#include "pim/dav/DavProvider.h"

using namespace frondly::pim;
using frondSync::PimKind;

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

namespace {

QByteArray gzip(const QByteArray& data) {
    quint32 crc = ~0u;
    for (const char byte : data) {
        crc ^= static_cast<unsigned char>(byte);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320u : 0u);
    }
    crc = ~crc;
    const auto number = [](quint32 value) {
        QByteArray bytes;
        for (int i = 0; i < 4; ++i) bytes += char(value >> (8 * i));
        return bytes;
    };
    // qCompress() puts a length and a zlib header before the data and a checksum after it.
    const auto packed = qCompress(data);
    return QByteArray("\x1f\x8b\x08\0\0\0\0\0\0\x03", 10) + packed.mid(6, packed.size() - 10) + number(crc) + number(quint32(data.size()));
}

// One address book on a loopback port, with replies that can be refused or dropped.
class Server {
 public:
    struct Stored {
        QByteArray body;
        QByteArray etag;
    };

    enum class Gzip {
        never,
        suffix,  // Adds -gzip to the ETag, like Apache.
        weak,    // Makes the ETag weak, like nginx.
        always   // Also when the client doesn't ask for it.
    };

    Server() {
        CHECK(server.listen(QHostAddress::LocalHost));
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            auto* socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] { receive(socket); });
        });
    }

    QUrl url() const { return QUrl(QStringLiteral("http://127.0.0.1:%1/book/").arg(server.serverPort())); }

    void put(const QByteArray& path, const QByteArray& body) {
        stored[path] = {body, '"' + QByteArray::number(++revision) + '"'};
    }

    QMap<QByteArray, Stored> stored;
    int refuse{};            // Answers writes with this status.
    bool drop{};             // Stores a write and closes the connection. Qt then sends it again.
    bool vanish{};           // The same, with every later connection closed too.
    bool down{};             // Closes every connection.
    Gzip packing{Gzip::never};
    int packed{};            // Replies sent as gzip.
    bool calendar{};         // A calendar in place of the address book.
    QStringList writes;      // Method and condition of each write.

 private:
    void receive(QTcpSocket* socket) {
        auto& data = pending[socket];
        data += socket->readAll();
        const auto end = data.indexOf("\r\n\r\n");
        if (end < 0) return;
        QMap<QByteArray, QByteArray> headers;
        const auto lines = data.left(end).split('\n');
        for (const auto& line : lines.mid(1)) headers[line.left(line.indexOf(':')).toLower()] = line.mid(line.indexOf(':') + 1).trimmed();
        const auto body = data.mid(end + 4);
        if (body.size() < headers.value("content-length").toInt()) return;
        const auto first = lines.first().split(' ');
        pending.remove(socket);
        if (down) return socket->abort();
        answer(socket, first.at(0), first.at(1), headers, body);
    }

    void send(QTcpSocket* socket, int status, QByteArray body = {}, QByteArray etag = {}) {
        if (!body.isEmpty() && (packing == Gzip::always || (packing != Gzip::never && acceptsGzip))) {
            ++packed;
            body = gzip(body);
            if (!etag.isEmpty() && packing == Gzip::suffix) etag.insert(etag.size() - 1, "-gzip");
            if (!etag.isEmpty() && packing == Gzip::weak) etag.prepend("W/");
            etag += "\r\nContent-Encoding: gzip";
            if (!etag.startsWith('"') && !etag.startsWith('W')) etag.prepend("\"none\"");
        }
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " Test\r\nConnection: close\r\nContent-Length: " +
                      QByteArray::number(body.size()) + "\r\n" + (etag.isEmpty() ? QByteArray{} : "ETag: " + etag + "\r\n") + "\r\n" + body);
        socket->disconnectFromHost();
    }

    void answer(QTcpSocket* socket, const QByteArray& method, const QByteArray& path,
                const QMap<QByteArray, QByteArray>& headers, const QByteArray& body) {
        acceptsGzip = headers.value("accept-encoding").contains("gzip");
        if (method == "PROPFIND") {
            QByteArray xml = "<d:multistatus xmlns:d=\"DAV:\" xmlns:a=\"urn:ietf:params:xml:ns:carddav\" "
                "xmlns:c=\"urn:ietf:params:xml:ns:caldav\"><d:response><d:href>/book/</d:href>"
                "<d:propstat><d:prop><d:resourcetype><d:collection/>" + QByteArray(calendar ? "<c:calendar/>" : "<a:addressbook/>") + "</d:resourcetype></d:prop>"
                "<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>";
            if (headers.value("depth") == "1")
                for (auto it = stored.cbegin(); it != stored.cend(); ++it)
                    xml += "<d:response><d:href>" + it.key() + "</d:href><d:propstat><d:prop><d:resourcetype/><d:getetag>" +
                        it->etag + "</d:getetag></d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>";
            return send(socket, 207, xml + "</d:multistatus>");
        }
        if (method == "GET") {
            if (!stored.contains(path)) return send(socket, 404);
            return send(socket, 200, stored[path].body, stored[path].etag);
        }
        writes << QString::fromLatin1(method + ' ' + (headers.contains("if-match") ? headers["if-match"] : headers.value("if-none-match")));
        if (refuse) return send(socket, refuse);
        const bool exists = stored.contains(path);
        if ((headers.value("if-none-match") == "*" && exists) ||
            (headers.contains("if-match") && (!exists || headers["if-match"] != stored[path].etag))) return send(socket, 412);
        if (method == "DELETE") stored.remove(path);
        else put(path, body);
        down = vanish;
        if (drop || vanish) return socket->abort();
        send(socket, exists ? 204 : 201, {}, method == "PUT" ? stored[path].etag : QByteArray{});
    }

    QTcpServer server;
    QMap<QTcpSocket*, QByteArray> pending;
    int revision{};
    bool acceptsGzip{};
};

QByteArray card(const QByteArray& uid, const QByteArray& name, const QByteArray& lines = {}) {
    return "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:" + uid + "\r\nN:;" + name + ";;;\r\nFN:" + name + "\r\n" + lines + "END:VCARD\r\n";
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

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    provider();
    compressed();
    engine();
    lostUpdate();
    return 0;
}
