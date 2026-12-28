#include "PollenLink.h"
#include "Wipe.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QSslSocket>
#include <QtEndian>
#ifdef FRONDLY_SERIAL
#include <QSerialPort>
#endif

namespace {
QString tr(const char* s) { return QCoreApplication::translate("PollenLink",s); }
QByteArray number(quint32 n) {
    QByteArray bytes(4, Qt::Uninitialized);
    qToLittleEndian(n,bytes.data());
    return bytes;
}
bool textAt(QByteArrayView bytes, qsizetype pos) {
    return pos < bytes.size() && pos + 1 + quint8(bytes[pos]) == bytes.size();
}
}

void PollenLink::forget() {
    Wipe(address.password.data(), size_t(address.password.size()));
    address.password.clear();
}

PollenLink::~PollenLink() {
    forget();
    if (!io || !io->isOpen()) return;
    if (phase >= Waiting) write(3);
#ifdef FRONDLY_SERIAL
    if (auto port = qobject_cast<QSerialPort*>(io.get())) {
        port->flush();
        port->setDataTerminalReady(false);
    }
#endif
    if (auto socket = qobject_cast<QSslSocket*>(io.get())) socket->disconnectFromHost();
    io->close();
}

QString PollenLink::open(bool palm, const QString& serial, PollenAddress endpoint) {
    mode = palm ? 2 : 3;
    address = std::move(endpoint);
    clock.start();
    if (!address.host.isEmpty()) {
        if (!serial.isEmpty() || address.fingerprint.size() != 32 || address.password.isEmpty() ||
            address.password.size() > 255) return tr("Check the Pollen address, certificate fingerprint and IR key.");
        auto socket = new QSslSocket;
        io.reset(socket);
        socket->setReadBufferSize(16384);
        // Pollen generates its own certificate. Only the exact certificate shown on the box is trusted.
        QObject::connect(socket,&QSslSocket::sslErrors,socket,[this,socket](const QList<QSslError>& errors) {
            if (socket->peerCertificate().digest(QCryptographicHash::Sha256) != address.fingerprint) return;
            for (const auto& e : errors)
                if (e.error() != QSslError::SelfSignedCertificate && e.error() != QSslError::HostNameMismatch &&
                    e.error() != QSslError::CertificateUntrusted) return;
            socket->ignoreSslErrors(errors);
        });
        socket->connectToHostEncrypted(address.host,address.port);
        return {};
    }
#ifdef FRONDLY_SERIAL
    if (serial.isEmpty()) return tr("Choose Pollen’s USB serial port.");
    auto port = new QSerialPort(serial);
    io.reset(port);
    port->setReadBufferSize(16384);
    if (!port->open(QIODevice::ReadWrite))
        return tr("Could not open Pollen on %1. %2").arg(serial,port->errorString());
    // Some drivers raise DTR on open and reject explicit line control. CAPS confirms the port.
    port->setDataTerminalReady(true);
    hello();
    return failure;
#else
    return tr("Pollen over USB needs Qt Serial Port.");
#endif
}

QString PollenLink::status() const {
    if (phase < Waiting) return tr("Connecting to Pollen…");
    if (phase == Waiting) return mode == 2 ? tr("Align the IR ports and start local IR HotSync.")
                                          : tr("Align the IR ports and start infrared ActiveSync.");
    return tr("Connected to Pollen over infrared");
}

bool PollenLink::fail(QString reason) {
    if (failure.isEmpty()) failure = std::move(reason);
    return false;
}

bool PollenLink::write(quint8 type, QByteArrayView bytes) {
    auto packet = pollen::frame(type,reinterpret_cast<const uint8_t*>(bytes.data()),size_t(bytes.size()));
    const auto n = qint64(packet.size());
    const bool ok = n && io->bytesToWrite() < 32768 && io->write(reinterpret_cast<const char*>(packet.data()),n) == n;
    Wipe(packet.data(),packet.size());
    return ok || fail(tr("Could not send data to Pollen."));
}

bool PollenLink::hello() {
    phase = Hello;
    return write(1, QByteArray::fromHex("0100"));
}

bool PollenLink::receive(quint8 type, QByteArrayView b) {
    if (type == 0xfe && textAt(b,2))
        return fail(phase == Key ? tr("Pollen refused the IR key.") : tr("Pollen reported error %1.").arg(quint8(b[0])));
    if (type == 0x84 && b.size() == 1) {
        phase = Released;
        return fail(b[0] == 3 ? tr("Pollen took back the IR port.") : tr("Pollen released the IR port."));
    }
    if (phase == Key) return type == 0x86 && b.empty() && hello();
    if (phase == Hello) {
        if (type != 0x81 || !textAt(b,8)) return false;
        if (qFromLittleEndian<quint16>(b.data()) != 1 || !(quint8(b[7]) & (1 << (mode-1))))
            return fail(tr("This Pollen firmware doesn’t support the selected sync mode."));
        phase = Claim;
        return write(2,QByteArray(1,char(mode)) + char(0));
    }
    if (phase == Claim) {
        if (type == 0x83 && textAt(b,2)) {
            if (b[1] == 2) return fail(tr("A USB connection is using Pollen."));
            if (b[1] == 3) return fail(tr("A network connection is using Pollen."));
            return fail(tr("Pollen is busy with another IR connection."));
        }
        if (type != 0x82 || b.size() != 5 || quint8(b[0]) != mode) return false;
        window = available = qFromLittleEndian<quint32>(b.data()+1);
        lastPing = clock.elapsed();
        phase = Waiting;
        return window != 0;
    }
    if (type == 0x85 && outstanding && b.size() == 12 && qFromLittleEndian<quint32>(b.data()) == cookie) {
        outstanding = false;
        return true;
    }
    if (phase == Waiting) {
        if (type != 0xa2 || b.size() < 7 || b[0] != mode-1 || !textAt(b,6+quint8(b[5]))) return false;
        phase = Connected;
        return true;
    }
    if (phase != Connected) return false;
    if (type == 0xa4) return b.size() == 5;
    if (type == 0xa3 && b.size() == 1) {
        phase = Ended;
        return true;
    }
    if (type == 0xa1 && b.size() == 4) {
        const auto n = qFromLittleEndian<quint32>(b.data());
        if (n > window - available) return false;
        available += n;
        return true;
    }
    if (type != 0xa0 || b.empty() || input.size() + b.size() > 4096) return false;
    input.append(b);
    return true;
}

bool PollenLink::poll() {
    if (!failure.isEmpty()) return false;
    if (ended()) return true;
    if (phase < Waiting && clock.hasExpired(15000)) return fail(tr("Pollen didn’t answer."));
    if (auto socket = qobject_cast<QSslSocket*>(io.get())) {
        if (socket->state() == QAbstractSocket::UnconnectedState && !socket->bytesAvailable())
            return fail(tr("Pollen disconnected. Check the address and certificate fingerprint."));
        if (phase == Connecting) {
            if (!socket->isEncrypted()) return true;
            if (socket->peerCertificate().digest(QCryptographicHash::Sha256) != address.fingerprint)
                return fail(tr("The Pollen certificate fingerprint changed."));
            phase = Key;
            address.password.prepend(char(address.password.size()));
            const bool sent = write(5,address.password);
            forget();
            if (!sent) return false;
        }
    }
#ifdef FRONDLY_SERIAL
    if (auto port = qobject_cast<QSerialPort*>(io.get()); port && port->error() == QSerialPort::ResourceError)
        return fail(tr("Pollen’s USB cable disconnected."));
#endif
    if (io->bytesAvailable()) {
        auto bytes = io->read(16384);
        if (!decoder.feed(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()),
            [this](uint8_t type, const uint8_t* data, size_t n) {
                return receive(type,{reinterpret_cast<const char*>(data),qsizetype(n)});
            }, [] { return false; })) return fail(tr("Invalid data from Pollen. Reconnect to try again."));
    }
    if (phase >= Waiting && !ended() && clock.elapsed() - lastPing >= 10000) {
        if (outstanding) return fail(tr("Pollen stopped answering."));
        outstanding = true;
        lastPing = clock.elapsed();
        return write(4,number(++cookie));
    }
    return true;
}

QByteArray PollenLink::take(qsizetype room) {
    const auto n = std::min(room,input.size());
    if (!n) return {};
    auto bytes = input.left(n);
    input.remove(0,n);
    if (!ended()) write(0x21,number(quint32(n)));
    return bytes;
}

qsizetype PollenLink::room() const {
    return phase == Connected && io->bytesToWrite() < 8192 ? std::min(available,4096u) : 0;
}

bool PollenLink::send(const uint8_t* data, size_t size) {
    if (!size || size > size_t(room())) return false;
    available -= quint32(size);
    return write(0x20,{reinterpret_cast<const char*>(data),qsizetype(size)});
}

bool PollenLink::drained() const {
    return ended() ? input.isEmpty() : available == window && !io->bytesToWrite();
}
