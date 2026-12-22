#include <functional>
#include <memory>
#include <optional>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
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
#include "PalmSimulator.h"
#include "sync/SyncStore.h"

namespace {

bool until(const std::function<bool()>& done, int timeoutMs = 3000) {
    QElapsedTimer deadline;
    deadline.start();
    while (!done() && deadline.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return done();
}

bool palmNetwork() {
    DeviceConnection connection;
    const QHostAddress host(QStringLiteral("127.0.0.1"));
    const QHostAddress peer(QStringLiteral("127.0.0.1"));
    const auto error = connection.start(DeviceConnection::Mode::palmNetwork, {"Test"}, {}, host, peer);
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
    const auto error = connection.start(DeviceConnection::Mode::activeSync, {"Mobile Test"}, {}, host, host);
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

#define CHECK(condition) \
    if (!(condition)) { \
        qCritical("%s:%d: %s", __func__, __LINE__, #condition); \
        return false; \
    }

using frondSync::SyncStatus;

const QHostAddress local(QStringLiteral("127.0.0.1"));

// A profile, and everything the library and the profile have stored.
struct TestProfile {
    frondSync::ProfileInfo info;
    uint32_t pcId{0};
    QString folder;

    explicit TestProfile(const std::string& name) {
        std::string error;
        frondSync::SyncLibrary library;
        frondSync::SyncProfile profile;
        if (!library.Open(root(), error) || !library.CreateProfile(name, info, error) ||
            !profile.Open(library.ProfilePath(info), error)) qFatal("%s", error.c_str());
        folder = QString::fromStdString(library.ProfilePath(info));
        pcId = profile.PcId();
    }
    static std::string root() { return frondSync::SyncManager::Get().Root(); }
    SyncTarget target(const Handheld& expected = {}) const {
        return {QString::fromStdString(info.name), info.id, pcId, expected};
    }
    std::vector<frondSync::Assignment> assignments() const {
        std::string error;
        frondSync::SyncLibrary library;
        library.Open(root(), error);
        auto all = library.Assignments();
        all.erase(std::remove_if(all.begin(), all.end(), [&](const auto& item) { return item.profileId != info.id; }), all.end());
        return all;
    }
    QByteArray stored() const {
        QByteArray all;
        for (const auto& name : {QString::fromStdString(root()) + "/profiles.db", folder + "/profile.db"})
            for (const auto* suffix : {"", "-wal"}) {
                QFile file(name + suffix);
                if (file.open(QIODevice::ReadOnly)) all += file.readAll();
                all += '|';
            }
        return all;
    }
};

struct Session {
    DeviceConnection connection{19990};
    int questions{0}, closed{0};
    bool stopped{false};
    std::optional<Handheld> replaced;
    Handheld expected, connected;

    Session() {
        QObject::connect(&connection, &DeviceConnection::stopped, [this] { stopped = true; });
        QObject::connect(&connection, &DeviceConnection::handheldQuestionClosed, [this] { ++closed; });
        QObject::connect(&connection, &DeviceConnection::handheldReplaced, [this](const Handheld& found) { replaced = found; });
        QObject::connect(&connection, &DeviceConnection::handheldQuestion, [this](const Handheld& wanted, const Handheld& found) {
            ++questions;
            expected = wanted;
            connected = found;
        });
    }
    bool listen(const SyncTarget& target) {
        const auto error = connection.start(DeviceConnection::Mode::palmNetwork, target, {}, local, local);
        if (!error.isEmpty()) qCritical().noquote() << error;
        return error.isEmpty();
    }
};

struct NetworkPalm : PalmSimulator {
    QTcpSocket socket;
    NetworkPalm(uint32_t id, const std::string& name) : PalmSimulator(id, name, false) {
        send = [this](const QByteArray& bytes) { socket.write(bytes); };
        QObject::connect(&socket, &QTcpSocket::connected, [this] { start(); });
        QObject::connect(&socket, &QTcpSocket::readyRead, [this] { receive(socket.readAll()); });
        socket.connectToHost(local, 14238);
    }
};

SyncStatus status() { return frondSync::SyncManager::Get().Status(); }
bool succeeded() { return status().state == SyncStatus::State::done; }
bool failed() { return status().state == SyncStatus::State::failed; }

const Handheld dan{"palm:00001234:Dan", "Dan"};

bool firstSync() {
    TestProfile profile("First");
    Session session;
    CHECK(session.listen(profile.target()));
    NetworkPalm palm(0x1234, "Dan");
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && palm.ended && palm.endStatus == 0);
    CHECK(session.questions == 0 && !session.replaced);
    CHECK(session.connection.handheld().key == dan.key && session.connection.handheld().name == dan.name);

    // The same one again, checked against what the first sync gave.
    session.stopped = false;
    const auto known = session.connection.handheld();
    CHECK(session.listen(profile.target(known)));
    NetworkPalm again(0x1234, "Dan");
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && session.questions == 0 && profile.assignments().size() == 1);

    // A new Palm on a device that has no handheld yet is named without a question.
    TestProfile empty("First new");
    session.stopped = false;
    CHECK(session.listen(empty.target()));
    NetworkPalm fresh(0, "");
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && session.questions == 0 && fresh.userId && fresh.name == "First new");
    CHECK(session.connection.handheld().name == "First new" && session.connection.handheld().key.startsWith("palm:"));
    return true;
}

bool cancelled(uint32_t id, const std::string& name) {
    TestProfile profile("Cancel " + std::to_string(id));
    const auto before = profile.stored();
    Session session;
    CHECK(session.listen(profile.target(dan)));
    NetworkPalm palm(id, name);
    CHECK(until([&] { return session.questions == 1 || session.stopped; }));
    CHECK(session.questions == 1 && session.expected.key == dan.key);
    CHECK(session.connected.key == (id ? QString("palm:00005678:Sam") : QString()));
    CHECK(palm.untouched() && !palm.ended && profile.stored() == before);
    session.connection.answerHandheld(false);
    CHECK(until([&] { return session.stopped; }));
    CHECK(failed() && status().message == "Sync cancelled." && session.closed == 1 && !session.replaced);
    CHECK(palm.untouched() && palm.ended && palm.endStatus && palm.userId == id && palm.name == name);
    CHECK(profile.stored() == before && session.connection.handheld().key.isEmpty());
    return true;
}

bool accepted(uint32_t id, const std::string& name) {
    TestProfile profile("Accept " + std::to_string(id));
    const auto before = profile.stored();
    Session session;
    CHECK(session.listen(profile.target(dan)));
    NetworkPalm palm(id, name);
    CHECK(until([&] { return session.questions == 1 || session.stopped; }));
    CHECK(session.questions == 1);
    // Longer than the keep-alive interval.
    CHECK(until([&] { return palm.count(frondSync::dlpGetSysDateTime) >= 2; }, 8000));
    CHECK(!session.stopped && palm.untouched() && profile.stored() == before);
    session.connection.answerHandheld(true);
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && palm.ended && palm.endStatus == 0 && session.closed == 1);
    CHECK(palm.userId && palm.name == (id ? name : profile.info.name));
    const auto assignments = profile.assignments();
    CHECK(assignments.size() == 1 && assignments[0].userId == palm.userId && assignments[0].userName == palm.name);
    CHECK(session.replaced && session.replaced->key == QString::fromStdString(assignments[0].deviceKey));
    return true;
}

bool stoppedWhileAsking(bool dropLink) {
    TestProfile profile(dropLink ? "Dropped" : "Stopped");
    const auto before = profile.stored();
    QElapsedTimer timer;
    {
        auto session = std::make_unique<Session>();
        CHECK(session->listen(profile.target(dan)));
        NetworkPalm palm(0x5678, "Sam");
        CHECK(until([&] { return session->questions == 1 || session->stopped; }));
        CHECK(session->questions == 1);
        if (dropLink) {
            palm.socket.abort();
            CHECK(until([&] { return session->stopped; }, 6000));
        } else {
            timer.start();
            session->connection.stop();
            CHECK(timer.elapsed() < 1000 && session->stopped);
        }
        CHECK(session->closed == 1);
        session->connection.answerHandheld(true);
        CHECK(palm.untouched() && !session->replaced);

        // Closing the window destroys the connection with the question open.
        session = std::make_unique<Session>();
        CHECK(session->listen(profile.target(dan)));
        NetworkPalm other(0x5678, "Sam");
        CHECK(until([&] { return session->questions == 1; }));
        timer.start();
        session.reset();
        CHECK(timer.elapsed() < 1000 && other.untouched());
    }
    CHECK(profile.stored() == before);
    return true;
}

bool profileChanged() {
    std::string error;
    frondSync::SyncLibrary library;
    CHECK(library.Open(TestProfile::root(), error));
    enum { removed, renamed, remade };
    for (const int change : {removed, renamed, remade}) {
        TestProfile profile("Gone");
        Session session;
        CHECK(session.listen(profile.target()));
        if (change == renamed) CHECK(library.RenameProfile(profile.info.id, "Moved", error));
        if (change != renamed) CHECK(library.DeleteProfile(profile.info.id, error));
        std::optional<TestProfile> next;
        if (change == remade) {
            next.emplace("Gone");
            CHECK(next->info.id == profile.info.id);  // SQLite uses the freed ID again
        }
        const auto count = library.Profiles().size();
        NetworkPalm palm(0x1234, "Dan");
        CHECK(until([&] { return session.stopped; }));
        CHECK(failed() && palm.untouched() && palm.ended);
        const auto message = change == removed ? "The sync profile Gone was deleted."
                           : change == renamed ? "The sync profile Gone was renamed to Moved."
                           : "The sync profile Gone was replaced.";
        CHECK(status().message == message);
        CHECK(library.Profiles().size() == count && library.FindProfile("Gone").has_value() == (change == remade));
        if (change != removed) CHECK(library.DeleteProfile(profile.info.id, error));
    }
    return true;
}

// Windows Mobile as far as RAPI's version call. Nothing after the question is answered but the partnership question.
struct Mobile {
    QTcpSocket control, rapi;
    QByteArray fromDesktop, calls;
    int versions{0}, others{0};

    static QByteArray words(std::initializer_list<uint32_t> values) {
        QByteArray out;
        for (const auto value : values)
            for (int shift = 0; shift < 32; shift += 8) out += char(value >> shift);
        return out;
    }
    Mobile() {
        QObject::connect(&control, &QTcpSocket::connected, [this] { control.write(words({0})); });
        QObject::connect(&control, &QTcpSocket::readyRead, [this] {
            fromDesktop += control.readAll();
            if (fromDesktop == words({3})) {
                fromDesktop.clear();
                QByteArray info = QByteArray(16, '\xab') + words({0, 0, 3}) + QByteArray("S\0a\0m\0\0\0", 8) + QByteArray(20, '\0') +
                                  words({0, 0}) + '\0' + words({0, 0});
                info.resize(std::max<qsizetype>(info.size(), 70), '\0');
                control.write(words({4, uint32_t(info.size())}) + info);
            } else if (fromDesktop == words({5, 4, 1})) {
                rapi.connectToHost(local, 19990);
            }
        });
        QObject::connect(&rapi, &QTcpSocket::connected, [this] { rapi.write(words({1})); });
        QObject::connect(&rapi, &QTcpSocket::readyRead, [this] {
            calls += rapi.readAll();
            while (calls.size() >= 8 && calls.size() >= 4 + uint8_t(calls[0])) {
                ++(calls.mid(4, 4) == words({0x43}) ? versions : others);
                calls.remove(0, 4 + uint8_t(calls[0]));
                rapi.write(words({8, 0, 1}));
            }
        });
        control.connectToHost(local, 19990);
    }
};

bool windowsMobile() {
    TestProfile profile("Pocket");
    const auto before = profile.stored();
    const Handheld saved{"winmo:00112233445566778899aabbccddeeff", "Pocket_PC"};
    const auto guid = "winmo:" + QString("ab").repeated(16);
    for (const bool use : {false, true}) {
        Session session;
        int partnership = 0;
        QObject::connect(&session.connection, &DeviceConnection::partnershipRequested, [&] { ++partnership; });
        CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target(saved), {}, local, local).isEmpty());
        Mobile mobile;
        CHECK(until([&] { return session.questions == 1 || partnership || session.stopped; }));
        CHECK(session.questions == 1 && !partnership);
        CHECK(session.connected.key == guid && session.connected.name == "Sam");
        CHECK(until([&] { return mobile.versions >= 2; }, 5000));  // one to connect, one to keep the link in use
        CHECK(!mobile.others && !session.stopped && profile.stored() == before);
        session.connection.answerHandheld(use);
        if (use) {
            CHECK(until([&] { return partnership == 1; }));
            CHECK(session.replaced && session.replaced->key == guid);
            CHECK(profile.assignments().size() == 1 && profile.assignments()[0].deviceKey == guid.toStdString());
            session.connection.stop();
        } else {
            CHECK(until([&] { return session.stopped; }));
            CHECK(status().message == "Sync cancelled." && !mobile.others && profile.stored() == before);
        }
    }
    // The saved one goes straight to the partnership question, and stopping leaves nothing waiting.
    Session session;
    bool partnership = false;
    QObject::connect(&session.connection, &DeviceConnection::partnershipRequested, [&] { partnership = true; });
    CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target({guid, "Sam"}), {}, local, local).isEmpty());
    Mobile mobile;
    CHECK(until([&] { return partnership; }) && session.questions == 0);
    return true;
}

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
// Two Palms, one after the other, in a cradle that stays open.
bool sharedCradle(int master, const QString& port) {
    TestProfile profile("Cradle");
    Session session;
    CHECK(session.connection.start(DeviceConnection::Mode::palmSerial, profile.target(), port, {}, {}).isEmpty());
    const auto hotSync = [&](PalmSimulator& palm, const std::function<bool()>& done) {
        palm.send = [&](const QByteArray& bytes) { if (write(master, bytes.data(), size_t(bytes.size())) < 0) qCritical("write"); };
        palm.start();
        return until([&] {
            char chunk[256];
            const auto count = read(master, chunk, sizeof(chunk));
            if (count > 0) palm.receive({chunk, qsizetype(count)});
            return done();
        });
    };
    const auto syncs = status().syncs;
    PalmSimulator first(0x1234, "Dan", true), second(0x5678, "Sam", true);
    CHECK(hotSync(first, [&] { return status().syncs == syncs + 1; }));
    CHECK(succeeded() && session.questions == 0 && session.connection.handheld().key == dan.key);
    const auto before = profile.stored();
    CHECK(hotSync(second, [&] { return session.questions || status().syncs > syncs + 1; }));
    CHECK(session.questions == 1 && session.expected.key == dan.key && session.connected.name == "Sam");
    session.connection.answerHandheld(false);
    CHECK(hotSync(second, [&] { return status().syncs == syncs + 2; }));
    CHECK(failed() && second.untouched() && profile.stored() == before && !session.stopped);
    return true;
}

bool palmSerial(int master, const QString& port) {
    DeviceConnection connection;
    const auto error = connection.start(DeviceConnection::Mode::palmSerial, {"Test"}, port, {}, {});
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

bool runPalmSerial(bool (*test)(int, const QString&)) {
    const int master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (master < 0) return false;
    const bool passed = grantpt(master) == 0 && unlockpt(master) == 0 && test(master, QString::fromLocal8Bit(ptsname(master)));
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
    if (!runPalmSerial(palmSerial)) {
        qCritical("Palm serial handshake failed.");
        return 1;
    }
#endif
    int failures = 0;
    const auto run = [&](const char* name, bool passed) {
        qInfo("%s: %s", name, passed ? "passed" : "FAILED");
        failures += !passed;
    };
    run("first sync and same handheld", firstSync());
    run("different handheld, cancel", cancelled(0x5678, "Sam"));
    run("reset Palm, cancel", cancelled(0, ""));
    run("different handheld, accept", accepted(0x5678, "Sam"));
    run("reset Palm, accept", accepted(0, ""));
    run("stop while asking", stoppedWhileAsking(false));
    run("link lost while asking", stoppedWhileAsking(true));
    run("profile changed while listening", profileChanged());
    run("Windows Mobile", windowsMobile());
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
    run("shared cradle", runPalmSerial(sharedCradle));
#endif
    return failures ? 1 : 0;
}
