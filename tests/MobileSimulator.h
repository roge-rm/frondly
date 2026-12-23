#pragma once

// The device's side of ActiveSync over IP, with an empty Frond Sync folder and no registry
// besides the desktop partnership.

#include <functional>
#include <initializer_list>

#include <QByteArray>
#include <QHostAddress>
#include <QTcpSocket>

struct MobileSimulator {
    QTcpSocket control, rapi;
    int versions{0}, folders{0}, lists{0}, others{0};
    bool failFolder{};  // The device can't make its sync folder.
    bool syncing{};     // The device says it is in the middle of a Pocket Outlook sync.
    int asked{0};       // how often it said whether it is
    std::function<void()> syncStarted;

    explicit MobileSimulator(quint16 port) {
        const QHostAddress desktop(QStringLiteral("127.0.0.1"));
        QObject::connect(&control, &QTcpSocket::connected, [this] { control.write(words({0})); });
        QObject::connect(&control, &QTcpSocket::readyRead, [this, desktop, port] {
            fromDesktop += control.readAll();
            if (fromDesktop == words({3})) {
                fromDesktop.clear();
                QByteArray info = QByteArray(16, '\xab') + words({0, 0, 3}) + QByteArray("S\0a\0m\0\0\0", 8) + QByteArray(20, '\0') +
                                  words({0, 0}) + '\0' + words({0, 0});
                info.resize(std::max<qsizetype>(info.size(), 70), '\0');
                control.write(words({4, uint32_t(info.size())}) + info);
            } else if (fromDesktop == words({5, 4, 1})) {
                rapi.connectToHost(desktop, port);
            }
        });
        QObject::connect(&rapi, &QTcpSocket::connected, [this] { rapi.write(words({1})); });
        QObject::connect(&rapi, &QTcpSocket::readyRead, [this] {
            calls += rapi.readAll();
            while (calls.size() >= 8 && calls.size() >= 4 + int(word(0))) {
                const auto call = word(4);
                const auto body = calls.mid(8, int(word(0)) - 4);
                calls.remove(0, 4 + int(word(0)));
                rapi.write(answer(call, body));
            }
        });
        control.connectToHost(desktop, port);
    }

 private:
    static QByteArray words(std::initializer_list<uint32_t> values) {
        QByteArray out;
        for (const auto value : values)
            for (int shift = 0; shift < 32; shift += 8) out += char(value >> shift);
        return out;
    }
    uint32_t word(int at) const {
        uint32_t value = 0;
        for (int i = 3; i >= 0; --i) value = value << 8 | uint8_t(calls[at + i]);
        return value;
    }
    // Each answer has its length, the last error and the result.
    QByteArray answer(uint32_t call, const QByteArray& body) {
        switch (call) {
            case 0x0e: return configure(body);
            case 0x43: ++versions; return words({8, 0, 1});
            case 0x28: ++folders; return failFolder ? words({8, 5, 0}) : words({8, 0, 1});
            case 0x1a: ++lists; return words({12, 0, 1, 0});
            case 0x59: if (syncStarted) syncStarted(); return words({8, 0, 0});
            default: ++others; return words({8, 0, 1});
        }
    }

    // Keeps the partnership the desktop writes and gives it back when asked.
    QByteArray configure(const QByteArray& body) {
        QByteArray request, found;
        for (int i = 4; i < body.size(); i += 2)
            if (body[i]) request += body[i];
        const auto quoted = [&](const char* before) {
            const auto start = request.indexOf(before) + int(qstrlen(before));
            return request.mid(start, request.indexOf('"', start) - start);
        };
        const auto entry = [&](const QByteArray& type, const QByteArray& values) {
            return values.isEmpty() ? "<nocharacteristic type=\"" + type + "\"/>"
                                    : "<characteristic type=\"" + type + "\">" + values + "</characteristic>";
        };
        if (request.contains("<characteristic-query recursive=\"false\" type=\"Sources\"/>")) {
            found = "<characteristic recursive=\"false\" type=\"Sources\">" +
                    (source.isEmpty() ? QByteArray() : entry(sourceId, source)) + "</characteristic>";
        } else if (request.contains("<characteristic-query")) {
            const auto type = quoted("<characteristic-query type=\"");
            found = entry(type, type.endsWith("\\P1") ? slot : type.endsWith("\\P2") ? QByteArray()
                              : type.endsWith("Partners") ? "<parm name=\"PCur\" value=\"" + current + "\"/>" : source);
        } else if (request.contains("\"StoreType\"")) {
            sourceId = quoted("type=\"Sources\"><characteristic type=\"");
            source = "<parm name=\"Server\" value=\"" + quoted("name=\"Server\" value=\"") + "\"/><parm name=\"StoreType\" value=\"2\"/>";
        } else if (request.contains("\"Providers\"")) {
            ++asked;
            if (syncing) return words({8, 0, 0x80070005});
        } else {
            if (request.contains("DataSourceID")) {
                slot.clear();
                for (const char* name : {"DataSourceID", "PName", "PId"}) {
                    const auto start = QByteArray("<parm name=\"") + name + "\" value=\"";
                    slot += start + quoted(start.constData()) + "\"/>";
                }
            }
            if (request.contains("PCur")) current = quoted("name=\"PCur\" value=\"");
        }
        QByteArray reply;
        for (const char letter : "<wap-provisioningdoc>" + found + "</wap-provisioningdoc>") reply += letter, reply += '\0';
        return words({uint32_t(12 + reply.size()), 0, 0, uint32_t(reply.size())}) + reply;
    }

    QByteArray fromDesktop, calls, slot, source, sourceId, current{"0"};
};
