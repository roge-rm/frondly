#include "DeviceConnection.h"
#include "HandheldCheck.h"
#include "PalmNetwork.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>

#include <QNetworkDatagram>
#include <QTcpSocket>
#include <QThread>
#ifdef Q_OS_LINUX
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif
#ifdef FRONDLY_SERIAL
#include "SerialPortRate.h"
#endif

using namespace frondSync;

namespace {
constexpr quint16 palmWakeupPort = 14237;
constexpr quint16 palmPort = 14238;
constexpr quint16 activeSyncWakeupPort = 5679;
constexpr quint16 airSyncPort = 26675;
constexpr int airSyncChannels = 6;

Handheld toHandheld(const ConnectedHandheld& connected) {
    return {QString::fromStdString(connected.deviceKey), handheldName(connected.name)};
}
}

QString handheldName(const std::string& name) {
    const auto text = QString::fromStdString(name);
    return text.contains(QChar::ReplacementCharacter) ? QString::fromLatin1(name.data(), qsizetype(name.size())) : text;
}

DeviceConnection::DeviceConnection(quint16 activeSyncPort, QObject* parent)
    : QObject(parent), activeSyncPort(activeSyncPort) {
    listener.setMaxPendingConnections(4);
    airListener.setMaxPendingConnections(airSyncChannels);
    timer.setInterval(10);
    connect(&timer, &QTimer::timeout, this, &DeviceConnection::poll);
}

DeviceConnection::~DeviceConnection() {
    stop();
}

QString DeviceConnection::start(Mode next, const SyncTarget& target, const QString& serialPort,
                                const QHostAddress& host, const QHostAddress& peer) {
    if (isOpen()) return tr("A connection is already open.");
    if (target.profile.isEmpty()) return tr("Select a sync profile.");
    mode = next;
    device = peer;
    auto& manager = SyncManager::Get();
    auto options = manager.Options();
    options.profile = target.profile.toStdString();
    options.askPartnership = mode == Mode::activeSync;
    manager.Configure(options);
    {
        std::lock_guard lock(handheldMutex);
        expected = target.expected;
        current = {};
        problem.clear();
        behind = false;
        questionOpen = stopping = accepted = replaced = false;
    }
    SetHandheldCheck({target.profileId, target.profilePcId,
        [this](const ConnectedHandheld& handheld, const std::function<bool()>& keepAlive) { return admit(handheld, keepAlive); },
        [this](const ConnectedHandheld& handheld) { assigned(handheld); },
        [this](const std::string& text, bool backupOnly) {
            std::lock_guard lock(handheldMutex);
            behind |= !backupOnly;
            if (!problem.isEmpty()) problem += ' ';
            problem += QString::fromStdString(text);
        }});

    if (mode == Mode::palmSerial) {
#ifdef FRONDLY_SERIAL
        auto serial = std::make_unique<QSerialPort>(serialPort);
        serial->setReadBufferSize(SyncPipe::queueBytes);
        if (!serial->setBaudRate(QSerialPort::Baud9600) || !serial->open(QIODevice::ReadWrite))
            return tr("Could not open %1: %2").arg(serialPort, serial->errorString());
        const auto maxRate = highestSerialRate(*serial);
        if (!maxRate) return tr("Could not open %1: %2").arg(serialPort, serial->errorString());
        palm.Start(Transport::serial, maxRate);
        channels.push_back({serial.release(), palm.Pipe(), {}});
#else
        Q_UNUSED(serialPort);
        return tr("Serial support requires Qt Serial Port.");
#endif
    } else {
        if (host.protocol() != QAbstractSocket::IPv4Protocol || host == QHostAddress::AnyIPv4 ||
            peer.protocol() != QAbstractSocket::IPv4Protocol || peer == QHostAddress::AnyIPv4 ||
            peer.isMulticast() || peer == QHostAddress::Broadcast)
            return tr("Enter the computer and handheld IPv4 addresses.");

        const quint16 port = mode == Mode::palmNetwork ? palmPort : activeSyncPort;
        if (!listener.listen(host, port))
            return tr("Could not listen on port %1: %2").arg(port).arg(listener.errorString());
        QString error;
        if (mode == Mode::palmNetwork) {
            if (!wakeup.bind(host, palmWakeupPort, QAbstractSocket::DontShareAddress))
                error = tr("Could not listen for Palm HotSync wakeups: %1").arg(wakeup.errorString());
            else SetPalmNetworkHostAddress(host.toIPv4Address());
        } else {
            if (!airListener.listen(host, airSyncPort))
                error = tr("Could not listen for Pocket Outlook: %1").arg(airListener.errorString());
            else if (!wakeup.bind(host, 0) ||
                     wakeup.writeDatagram(QByteArray(1, '\x7f'), peer, activeSyncWakeupPort) != 1)
                error = tr("Could not request an ActiveSync connection: %1").arg(wakeup.errorString());
        }
        if (!error.isEmpty()) {
            listener.close();
            airListener.close();
            wakeup.close();
            return error;
        }
        if (mode == Mode::activeSync) {
            active = std::make_unique<ActiveSyncSession>();
            if (keepOpen) {
                access = std::make_shared<RapiAccess>();
                active->SetRapiAccess(access);
            }
            active->Start();
        }
    }
    timer.start();
    emit statusChanged(tr("Waiting for the handheld…"));
    return {};
}

void DeviceConnection::stop() {
    if (stopper) {
        finishStop();
        return;
    }
    const bool running = timer.isActive();
    closeLink();
    palm.Stop();
    active.reset();
    SetHandheldCheck({});
    if (!running) return;
    reportHandheld();
    emit stopped();
}

void DeviceConnection::requestStop() {
    if (!timer.isActive()) return;
    closeLink();
    stopper.reset(QThread::create([this] {
        palm.Stop();
        if (active) active->Stop();
    }));
    connect(stopper.get(), &QThread::finished, this, [this] {
        if (stopper) finishStop();
    });
    stopper->start();
}

void DeviceConnection::finishStop() {
    stopper->wait();
    stopper.reset();
    active.reset();
    SetHandheldCheck({});
    reportHandheld();
    emit stopped();
}

bool DeviceConnection::isOpen() const {
    return timer.isActive() || stopper;
}

bool DeviceConnection::syncing() const {
    if (stopper) return true;
    if (!timer.isActive()) return false;
    {
        std::lock_guard lock(handheldMutex);
        if (questionOpen) return false;
    }
    const auto status = SyncManager::Get().Status();
    return status.state == SyncStatus::State::syncing && status.stage != "connecting";
}

void DeviceConnection::closeLink() {
    timer.stop();
    linkKept = false;
    access.reset();
    {
        std::lock_guard lock(handheldMutex);
        stopping = true;
    }
    handheldAnswered.notify_all();
    for (auto* server : {&listener, &airListener}) {
        server->close();
        while (server->hasPendingConnections()) delete server->nextPendingConnection();
    }
    wakeup.close();
    for (const auto& channel : channels) {
        channel.pipe->Close();
        delete channel.io;
    }
    channels.clear();
    activeChannels = 0;
    asked = false;
}

// Nothing is sent between OneNote syncs, so TCP has to find out when the handheld is gone. That takes about 25 seconds.
void DeviceConnection::keepLink() {
    linkKept = true;
#ifdef Q_OS_LINUX
    for (const auto& channel : channels) {
        const auto* socket = qobject_cast<QTcpSocket*>(channel.io);
        if (!socket) continue;
        const auto set = [socket](int level, int option, int value) {
            setsockopt(int(socket->socketDescriptor()), level, option, &value, sizeof(value));
        };
        set(IPPROTO_TCP, TCP_KEEPIDLE, 10);
        set(IPPROTO_TCP, TCP_KEEPINTVL, 5);
        set(IPPROTO_TCP, TCP_KEEPCNT, 3);
        set(IPPROTO_TCP, TCP_USER_TIMEOUT, 25000);
        set(SOL_SOCKET, SO_KEEPALIVE, 1);
    }
#endif
    emit linkIsKept();
}

bool DeviceConnection::admit(const ConnectedHandheld& found, const std::function<bool()>& keepAlive) {
    std::unique_lock lock(handheldMutex);
    accepted = false;
    const auto handheld = toHandheld(found);
    if (expected.key.isEmpty() || handheld.key == expected.key) return true;
    connected = handheld;
    answer.reset();
    ++question;
    questionOpen = true;
    while (!answer && !stopping) {
        lock.unlock();
        const bool alive = keepAlive();
        lock.lock();
        if (!alive) {
            answer = false;
            break;
        }
        handheldAnswered.wait_for(lock, std::chrono::milliseconds(100), [this] { return answer || stopping; });
    }
    questionOpen = false;
    accepted = !stopping && answer.value_or(false);
    return accepted;
}

void DeviceConnection::assigned(const ConnectedHandheld& found) {
    std::lock_guard lock(handheldMutex);
    // One serial session can take several HotSyncs, so the next one is checked against this handheld.
    expected = current = toHandheld(found);
    problem.clear();
    behind = false;
    replaced |= accepted;
}

void DeviceConnection::answerHandheld(bool use) {
    {
        std::lock_guard lock(handheldMutex);
        if (!questionOpen || question != shownQuestion || answer) return;
        answer = use;
    }
    handheldAnswered.notify_all();
}

Handheld DeviceConnection::handheld() const {
    std::lock_guard lock(handheldMutex);
    return current;
}

QString DeviceConnection::leftOut() const {
    std::lock_guard lock(handheldMutex);
    return problem;
}

bool DeviceConnection::upToDate() const {
    std::lock_guard lock(handheldMutex);
    return !behind;
}

// Passes the engine thread's question and result on to the UI.
void DeviceConnection::reportHandheld() {
    std::unique_lock lock(handheldMutex);
    const auto open = questionOpen && !answer ? question : 0;
    const bool changed = open != shownQuestion, wasShown = shownQuestion;
    shownQuestion = open;
    const auto wanted = expected, found = connected, chosen = current;
    const bool chose = std::exchange(replaced, false);
    lock.unlock();
    if (changed && wasShown) emit handheldQuestionClosed();
    if (chose) emit handheldReplaced(chosen);
    if (changed && open) emit handheldQuestion(wanted, found);
}

void DeviceConnection::accept(QTcpServer& server, bool airSync) {
    while (auto* pending = server.nextPendingConnection()) {
        std::unique_ptr<QTcpSocket> socket(pending);
        if (socket->peerAddress() != device) continue;
        socket->setReadBufferSize(SyncPipe::queueBytes);
        if (airSync) {
            const auto open = std::count_if(channels.begin(), channels.end(),
                                            [](const Channel& channel) { return bool(channel.keepAlive); });
            if (open >= airSyncChannels) continue;
            auto pipe = active->AcceptAirSync();
            if (pipe) channels.push_back({socket.release(), pipe.get(), std::move(pipe)});
        } else if (active) {
            if (activeChannels < 2)
                channels.push_back({socket.release(), &active->Pipe(activeChannels++), {}});
        } else if (!palm.Running()) {
            palm.Start(Transport::network);
            channels.push_back({socket.release(), palm.Pipe(), {}});
        }
    }
}

bool DeviceConnection::pump(Channel& channel) {
    auto& io = *channel.io;
    auto& pipe = *channel.pipe;
    std::array<uint8_t, 4096> bytes;
    const auto room = pipe.RoomFromDevice();
    if (room && io.bytesAvailable()) {
        const auto count = io.read(reinterpret_cast<char*>(bytes.data()), std::min(room, bytes.size()));
        if (count < 0) return false;
        if (count) pipe.DeviceToHost(bytes.data(), size_t(count));
    }
    if (auto* socket = qobject_cast<QTcpSocket*>(&io); socket && socket->state() == QAbstractSocket::UnconnectedState) {
        if (io.bytesAvailable()) return true;
        // The rest of an answer stays in the pipe, so the engine doesn't count it as received.
        if (channel.keepAlive && pipe.PendingToDevice()) return false;
        pipe.FinishInput();
        pipe.HostToDevice(bytes.data(), bytes.size());
        return !pipe.Closed();
    }
    if (!io.isOpen()) return false;
#ifdef FRONDLY_SERIAL
    if (auto* serial = qobject_cast<QSerialPort*>(&io); serial && serial->error() == QSerialPort::ResourceError)
        return false;
#endif
    if (io.bytesToWrite() < qint64(SyncPipe::queueBytes)) {
        const auto count = pipe.HostToDevice(bytes.data(), bytes.size());
        if (count && io.write(reinterpret_cast<const char*>(bytes.data()), count) != qint64(count))
            return false;
    }
#ifdef FRONDLY_SERIAL
    if (auto* serial = qobject_cast<QSerialPort*>(&io)) palm.FollowRate(*serial);
#endif
    return !pipe.Closed() || pipe.PendingToDevice() || io.bytesToWrite();
}

void DeviceConnection::poll() {
    while (wakeup.hasPendingDatagrams()) {
        const auto datagram = wakeup.receiveDatagram(1024);
        auto payload = datagram.data();
        if (mode == Mode::palmNetwork && datagram.senderAddress() == device && payload.size() >= 4 &&
            (payload.startsWith(QByteArray::fromHex("fade")) || payload.startsWith(QByteArray::fromHex("defa"))) &&
            payload.at(2) == 1) {
            payload[2] = 2;
            wakeup.writeDatagram(datagram.makeReply(payload));
        }
    }
    accept(listener, false);
    if (active) accept(airListener, true);

    bool lost = false;
    for (auto it = channels.begin(); it != channels.end();) {
        if (pump(*it)) {
            ++it;
            continue;
        }
        lost |= !it->keepAlive && !it->pipe->Closed() && !(palm.Running() && palm.Finished());
        it->pipe->Close();
        delete it->io;
        it = channels.erase(it);
    }

    auto* manager = &SyncManager::Get();
    const auto status = manager->Status();
    if (lost) {
        // A sync can have finished since the last look. Stopping a serial port clears its state.
        if (active || palm.Running()) emit statusChanged(QString::fromStdString(status.Describe()));
        stop();
        emit statusChanged(tr("The handheld disconnected."));
        return;
    }
    reportHandheld();
    // The stage stays in the status when a session ends at the question.
    if (active && status.state == SyncStatus::State::syncing && status.stage == "partnership-question" && !asked) {
        asked = true;
        emit partnershipRequested();
    }
    if (active || palm.Running())
        emit statusChanged(QString::fromStdString(status.Describe()));
    // Only the engine uses the lock until the link is kept, so this doesn't wait.
    if (access && !linkKept && access->WithClient([](RapiAccess::State state, FrondRapi*) { return state == RapiAccess::State::ready; }))
        keepLink();
    const bool drained = std::all_of(channels.begin(), channels.end(), [](const Channel& channel) {
        return !channel.pipe->PendingToDevice() && !channel.io->bytesToWrite();
    });
    if (drained && ((active && !active->Running()) || (palm.Running() && palm.Finished())))
        stop();
}
