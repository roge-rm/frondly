#include <functional>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include "sync/Link.h"
#endif

#include "DeviceConnection.h"
#include "sync/SyncStore.h"

namespace {

bool until(const std::function<bool()>& done) {
    QElapsedTimer deadline;
    deadline.start();
    while (!done() && deadline.elapsed() < 3000) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return done();
}

bool palmNetwork() {
    DeviceConnection connection;
    const QHostAddress host(QStringLiteral("127.0.0.1"));
    const QHostAddress peer(QStringLiteral("127.0.0.1"));
    const auto error = connection.start(DeviceConnection::Mode::palmNetwork, "Test", {}, host, peer);
    if (!error.isEmpty()) {
        qCritical().noquote() << error;
        return false;
    }

    QUdpSocket wakeup;
    const auto request = QByteArray::fromHex("fade01007f000001");
    const auto reply = QByteArray::fromHex("fade02007f000001");
    if (!wakeup.bind(peer, 0) || wakeup.writeDatagram(request, host, 14237) != request.size() ||
        !until([&] { return wakeup.hasPendingDatagrams(); })) return false;
    QByteArray response(reply.size(), '\0');
    if (wakeup.readDatagram(response.data(), response.size()) != response.size() || response != reply) return false;

    QTcpSocket socket;
    if (!socket.bind(peer, 0)) return false;
    socket.connectToHost(host, 14238);
    if (!until([&] { return socket.state() == QAbstractSocket::ConnectedState; })) return false;
    const auto frame = [&](const char* hex, int payloadSize) {
        socket.write(QByteArray::fromHex(hex));
        const auto size = 6 + payloadSize;
        return until([&] { return socket.bytesAvailable() >= size; }) ? socket.read(size) : QByteArray{};
    };
    const auto first = frame("01ff0000000190", 50);
    if (first.size() != 56 || first.at(6) != '\x12' ||
        first.mid(6 + 30, 4) != QByteArray::fromHex("7f000001")) return false;
    const auto second = frame("01ff0000000192", 46);
    if (second.size() != 52 || second.at(6) != '\x13') return false;
    socket.write(QByteArray::fromHex("01ff0000000193"));
    if (!until([&] { return socket.bytesAvailable() >= 8; })) return false;
    const auto dlp = socket.read(8);
    if (dlp.at(6) != '\x12') return false;
    bool stopped = false;
    QObject::connect(&connection, &DeviceConnection::stopped, [&] { stopped = true; });
    socket.abort();
    return until([&] { return stopped; });
}

bool activeSync() {
    constexpr quint16 controlPort = 19990;
    const QHostAddress host(QHostAddress::LocalHost);
    QUdpSocket wakeup;
    if (!wakeup.bind(host, 5679)) return false;

    std::string problem;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo profile;
    if (!library.Open(frondSync::SyncManager::Get().Root(), problem) ||
        !library.CreateProfile("Mobile Test", profile, problem)) return false;

    DeviceConnection connection(controlPort);
    const auto error = connection.start(DeviceConnection::Mode::activeSync, "Mobile Test", {}, host, host);
    if (!error.isEmpty()) {
        qCritical().noquote() << error;
        return false;
    }
    if (!until([&] { return wakeup.hasPendingDatagrams(); })) return false;
    char request = 0;
    if (wakeup.readDatagram(&request, 1) != 1 || request != '\x7f') return false;

    QTcpSocket control;
    control.connectToHost(host, controlPort);
    if (!until([&] { return control.state() == QAbstractSocket::ConnectedState; })) return false;
    control.write(QByteArray(4, '\0'));
    if (!until([&] { return control.bytesAvailable() >= 4; }) ||
        control.read(4) != QByteArray::fromHex("03000000")) return false;
    bool stopped = false;
    QObject::connect(&connection, &DeviceConnection::stopped, [&] { stopped = true; });
    control.disconnectFromHost();
    return until([&] { return stopped; });
}

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
bool palmSerial(int master, const QString& port) {
    DeviceConnection connection;
    const auto error = connection.start(DeviceConnection::Mode::palmSerial, "Test", port, {}, {});
    if (!error.isEmpty()) {
        qCritical().noquote() << error;
        return false;
    }
    // The handheld advertises 115200. The desktop keeps the cradle at 9600.
    const auto wakeup = frondSync::SlpPacket(3, 3, 2, 7, {1, 0xc0, 0, 10, 1, 0, 1, 1, 0, 0, 0, 1, 0xc2, 0});
    if (write(master, wakeup.data(), wakeup.size()) != ssize_t(wakeup.size())) return false;
    QByteArray response;
    if (!until([&] {
            char chunk[64];
            const auto count = read(master, chunk, sizeof(chunk));
            if (count > 0) response.append(chunk, count);
            return response.size() >= 42;
        })) return false;
    if (response.mid(16 + 14, 10) != QByteArray::fromHex("02000101000000002580")) return false;
    const auto ack = frondSync::SlpPacket(3, 3, 2, 7, {2, 0xc0, 0, 10});
    if (write(master, ack.data(), ack.size()) != ssize_t(ack.size())) return false;
    return until([&] {
        char chunk[64];
        const auto count = read(master, chunk, sizeof(chunk));
        if (count > 0) response.append(chunk, count);
        return response.size() >= 60;
    }) && response.at(42 + 14) == '\x12';
}

bool runPalmSerial() {
    const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (master < 0) return false;
    const bool passed = grantpt(master) == 0 && unlockpt(master) == 0 && palmSerial(master, QString::fromLocal8Bit(ptsname(master)));
    close(master);
    return passed;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir data;
    if (!data.isValid()) return 1;
    frondSync::SyncOptions options;
    options.root = data.path().toStdString();
    frondSync::SyncManager::Get().Configure(options);
    if (!palmNetwork()) {
        qCritical("Palm network handshake failed.");
        return 1;
    }
    if (!activeSync()) {
        qCritical("ActiveSync control handshake failed.");
        return 1;
    }
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
    if (!runPalmSerial()) {
        qCritical("Palm serial handshake failed.");
        return 1;
    }
#endif
    return 0;
}
