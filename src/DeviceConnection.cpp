#include "DeviceConnection.h"
#include "PortableProfile.h"
#include "HandheldCheck.h"
#include "PalmNetwork.h"
#include "PortAccess.h"
#include "Wipe.h"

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
#ifdef FRONDLY_PALM_USB
#include "PalmUsb.h"
#endif

using namespace frondSync;

namespace {
constexpr quint16 palmWakeupPort = 14237;
constexpr quint16 palmPort = 14238;
constexpr quint16 activeSyncWakeupPort = 5679;
constexpr quint16 airSyncPort = 26675;
constexpr int airSyncChannels = 6;
constexpr int pollMs = 10;
constexpr int pocketPcTries = 3;

Handheld toHandheld(const ConnectedHandheld& connected) {
    return {QString::fromStdString(connected.deviceKey), handheldName(connected.name), QString::fromStdString(connected.model)};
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
    timer.setInterval(pollMs);
    connect(&timer, &QTimer::timeout, this, &DeviceConnection::poll);
}

DeviceConnection::~DeviceConnection() {
    stop();
}

QString DeviceConnection::start(Mode next, const SyncTarget& target, const QString& serialPort,
                                const QHostAddress& host, const QHostAddress& peer, PollenAddress bridge) {
    if (isOpen()) return tr("A connection is already open.");
    if (target.restorePalm != !target.backup.restore.folder.empty() ||
        (target.restorePalm && (target.readOnly || usesActiveSync(next))))
        return tr("Choose a Palm and start a separate restore.");
    if (target.backup.browser && (target.readOnly || target.restorePalm))
        return tr("Open storage in a separate connection.");
    const bool isolated = target.readOnly || target.restorePalm || target.backup.browser;
    if (!isolated && target.profile.isEmpty()) return tr("Select a sync profile.");
    mode = next;
    if (isolated) keepOpen = false;
    device = peer;
    auto& manager = SyncManager::Get();
    auto options = manager.Options();
    if (!isolated && target.profileId && portable::paused(QString::fromStdString(manager.Root()), target.profileId))
        return tr("Review the imported profile in Personal data, Profile tools before syncing.");
    options.profile = target.profile.toStdString();
    options.askPartnership = !isolated && usesActiveSync(mode);
    options.sendMemos = legacy(mode) ? std::optional(target.sendMemos) : std::nullopt;
    manager.Configure(options);
    {
        std::lock_guard lock(handheldMutex);
        expected = target.expected;
        checkFirst = target.coordinated || (infrared(mode) && !isolated);
        current = {};
        problem.clear();
        behind = false;
        questionOpen = stopping = accepted = replaced = unlockWaiting = false;
        forgetPassword();
    }
    cancelledPassword = false;
    HandheldCheck check{target.profileId, target.profilePcId,
        [this](const ConnectedHandheld& handheld, const std::function<bool()>& keepAlive) { return admit(handheld, keepAlive); },
        [this](const ConnectedHandheld& handheld) { assigned(handheld); },
        [this](const std::string& text, bool backupOnly) {
            std::lock_guard lock(handheldMutex);
            behind |= !backupOnly;
            if (!problem.isEmpty()) problem += '\n';
            problem += QString::fromStdString(text);
        }};
    if (isolated) check.rescue = [this](const auto& inventory, const auto& alive) {
        return chooseRescue(inventory, alive);
    };
    if (!isolated && target.includePrivate && !target.expected.key.isEmpty()) {
        check.includePrivate = [this, key = target.expected.key] {
            std::lock_guard lock(handheldMutex);
            return !accepted && !replaced && current.key == key;
        };
    }
    check.backup = target.backup;
    check.backup.infrared = infrared(mode);
    if (!isolated && !target.rulesId.empty()) {
        check.rules = std::make_shared<frondSync::SyncRules>();
        check.rules->coordinated = target.coordinated;
        check.rules->previewAll = target.previewAll;
        check.rules->scope = "frondly-rules:" + target.rulesId;
        check.rules->ask = [this, rules = check.rules.get()](const auto& text, int choices) {
            return chooseRescue(text, [rules] { return !rules->keepAlive || rules->keepAlive(); }, false, choices);
        };
    }
    if (target.restorePalm)
        check.backup.restore.confirm = [this](const auto& text, const auto& alive) {
            return chooseRescue(text, alive, true);
        };
    SetHandheldCheck(std::move(check));

    if (infrared(mode)) {
#ifndef FRONDLY_POCKET_PC
        if (mode != Mode::palmIr) return tr("Infrared ActiveSync needs a build with libslirp.");
#endif
        auto port = std::make_unique<PollenLink>();
        if (auto error = port->open(mode == Mode::palmIr,serialPort,std::move(bridge)); !error.isEmpty())
            return error;
        pollenPort = std::move(port);
        infraredSyncs = manager.Status().syncs;
        infraredClosing.invalidate();
        keepOpen = false;
    } else if (mode == Mode::palmSerial) {
#ifdef FRONDLY_SERIAL
        auto serial = std::make_unique<QSerialPort>(serialPort);
        serial->setReadBufferSize(SyncPipe::queueBytes);
        if (!serial->setBaudRate(QSerialPort::Baud9600) || !serial->open(QIODevice::ReadWrite)) {
#ifdef Q_OS_LINUX
            // Qt has the same error for a port that is in use.
            if (serial->error() == QSerialPort::PermissionError) {
                const auto path = serialPort.startsWith('/') ? serialPort : "/dev/" + serialPort;
                const auto access = portAccess(path);
                return access.allowed ? portBusy(path) : portDenied(path, access);
            }
#endif
            return tr("Could not open %1: %2").arg(serialPort, serial->errorString());
        }
        const auto maxRate = highestSerialRate(*serial);
        if (!maxRate) return tr("Could not open %1: %2").arg(serialPort, serial->errorString());
        palm.Start(Transport::serial, maxRate);
        channels.push_back({serial.release(), palm.Pipe(), {}});
#else
        Q_UNUSED(serialPort);
        return tr("Serial support requires Qt Serial Port.");
#endif
    } else if (mode == Mode::palmUsb) {
#ifdef FRONDLY_PALM_USB
        usb = std::make_unique<PalmUsb>([ports = usbPorts, serialPort] {
            auto found = ports ? ports() : palmUsbPorts();
            if (!serialPort.isEmpty())
                found.removeIf([&](const PalmUsbPort& port) { return port.socket() != serialPort; });
            return found;
        });
        shownUsbProblem.clear();
        // Held until stop, so a result stays in the status after its port is gone.
        SyncManager::Get().EndpointOpened(Transport::usb);
        timer.setInterval(0);
#else
        return tr("HotSync over a USB cable needs Linux and Qt Serial Port.");
#endif
    } else if (usesPocketPcCable(mode)) {
        const bool newer = mode == Mode::windowsMobileUsb;
#ifdef FRONDLY_POCKET_PC
        cableKind = otherKind ? *otherKind : handheldKind(newer);
        pocketPcReopen = pocketPcOpen ? pocketPcOpen
            : [serialPort, newer](const PocketPcStop& stop) { return openPocketPc(serialPort, newer, stop); };
        unreadyLinks = 0;
        reopened = false;
        startPocketPc(pocketPcReopen);
#else
        return newer ? tr("Windows Mobile on a USB cable needs Linux and a Frondly built with libslirp.")
                     : tr("Older Pocket PCs need Linux and a Frondly built with libslirp.");
#endif
    } else {
        if (host.protocol() != QAbstractSocket::IPv4Protocol || host == QHostAddress::AnyIPv4 || host.isMulticast() || host == QHostAddress::Broadcast ||
            peer.protocol() != QAbstractSocket::IPv4Protocol || peer == QHostAddress::AnyIPv4 ||
            peer.isMulticast() || peer == QHostAddress::Broadcast)
            return tr("Enter the computer and handheld IPv4 addresses.");

        const quint16 port = mode == Mode::palmNetwork ? palmPort : activeSyncPort;
        if (!listener.listen(host, port))
            return listenProblem(port, listener.serverError(), listener.errorString(), setcapProgram());
        QString error;
        if (mode == Mode::palmNetwork) {
            if (!wakeup.bind(host, palmWakeupPort, QAbstractSocket::DontShareAddress))
                error = listenProblem(palmWakeupPort, wakeup.error(), wakeup.errorString(), setcapProgram());
            else SetPalmNetworkHostAddress(host.toIPv4Address());
        } else {
            if (!airListener.listen(host, airSyncPort))
                error = listenProblem(airSyncPort, airListener.serverError(), airListener.errorString(), setcapProgram());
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
            active = std::make_shared<ActiveSyncSession>();
            if (keepOpen) {
                access = std::make_shared<RapiAccess>();
                active->SetRapiAccess(access);
            }
            startSession();
        }
    }
    if (mode != Mode::palmUsb) timer.setInterval(infrared(mode) ? 4 : pollMs);
    timer.start();
    emit statusChanged(tr("Waiting for the handheld…"));
    return {};
}

std::string DeviceConnection::chooseRescue(const std::string& inventory, const std::function<bool()>& alive, bool restore, int choices) {
    std::unique_lock lock(handheldMutex);
    if (stopping) return {};
    rescueParent.reset();
    const auto id = ++rescueId;
    QMetaObject::invokeMethod(this, [this, id, restore, choices, text = QString::fromStdString(inventory)] {
        {
            std::lock_guard lock(handheldMutex);
            if (stopping || id != rescueId) return;
        }
        if (choices) emit rulePreview(id, text, choices);
        else if (restore) emit restorePreview(id, text);
        else emit rescuePreview(id, text);
    }, Qt::QueuedConnection);
    while (!handheldAnswered.wait_for(lock, std::chrono::seconds(3), [&] { return stopping || rescueParent.has_value(); })) {
        lock.unlock();
        const bool connected = alive();
        lock.lock();
        if (!connected) return {};
    }
    return stopping ? std::string{} : rescueParent->toStdString();
}

void DeviceConnection::answerRescue(quint64 id, const QString& parent) {
    std::lock_guard lock(handheldMutex);
    if (id != rescueId || stopping || rescueParent) return;
    rescueParent = parent;
    handheldAnswered.notify_all();
}

void DeviceConnection::stop() {
    if (stopper) {
        finishStop();
        return;
    }
    const bool running = timer.isActive();
    closeLink();
    palm.Stop();
    endUsb();
    endPocketPc();
    endSession();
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
#ifdef FRONDLY_POCKET_PC
        if (pocketPc) {
            // Hanging up lets the handheld take the next connection sooner.
            active->GiveUp("Sync cancelled.");
            active->Stop();
            // Between two tries the session has already ended with its own message.
            if (active->RapiUnavailable() || pocketPc->unanswered()) SyncManager::Get().Update([](SyncStatus& status) { status.message = "Sync cancelled."; });
            return pocketPc->finish();
        }
#endif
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
    endUsb();
    endPocketPc();
    endSession();
    SetHandheldCheck({});
    reportHandheld();
    emit stopped();
}

void DeviceConnection::endUsb() {
#ifdef FRONDLY_PALM_USB
    if (usb) SyncManager::Get().EndpointClosed(Transport::usb);
    usb.reset();
#endif
}

void DeviceConnection::startSession() {
    active->SetAskPassword([this](const auto& question, const auto& ended) { return askPassword(question, ended); });
    active->SetUnlockWait([this](bool waiting) {
        std::lock_guard lock(handheldMutex);
        unlockWaiting = waiting;
    });
    active->Start();
}

void DeviceConnection::endSession() {
    if (!active) return;
    active->Stop();
    cancelledPassword |= active->PasswordCancelled();
    active.reset();
}

#ifdef FRONDLY_POCKET_PC
void DeviceConnection::startPocketPc(PocketPcOpen open) {
    {
        std::lock_guard lock(handheldMutex);
        // A newer handheld answers later after each wrong one, so it never gets one without asking.
        if (mode != Mode::pocketPc) forgetPassword();
        passwordReusable = password.has_value();
        admitted = false;
    }
    asked = false;
    active = cableKind.session();
    if (keepOpen && mode == Mode::windowsMobileUsb) {
        access = std::make_shared<RapiAccess>();
        active->SetRapiAccess(access);
    }
    startSession();
    if (pocketPc) afterCut = pocketPc->wasCut();
    auto kind = cableKind;
    if (afterCut) kind.greetingMs = std::max(kind.greetingMs, kind.cutGreetingMs);
    pocketPc = std::make_unique<PocketPcLink>(active, kind, std::move(open));
}
#endif

void DeviceConnection::endPocketPc() {
#ifdef FRONDLY_POCKET_PC
    if (pocketPc && active) {
        active->GiveUp("Sync cancelled.");
        // The link's thread can still have it.
        active->Stop();
    }
    if (pocketPc) afterCut = pocketPc->wasCut();
    pocketPc.reset();
#endif
}

bool DeviceConnection::hangsUp() const {
#ifdef FRONDLY_POCKET_PC
    return pocketPc && !pocketPc->finished();
#else
    return false;
#endif
}

#ifdef FRONDLY_PALM_USB
void DeviceConnection::setUsbPorts(PalmUsbPorts ports) {
    usbPorts = std::move(ports);
}
#endif

QString DeviceConnection::usbProblem() const {
#ifdef FRONDLY_PALM_USB
    if (usb) return usb->problem();
#endif
    return {};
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
    return status.state == SyncStatus::State::syncing && status.stage != "connecting" && status.stage != "unlock" &&
           !(mode == Mode::pocketPc && status.stage == "waiting");
}

void DeviceConnection::closeLink() {
#ifdef FRONDLY_PALM_USB
    const bool cut = usb && palm.Running() && SyncManager::Get().Status().state == SyncStatus::State::syncing;
#endif
    timer.stop();
    linkKept = false;
    access.reset();
    {
        std::lock_guard lock(handheldMutex);
        stopping = true;
        ++rescueId;
        forgetPassword();
    }
    handheldAnswered.notify_all();
    if (std::exchange(shownPassword, 0)) emit passwordQuestionClosed();
    if (std::exchange(shownUnlock, false)) emit unlockWaitEnded();
    for (auto* server : {&listener, &airListener}) {
        server->close();
        while (server->hasPendingConnections()) delete server->nextPendingConnection();
    }
    wakeup.close();
    if (infraredCe) infraredCe->Lost();
    infraredCe.reset();
    pollenPort.reset();
    for (const auto& channel : channels) {
        channel.pipe->Close();
        delete channel.io;
    }
#ifdef FRONDLY_PALM_USB
    if (usb) {
        if (palm.Running()) palm.Pipe()->Close();
        // The end of a finished sync still has to reach the Palm.
        usb->close(cut);
    }
#endif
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
    admitted = true;
    accepted = false;
    const auto handheld = toHandheld(found);
    // Two handhelds with one ID can still be different models. The name can be changed on the handheld.
    const bool sameModel = expected.model.isEmpty() || handheld.model.isEmpty() || handheld.model == expected.model;
    if (expected.key.isEmpty() ? !checkFirst && !usesPocketPcCable(mode) : handheld.key == expected.key && sameModel) return true;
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
    auto handheld = toHandheld(found);
    if (handheld.model.isEmpty() && handheld.key == expected.key) handheld.model = expected.model;
    expected = current = handheld;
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

void DeviceConnection::forgetPassword() {
    if (password) Wipe(password->data(), password->size() * sizeof(char16_t));
    password.reset();
}

// On the session's thread. Returns nothing before the session has ended only if the user cancelled.
std::optional<std::u16string> DeviceConnection::askPassword(const ActiveSyncSession::PasswordQuestion& asked,
                                                            const std::function<bool()>& ended) {
    const auto text = [](const std::vector<uint16_t>& letters) {
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(letters.data()),
                                  std::find(letters.begin(), letters.end(), 0) - letters.begin());
    };
    // The only thing returned, so the compiler makes it in place and leaves no copy behind.
    std::optional<std::u16string> given;
    std::unique_lock lock(handheldMutex);
    // Once a session, so a wrong answer is never sent twice.
    if (std::exchange(passwordReusable, false) && !asked.wrongTries && password) {
        given = password;
        return given;
    }
    forgetPassword();
    passwordName = text(asked.name).trimmed();
    if (passwordName.isEmpty()) passwordName = text(asked.model).trimmed();
    passwordTries = asked.wrongTries;
    passwordAnswered = false;
    passwordOpen = true;
    ++passwordNumber;
    // A stop ends the session a moment later, so its own message stands.
    const auto answered = [this] { return passwordAnswered && !stopping; };
    while (!answered()) {
        lock.unlock();
        const bool over = ended();
        lock.lock();
        if (over) break;
        handheldAnswered.wait_for(lock, std::chrono::milliseconds(100), answered);
    }
    passwordOpen = false;
    given = password;
    // Only the automatic tries of an older Pocket PC use it again.
    if (mode != Mode::pocketPc) forgetPassword();
    return given;
}

void DeviceConnection::answerPassword(QString& text) {
    {
        std::lock_guard lock(handheldMutex);
        if (passwordOpen && passwordNumber == shownPassword && !passwordAnswered && !stopping) {
            if (!text.isEmpty()) password.emplace(reinterpret_cast<const char16_t*>(text.utf16()), size_t(text.size()));
            passwordAnswered = true;
        }
    }
    Wipe(text.data(), size_t(text.size()) * sizeof(QChar));
    text.clear();
    handheldAnswered.notify_all();
}

void DeviceConnection::cancelUnlock() {
    if (!shownUnlock) return;
    cancelledPassword = true;
    active->GiveUp("Sync cancelled.");
    requestStop();
}

bool DeviceConnection::passwordCancelled() const {
    return cancelledPassword || (active && active->PasswordCancelled());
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
    const auto openPassword = passwordOpen && !passwordAnswered && !stopping ? passwordNumber : 0;
    const bool passwordChanged = openPassword != shownPassword;
    shownPassword = openPassword;
    const auto name = passwordName;
    const auto wrongTries = passwordTries;
    const bool unlocking = unlockWaiting && !stopping;
    const bool unlockChanged = unlocking != std::exchange(shownUnlock, unlocking);
    lock.unlock();
    if (changed && wasShown) emit handheldQuestionClosed();
    if (chose) emit handheldReplaced(chosen);
    if (changed && open) emit handheldQuestion(wanted, found);
    if (passwordChanged && !openPassword) emit passwordQuestionClosed();
    if (passwordChanged && openPassword) emit passwordQuestion(name, wrongTries);
    if (unlockChanged && unlocking) emit unlockWaitStarted();
    if (unlockChanged && !unlocking) emit unlockWaitEnded();
}

bool DeviceConnection::accept(QTcpServer& server, bool airSync) {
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
            if (!active->Running()) continue;
            // It opens its second one when it's asked to, and never a third.
            if (activeChannels == 2 || (activeChannels && !active->rapiExpected)) return false;
            channels.push_back({socket.release(), &active->Pipe(activeChannels++), {}});
        } else if (!palm.Running()) {
            // Bound unacknowledged writes even if the TX stops answering TCP during a backup.
#ifdef Q_OS_LINUX
            const int timeout = 25000;
            setsockopt(int(socket->socketDescriptor()), IPPROTO_TCP, TCP_USER_TIMEOUT, &timeout, sizeof(timeout));
#endif
            palm.Start(Transport::network);
            channels.push_back({socket.release(), palm.Pipe(), {}});
        }
    }
    return true;
}

bool DeviceConnection::pump(Channel& channel) {
    auto& io = *channel.io;
    auto& pipe = *channel.pipe;
    std::array<uint8_t, 4096> bytes;
    bool secret = false;  // part of a password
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
        pipe.HostToDevice(bytes.data(), bytes.size(), &secret);
        if (secret) Wipe(bytes.data(), bytes.size());
        return !pipe.Closed();
    }
    if (!io.isOpen()) return false;
#ifdef FRONDLY_SERIAL
    if (auto* serial = qobject_cast<QSerialPort*>(&io); serial && serial->error() == QSerialPort::ResourceError)
        return false;
#endif
    if (io.bytesToWrite() < qint64(SyncPipe::queueBytes)) {
        const auto count = pipe.HostToDevice(bytes.data(), bytes.size(), &secret);
        const bool written = !count || io.write(reinterpret_cast<const char*>(bytes.data()), count) == qint64(count);
        if (secret) Wipe(bytes.data(), bytes.size());
        if (!written) return false;
    }
#ifdef FRONDLY_SERIAL
    if (auto* serial = qobject_cast<QSerialPort*>(&io)) palm.FollowRate(*serial);
#endif
    return !pipe.Closed() || pipe.PendingToDevice() || io.bytesToWrite();
}

#ifdef FRONDLY_PALM_USB
// Moves what is waiting each way. False once the Palm is gone.
bool DeviceConnection::pumpUsb() {
    auto& pipe = *palm.Pipe();
    while (const auto room = pipe.RoomFromDevice()) {
        const auto bytes = usb->read(room);
        if (bytes.isEmpty()) break;
        pipe.DeviceToHost(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
    }
    if (usb->gone()) return false;
    if (usb->sending()) return true;
    std::array<uint8_t, 4096> bytes;
    if (const auto count = pipe.HostToDevice(bytes.data(), bytes.size()))
        usb->write({reinterpret_cast<const char*>(bytes.data()), qsizetype(count)});
    return true;
}
#endif

// A Palm on the USB cable gets a new port for each HotSync. The port going away ends that HotSync, and the engine
// says whether it had finished.
void DeviceConnection::pollUsb() {
#ifdef FRONDLY_PALM_USB
    if (!palm.Running()) {
        if (usb->look()) {
            palm.Start(Transport::usb);
            usb->notify([this] { pumpUsb(); });
        }
        if (const auto problem = usb->problem(); problem != std::exchange(shownUsbProblem, problem))
            emit statusChanged(problem.isEmpty() ? tr("Waiting for the handheld…") : problem);
    } else {
        const bool finished = palm.Finished();
        if (!palm.Pipe()->Closed() && (finished || !pumpUsb())) {
            palm.Pipe()->Close();
            usb->close(!finished);
        }
        reportHandheld();
        emit statusChanged(QString::fromStdString(SyncManager::Get().Status().Describe()));
        // A slot can have stopped it.
        if (finished && timer.isActive()) palm.Stop();
    }
    if (usb) timer.setInterval(palm.Running() ? pollMs : usb->interval());
#endif
}

void DeviceConnection::handheldLeft() {
    // A sync can have finished since the last look. Stopping a serial port clears its state.
    if (active || palm.Running()) emit statusChanged(QString::fromStdString(SyncManager::Get().Status().Describe()));
    stop();
    emit statusChanged(tr("The handheld disconnected."));
}

bool DeviceConnection::pollInfrared() {
    auto& port = *pollenPort;
    if (!port.poll()) {
        auto reason = port.problem();
        stop();
        emit statusChanged(reason);
        return false;
    }
    if (!port.linked()) {
        emit statusChanged(port.status());
        return false;
    }
    if (port.ended() && port.drained() && !palm.Running() && !active) {
        handheldLeft();
        return false;
    }
    std::array<uint8_t,4096> buffer;
    if (mode == Mode::palmIr) {
        if (!palm.Running()) palm.Start(Transport::infrared);
        auto& pipe = *palm.Pipe();
        const auto bytes = port.take(qsizetype(pipe.RoomFromDevice()));
        if (!bytes.isEmpty()) pipe.DeviceToHost(reinterpret_cast<const uint8_t*>(bytes.constData()), size_t(bytes.size()));
        if (port.ended() && port.drained()) pipe.FinishInput();
        if (auto room = port.room()) {
            auto n = pipe.HostToDevice(buffer.data(),size_t(room));
            if (n && !port.send(buffer.data(),n)) return false;
        }
    }
#ifdef FRONDLY_POCKET_PC
    else {
        if (!active) {
            const bool newer = mode == Mode::windowsMobileIr;
            active = handheldKind(newer).session();
            startSession();
            infraredCe = infraredLink(newer,active);
        }
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        const auto bytes = port.take(4096);
        if (!bytes.isEmpty()) infraredCe->FromDevice(reinterpret_cast<const uint8_t*>(bytes.constData()),size_t(bytes.size()),now);
        infraredCe->Service(now);
        if (auto room = port.room()) {
            const auto n = infraredCe->ToDevice(buffer.data(),size_t(room),now);
            if (n) {
                const bool sent = port.send(buffer.data(),n);
                Wipe(buffer.data(),n);
                if (!sent) return false;
            }
        }
    }
#endif
    const auto status = SyncManager::Get().Status();
    const bool finished = status.syncs > infraredSyncs &&
        (status.state == SyncStatus::State::done || status.state == SyncStatus::State::failed);
    if (port.ended() || finished) {
        if (!infraredClosing.isValid()) infraredClosing.start();
        const bool ceDone = !infraredCe || infraredCe->GetState() == ::HandheldLink::State::closed;
        if (finished && port.drained() && (port.ended() || ceDone)) {
            reportHandheld();
            emit statusChanged(QString::fromStdString(status.Describe()));
            if (timer.isActive()) stop();
            return false;
        }
        if (infraredClosing.hasExpired(port.ended() ? 1000 : 6000)) {
            handheldLeft();
            return false;
        }
    }
    return true;
}

void DeviceConnection::poll() {
    if (pollenPort && !pollInfrared()) return;
    if (mode == Mode::palmUsb) return pollUsb();
    // Leave time for cancellation and the transfer even on a busy discovery port.
    for (int left = 32; left && wakeup.state() == QAbstractSocket::BoundState && wakeup.hasPendingDatagrams(); --left) {
        const auto datagram = wakeup.receiveDatagram(1024);
        auto payload = datagram.data();
        if (mode == Mode::palmNetwork && datagram.senderAddress() == device && payload.size() >= 4 &&
            (payload.startsWith(QByteArray::fromHex("fade")) || payload.startsWith(QByteArray::fromHex("defa"))) &&
            payload.at(2) == 1) {
            payload[2] = 2;
            wakeup.writeDatagram(datagram.makeReply(payload));
        }
    }
    if (!accept(listener, false)) return handheldLeft();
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
    if (lost) return handheldLeft();
    reportHandheld();
#ifdef FRONDLY_POCKET_PC
    if (pocketPc && status.state == SyncStatus::State::failed && !active->PasswordCancelled()) {
        // It may be starting over, which the link knows once it has closed.
        if (hangsUp() || active->Running()) return;
        // Port 990 stays away for the rest of a link, and usually answers on the next one.
        const bool unready = active->RapiUnavailable(), restarted = pocketPc->restarted();
        unreadyLinks = unready ? unreadyLinks + 1 : 0;
        const bool reopen = pocketPc->unanswered() && !pocketPc->woken() && !std::exchange(reopened, true);
        if (unready ? unreadyLinks < pocketPcTries : restarted || reopen) {
            active->Stop();
            {
                // Only an answer the handheld took is used again. After port 990 has connected it's sent there too,
                // and admitted says that went well.
                const auto port = active->rapiPort.load();
                std::lock_guard lock(handheldMutex);
                if (port == ActiveSyncSession::RapiPort::idle || (port == ActiveSyncSession::RapiPort::connected && !admitted))
                    forgetPassword();
            }
            if (restarted) startPocketPc([files = pocketPc->takePort()](const PocketPcStop&) { return files; });
            else startPocketPc(pocketPcReopen);
            return;
        }
    }
#endif
    if (active && status.state != SyncStatus::State::syncing) {
        std::lock_guard lock(handheldMutex);
        forgetPassword();
    }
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
    if (!pollenPort && drained && ((active && !active->Running() && !hangsUp()) || (palm.Running() && palm.Finished())))
        stop();
}
