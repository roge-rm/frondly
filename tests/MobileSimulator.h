#pragma once

// The device's side of ActiveSync over IP, with an empty Frond Sync folder and no registry.

#include <initializer_list>

#include <QByteArray>
#include <QHostAddress>
#include <QTcpSocket>

struct MobileSimulator {
    QTcpSocket control, rapi;
    int versions{0}, folders{0}, lists{0}, others{0};
    bool failFolder{};  // The device can't make its sync folder.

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
                calls.remove(0, 4 + int(word(0)));
                rapi.write(answer(call));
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
    QByteArray answer(uint32_t call) {
        switch (call) {
            case 0x43: ++versions; return words({8, 0, 1});
            case 0x28: ++folders; return failFolder ? words({8, 5, 0}) : words({8, 0, 1});
            case 0x1a: ++lists; return words({12, 0, 1, 0});
            default: ++others; return words({8, 0, 1});
        }
    }

    QByteArray fromDesktop, calls;
};
