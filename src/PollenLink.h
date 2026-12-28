#pragma once

#include "PollenProtocol.h"
#include <QElapsedTimer>
#include <QIODevice>
#include <memory>

struct PollenAddress {
    QString host;
    QByteArray fingerprint;
    QByteArray password;
    quint16 port{14239};
};

// One claim and one handheld per connection. All calls run on the Qt thread.
class PollenLink {
 public:
    ~PollenLink();
    QString open(bool palm, const QString& serial, PollenAddress address);
    bool poll();
    bool linked() const { return phase == Connected || phase == Ended; }
    bool ended() const { return phase == Ended; }
    QString problem() const { return failure; }
    QString status() const;
    QByteArray take(qsizetype room);
    qsizetype room() const;
    bool send(const uint8_t* data, size_t size);
    bool drained() const;
 private:
    enum Phase { Connecting, Key, Hello, Claim, Released, Waiting, Connected, Ended } phase{Connecting};
    std::unique_ptr<QIODevice> io;
    PollenAddress address;
    pollen::Decoder decoder;
    QElapsedTimer clock;
    quint8 mode{};
    quint32 window{}, available{}, cookie{};
    qint64 lastPing{};
    bool outstanding{};
    QByteArray input;
    QString failure;
    bool fail(QString reason);
    bool write(quint8 type, QByteArrayView bytes = {});
    bool receive(quint8 type, QByteArrayView bytes);
    bool hello();
    void forget();
};
