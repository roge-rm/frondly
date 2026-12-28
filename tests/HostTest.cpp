#include "pim/native/Graph.h"
#include "pim/native/NativeProvider.h"
#include <QCoreApplication>
#include <QLockFile>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#ifdef QT_SERIALPORT_LIB
#include <QSerialPortInfo>
#endif

using namespace frondly::pim;
using namespace frondly::pim::native;
#define CHECK(x) do { if (!(x)) { qCritical("%d: %s", __LINE__, #x); return 1; } } while (false)

struct Synthetic : Store {
    RemoteRecord saved;
    bool denied{};
    Error folders(PimKind k, QString& account, QList<Collection>& result) override {
        account = "abc";
        result = {{"1","Home",k},{"2","Home",k}};
        return {};
    }
    Error read(const Collection&, QList<RemoteRecord>& rows) override {
        rows.append(saved);
        if (denied) return {Status::unauthorized, "Access revoked"};
        return {};
    }
    Error save(const Collection&, const WriteRequest& w, RemoteRecord& out) override {
        if (!w.id.isEmpty() && saved.revision != w.expectedRevision) return {Status::conflict, "Item changed"};
        out = saved = finish({"a", {}, w.record}, "1");
        return {};
    }
};

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    for (auto kind : {PimKind::contacts, PimKind::calendar}) {
        bool external = false;
        int mode = 0;
        auto p = graph(kind, "fake", [&](const google::HttpRequest& req) -> google::HttpReply {
            if (req.url.host() != "graph.microsoft.com" || req.method != "GET") external = true;
            const auto path = req.url.path();
            if (path.endsWith("/me")) return {200, R"({"id":"owner"})"};
            if (path.endsWith("/calendars")) return {200, R"({"value":[{"id":"1","name":"Home"}]})"};
            if (path.endsWith("/contactFolders")) return {200, R"({"value":[]})"};
            if (req.url.query() == "page=2") {
                if (mode == 1) return {401,{}};
                return {200, R"({"value":[{"id":"hidden","sensitivity":"private","surname":"Hidden"},{"id":"partial","givenName":"Incomplete","singleValueExtendedProperties":[{"id":"Integer 0x36","value":"0"}]}]})"};
            }
            if (mode == 2) return {200, R"({"value":[],"@odata.nextLink":"https://other.example/v1.0/me"})"};
            if (kind == PimKind::contacts)
                return {200, R"({"value":[{"id":"a","givenName":"Test","surname":null,"companyName":null,"mobilePhone":null,"jobTitle":null,"homePhones":[],"emailAddresses":[],"businessPhones":[],"singleValueExtendedProperties":[{"id":"Integer 0x36","value":"0"}]}],"@odata.nextLink":"https://graph.microsoft.com/v1.0/me/contacts?page=2"})"};
            return {200, R"({"value":[{"id":"b","type":"singleInstance","sensitivity":"normal","isAllDay":true,"attendees":[],"isCancelled":false,"subject":"Test","location":{"displayName":""},"start":{"timeZone":"UTC","dateTime":"2026-01-01T00:00:00.0000000"},"end":{"timeZone":"UTC","dateTime":"2026-01-02T00:00:00.0000000"}}],"@odata.nextLink":"https://graph.microsoft.com/v1.0/me/calendars/1/events?page=2"})"};
        });
        QList<Collection> list;
        QString account;
        CHECK(p->collections(account,list).status == Status::ok && list.size() == 1 && account == "owner");
        const auto c = list.first();
        Snapshot s;
        CHECK(!c.writable && p->snapshot(c,s).status == Status::ok && s.complete && s.records.size() == 3);
        CHECK(s.records.first().supported && !s.records.at(1).supported && !s.records.last().supported && s.records.last().record.fields.empty());
        mode = 1;
        CHECK(p->snapshot(c,s).status == Status::unauthorized && !s.complete && s.records.isEmpty());
        mode = 2;
        CHECK(p->snapshot(c,s).status == Status::unavailable && !external && !s.complete);
    }
    QTemporaryDir dir;
    CHECK(dir.isValid());
    QLockFile first(dir.filePath("Sync-1.lock")), second(dir.filePath("Sync-1.lock"));
    CHECK(first.tryLock() && !second.tryLock());
    first.unlock();
    CHECK(second.tryLock());
    QTcpServer tcp;
    QTcpSocket client;
    QUdpSocket udp, sender;
    CHECK(tcp.listen(QHostAddress::LocalHost, 0));
    client.connectToHost(QHostAddress::LocalHost, tcp.serverPort());
    CHECK(client.waitForConnected(2000) && tcp.waitForNewConnection(2000));
    CHECK(udp.bind(QHostAddress::LocalHost, 0, QUdpSocket::DontShareAddress));
    CHECK(sender.writeDatagram("test", 4, QHostAddress::LocalHost, udp.localPort()) == 4);
    CHECK(udp.waitForReadyRead(2000) && udp.pendingDatagramSize() == 4);
#ifdef QT_SERIALPORT_LIB
    qInfo("Serial ports: %lld", static_cast<long long>(QSerialPortInfo::availablePorts().size()));
#endif
    for (auto k : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos}) {
        auto store = std::make_unique<Synthetic>();
        auto* simulated = store.get();
        auto p = provider(k, std::move(store));
        QString account;
        QList<Collection> list;
        CHECK(p->collections(account, list).status == Status::ok && list.size() == 2 && !list.first().deletable);
        const auto c = list.last();
        WriteRequest w;
        w.createKey = "key";
        auto& r = w.record;
        r.kind = k;
        if (k == PimKind::contacts) r.fields = {{"firstName","Hélène"},{"phone1","a@example.org"},{"phoneLabel1","4"}};
        if (k == PimKind::calendar) {
            const Event event{QDateTime(QDate(2026,1,1),QTime(23,0)),QDateTime(QDate(2026,1,2),QTime(1,0)),false};
            CHECK(setTimes(r, event) && times(r)->end == event.end);
            r.fields["summary"] = "Late";
            r.fields["repeatType"] = "1";
            CHECK(!p->projected(c, r));
            r.fields.erase("repeatType");
        }
        if (k == PimKind::tasks) r.fields = {{"summary","Shop"},{"dueDate","2026-01-02"},{"complete","1"}};
        if (k == PimKind::memos) r.fields["text"] = "Coffee";
        if (k == PimKind::contacts) {
            r.fields["birthday"] = "1984-02-01";
            CHECK(!p->projected(c, r));
            r.fields.erase("birthday");
        }
        RemoteRecord out;
        CHECK(p->write(c,w,out).status == Status::ok && out.record.fields == r.fields);
        w.retry = true;
        CHECK(p->write(c,w,out).status == Status::unconfirmed);
        w.retry = false;
        Snapshot snapshot;
        CHECK(p->snapshot(c,snapshot).status == Status::ok && snapshot.records.size() == 1);
        w.operation = WriteRequest::Operation::update;
        w.id = "a";
        w.expectedRevision = "stale";
        CHECK(p->write(c,w,out).status == Status::conflict);
        w.expectedRevision = snapshot.records.first().revision;
        CHECK(p->write(c,w,out).status == Status::ok);
        r.secret = true;
        CHECK(p->write(c,w,out).status == Status::unsupported);
        CHECK(!finish({"a",{},r},"2").supported);
        simulated->denied = true;
        CHECK(p->snapshot(c,snapshot).status == Status::unauthorized && !snapshot.complete && snapshot.records.isEmpty());
    }
#ifdef Q_OS_WIN
    if (app.arguments().contains("--without-outlook")) {
        auto p = provider(PimKind::contacts, openStore());
        QString account;
        QList<Collection> list;
        CHECK(p->collections(account, list).status == Status::unavailable);
    }
#endif
    qInfo("Desktop host checks passed");
}
