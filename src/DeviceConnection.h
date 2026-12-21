#pragma once

#include <memory>
#include <vector>

#include <QHostAddress>
#include <QObject>
#include <QTcpServer>
#include <QTimer>
#include <QUdpSocket>

#include "sync/ActiveSync.h"

class QIODevice;

class DeviceConnection : public QObject {
    Q_OBJECT

 public:
    enum class Mode { palmNetwork, palmSerial, activeSync };

    explicit DeviceConnection(quint16 activeSyncPort = 990, QObject* parent = nullptr);
    ~DeviceConnection() override;

    QString start(Mode mode, const QString& profile, const QString& serialPort,
                  const QHostAddress& host, const QHostAddress& device);
    void stop();

 signals:
    void statusChanged(const QString& status);
    void stopped();
    void partnershipRequested();

 private:
    struct Channel {
        QIODevice* io;
        frondSync::SyncPipe* pipe;
        std::shared_ptr<frondSync::SyncPipe> keepAlive;
    };

    void poll();
    void accept(QTcpServer& server, bool airSync);
    bool pump(Channel& channel);

    const quint16 activeSyncPort;
    Mode mode{Mode::palmNetwork};
    QHostAddress device;
    QTcpServer listener, airListener;
    QUdpSocket wakeup;
    QTimer timer;
    frondSync::SyncEndpoint palm;
    std::unique_ptr<frondSync::ActiveSyncSession> active;
    std::vector<Channel> channels;
    size_t activeChannels{0};
    bool asked{false};
};
