#pragma once

#include <QByteArray>
#include <QHostAddress>
#include <QMap>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>

#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

inline QByteArray gzip(const QByteArray& data) {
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

    bool holding() const { return bool(heldReply); }
    void release() {
        hold = false;
        if (const auto reply = std::exchange(heldReply, {})) reply();
    }

    QMap<QByteArray, Stored> stored;
    int refuse{};            // Answers writes with this status.
    bool drop{};             // Stores a write and closes the connection. Qt then sends it again.
    bool vanish{};           // The same, with every later connection closed too.
    bool down{};             // Closes every connection.
    Gzip packing{Gzip::never};
    int packed{};            // Replies sent as gzip.
    bool hold{};             // Stores a write and keeps its reply until release().
    bool deny{};             // Answers everything with 401.
    int requests{};
    QMap<QByteArray, QByteArray> redirects;
    QMap<QByteArray, QByteArray> listings, links;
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
        ++requests;
        if (deny) return send(socket, 401);
        if (redirects.contains(path)) {
            socket->write("HTTP/1.1 301 Moved\r\nConnection: close\r\nContent-Length: 0\r\nLocation: " + redirects[path] + "\r\n\r\n");
            return socket->disconnectFromHost();
        }
        if (method == "PROPFIND") {
            if (listings.contains(path)) {
                const auto xml = listings.value(path);
                socket->write("HTTP/1.1 207 Multi-Status\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(xml.size()) + "\r\n" +
                              (links.contains(path) ? "Link: " + links.value(path) + "\r\n" : QByteArray{}) + "\r\n" + xml);
                return socket->disconnectFromHost();
            }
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
        const auto reply = [this, socket, exists, etag = method == "PUT" ? stored[path].etag : QByteArray{}] { send(socket, exists ? 204 : 201, {}, etag); };
        if (hold) heldReply = reply;
        else reply();
    }

    QTcpServer server;
    std::function<void()> heldReply;
    QMap<QTcpSocket*, QByteArray> pending;
    int revision{};
    bool acceptsGzip{};
};

inline QByteArray card(const QByteArray& uid, const QByteArray& name, const QByteArray& lines = {}) {
    return "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:" + uid + "\r\nN:;" + name + ";;;\r\nFN:" + name + "\r\n" + lines + "END:VCARD\r\n";
}
