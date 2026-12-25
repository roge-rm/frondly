#include <atomic>
#include <functional>
#include <memory>
#include <optional>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
#include <dlfcn.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "sync/Link.h"
#endif

#include "DeviceConnection.h"
#include "MobileSimulator.h"
#include "PalmSimulator.h"
#ifdef FRONDLY_POCKET_PC
#include "PocketPcSimulator.h"
#include <signal.h>
#include <sys/wait.h>
#endif
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
#include "PalmUsb.h"
#include "PortAccess.h"
#ifdef FRONDLY_PALM_USB
#include "UsbCable.h"
#endif
#endif
#include "sync/RapiAccess.h"
#include "sync/SyncStore.h"
#include "sync/Wbxml.h"
#include "sync/vendor/sqlite/sqlite3.h"

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
// A pseudoterminal takes every rate, so this stands in for a port that doesn't.
static speed_t fastestRate = B115200;
extern "C" int tcsetattr(int fd, int when, const termios* settings) noexcept {
    static const auto real = reinterpret_cast<int (*)(int, int, const termios*)>(dlsym(RTLD_NEXT, "tcsetattr"));
    if (cfgetospeed(settings) <= fastestRate) return real(fd, when, settings);
    errno = EINVAL;
    return -1;
}
#endif

namespace {

// These only catch a hang. A sync flushes its databases to the disk, which takes seconds on a busy one.
constexpr int hangMs = 30000;
// Less than the 15 seconds and up the engine waits for an answer, where a stop or a lost link has to end that wait.
constexpr int stopMs = 10000;

bool until(const std::function<bool()>& done, int timeoutMs = hangMs) {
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
    return until([&] { return stopped; }, stopMs);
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
    return until([&] { return stopped; }, stopMs);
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

// Keeps an engine from writing to a profile, and so from ending its sync, for up to 5 seconds.
struct HeldProfile {
    sqlite3* db{nullptr};
    bool held{false};
    explicit HeldProfile(const TestProfile& profile) {
        held = sqlite3_open((profile.folder + "/profile.db").toUtf8().constData(), &db) == SQLITE_OK &&
               sqlite3_busy_timeout(db, 5000) == SQLITE_OK &&
               sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
    }
    ~HeldProfile() { sqlite3_close(db); }
    HeldProfile(const HeldProfile&) = delete;
    HeldProfile& operator=(const HeldProfile&) = delete;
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
    CHECK(until([&] { return palm.count(frondSync::dlpGetSysDateTime) >= 2; }));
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
            CHECK(until([&] { return session->stopped; }, stopMs));
        } else {
            timer.start();
            session->connection.stop();
            CHECK(timer.elapsed() < stopMs && session->stopped);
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
        CHECK(timer.elapsed() < stopMs && other.untouched());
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
        MobileSimulator mobile(19990);
        CHECK(until([&] { return session.questions == 1 || partnership || session.stopped; }));
        CHECK(session.questions == 1 && !partnership);
        CHECK(session.connected.key == guid && session.connected.name == "Sam");
        CHECK(until([&] { return mobile.versions >= 2; }));  // one to connect, one to keep the link in use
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
    MobileSimulator mobile(19990);
    CHECK(until([&] { return partnership; }) && session.questions == 0);
    return true;
}

const Handheld mobileHandheld{"winmo:" + QString("ab").repeated(16), "Sam"};

// A whole session as a guest, with and without a problem in the file exchange.
bool mobileSession() {
    for (const bool whole : {true, false}) {
        TestProfile profile(whole ? "Mobile whole" : "Mobile part");
        CHECK(!frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true).empty());
        Session session;
        QObject::connect(&session.connection, &DeviceConnection::partnershipRequested,
                         [] { frondSync::SyncManager::Get().AnswerPartnership(false); });
        CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local).isEmpty());
        CHECK(!session.connection.answered() && !session.connection.syncing());
        MobileSimulator mobile(19990);
        mobile.failFolder = !whole;
        CHECK(until([&] { return session.connection.answered(); }));
        CHECK(until([&] { return session.stopped; }));
        CHECK(succeeded() && mobile.folders == 1 && mobile.lists == (whole ? 1 : 0));
        CHECK(session.connection.handheld().key == mobileHandheld.key);
        const auto leftOut = session.connection.leftOut();
        CHECK(whole ? leftOut.isEmpty() : leftOut.startsWith("File exchange failed: "));
    }
    return true;
}

#ifdef FRONDLY_POCKET_PC
// A write of a multiple of 64 bytes never goes out, nothing is lost and only flags are added.
bool pocketPcWrites() {
    for (const int size : {1, 63, 64, 65, 128, 192, 1000}) {
        for (const bool frame : {false, true}) {
            QByteArray waiting(size, 'x');
            if (frame) waiting.back() = '\x7e';
            const auto all = waiting;
            QByteArray sent;
            while (!waiting.isEmpty()) {
                const auto piece = nextPocketPcWrite(waiting);
                CHECK(!piece.isEmpty() && piece.size() % 64);
                sent += piece;
            }
            CHECK(sent == (frame && size % 64 == 0 ? all + '\x7e' : all));
        }
    }
    QByteArray waiting(128, 'x');
    CHECK(nextPocketPcWrite(waiting).size() == 127 && waiting == "x");
    return true;
}

// Linux's list of USB devices.
struct UsbTree {
    QTemporaryDir folder;
    int number{10};
    bool add(const QString& socket, const QByteArray& serial, const QString& tty, const QByteArray& product = "1016") {
        const auto device = folder.path() + '/' + socket;
        const auto write = [&](const char* name, const QByteArray& text) {
            QFile file(device + '/' + name);
            return file.open(QIODevice::WriteOnly) && file.write(text + '\n') > 0;
        };
        return QDir().mkpath(device + '/' + socket + ":1.0/" + tty) && write("idVendor", "03f0") && write("idProduct", product) &&
               write("busnum", "3") && write("devnum", QByteArray::number(++number)) && write("bConfigurationValue", "1") &&
               (serial.isEmpty() || write("serial", serial));
    }
};

// Two handhelds with one USB ID, whatever numbers their ports get.
bool pocketPcChoice() {
    const QByteArray serial = "00000000-0000-0000-0000-000000000000";
    QString problem;
    for (const bool swapped : {false, true}) {
        UsbTree usb;
        CHECK(usb.add("3-1", serial, swapped ? "ttyUSB1" : "ttyUSB0") && usb.add("3-3.2", {}, swapped ? "ttyUSB0" : "ttyUSB1"));
        CHECK(usb.add("3-4", {}, "ttyUSB2", "2016"));
        const auto ports = pocketPcPorts(usb.folder.path());
        CHECK(ports.size() == 2);
        const auto found = choosePocketPc(ports, {}, problem);
        CHECK(found && !found->newer && found->socket == "3-3.2" && found->path == (swapped ? "/dev/ttyUSB0" : "/dev/ttyUSB1"));
        CHECK(choosePocketPc(ports, "3-3.2", problem));
        // The newer one is never taken, even in the saved port.
        CHECK(!choosePocketPc(ports, "3-1", problem) && !problem.isEmpty());
    }
    UsbTree newer;
    CHECK(newer.add("3-1", serial, "ttyUSB0"));
    CHECK(!choosePocketPc(pocketPcPorts(newer.folder.path()), {}, problem) && problem.contains("newer Windows Mobile"));
    UsbTree two;
    CHECK(two.add("3-1", {}, "ttyUSB0") && two.add("3-2", {}, "ttyUSB1"));
    const auto ports = pocketPcPorts(two.folder.path());
    CHECK(!choosePocketPc(ports, {}, problem) && problem.startsWith("More than one"));
    CHECK(choosePocketPc(ports, "3-2", problem) && choosePocketPc(ports, "3-2", problem)->path == "/dev/ttyUSB1");
    CHECK(!choosePocketPc({}, {}, problem) && problem.startsWith("No older Pocket PC"));
    return true;
}

// A port another program holds, and what to do without permission.
bool pocketPcAccess() {
    QTemporaryDir folder;
    const auto path = folder.path() + "/LCK..ttyUSB0";
    const auto write = [&](const QByteArray& text) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
    };
    CHECK(!lockedByProgram(path));
    const int child = fork();
    if (!child) {
        pause();
        _exit(0);
    }
    CHECK(child > 0);
    const auto number = QByteArray::number(child);
    const QList<QByteArray> locks{number.rightJustified(10) + '\n', number + "\nterminal\ncomputer\nmachine\nboot\n"};
    QList<bool> held, stale;
    for (const auto& lock : locks) held << (write(lock) && lockedByProgram(path));
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    for (const auto& lock : locks) stale << (write(lock) && !lockedByProgram(path));
    CHECK(held == QList<bool>({true, true}) && stale == held);
    CHECK(write(QByteArray::number(getpid()) + "\nfrondly\n") && !lockedByProgram(path));
    CHECK(write("\n") && !lockedByProgram(path));

    CHECK(restartDenied({folder.path()}).contains("sudo cp packaging/70-frondly.rules"));
    QFile rule(folder.path() + "/70-frondly.rules");
    CHECK(rule.open(QIODevice::WriteOnly));
    const auto installed = restartDenied({folder.path() + "/none", folder.path()});
    CHECK(!installed.contains("sudo") && installed.endsWith("Unplug the handheld and plug it in again."));
    return true;
}

const Handheld pocketPc{"winmo:" + QString("cd").repeated(16), "Sam"};
// The end of a session can take the pings to notice, about 25 seconds.
constexpr int pingMs = 60000;

struct PocketPcSession : Session {
    PocketPcSimulator device;
    bool open(const TestProfile& profile, const Handheld& expected = pocketPc) {
        stopped = false;
        connection.setPocketPcOpen(device.opener());
        const auto error = connection.start(DeviceConnection::Mode::pocketPc, profile.target(expected), {}, {}, {});
        if (!error.isEmpty()) qCritical().noquote() << error;
        return error.isEmpty();
    }
    ~PocketPcSession() { connection.stop(); }
};

// With a password. The answers are given in turn, and an empty one cancels. With none left the question stays open.
struct PasswordSession : PocketPcSession {
    struct Asked {
        QString name;
        int wrongTries;
        bool operator==(const Asked& other) const { return name == other.name && wrongTries == other.wrongTries; }
    };
    QList<Asked> asked;
    QStringList answers;
    int passwordsClosed{0};
    explicit PasswordSession(const QStringList& answers) : answers(answers) {
        device.setPassword("secret");
        QObject::connect(&connection, &DeviceConnection::passwordQuestionClosed, [this] { ++passwordsClosed; });
        QObject::connect(&connection, &DeviceConnection::passwordQuestion, [this](const QString& name, int wrongTries) {
            asked.append({name, wrongTries});
            if (!this->answers.isEmpty()) answer(this->answers.takeFirst());
        });
    }
    // A copy of its own, as it's wiped.
    void answer(const QString& given) {
        QString text(given.constData(), given.size());
        connection.answerPassword(text);
    }
    bool waitForStop(int time = hangMs) {
        return until([&] { return stopped; }, time) && !connection.isOpen() && passwordsClosed;
    }
};

// Port 990 gets the password too. It's asked for again in the next connection.
bool pocketPcPassword() {
    TestProfile profile("Pocket PC password");
    PasswordSession session({"secret", "wrong", "secret", "secret"});
    CHECK(session.open(profile) && session.waitForStop() && succeeded());
    CHECK(session.asked == QList<PasswordSession::Asked>({{"Sam", 0}}));
    CHECK(session.device.rightPasswords == 2 && !session.device.wrongPasswords && !session.connection.passwordCancelled());
    CHECK(session.open(profile) && session.waitForStop() && succeeded());
    CHECK(session.asked == QList<PasswordSession::Asked>({{"Sam", 0}, {"Sam", 0}, {"Sam", 1}}));
    CHECK(session.device.rightPasswords == 4 && session.device.wrongPasswords == 1 && session.device.greetings == 2);
    PasswordSession unnamed({"secret"});
    unnamed.device.name = "";
    CHECK(unnamed.open(profile) && unnamed.waitForStop() && succeeded() && unnamed.asked.value(0).name == "Made Up 1000");
    // Hung up on after a wrong one, which isn't tried again.
    PasswordSession closed({"wrong"});
    closed.device.closesOnWrong = true;
    CHECK(closed.open(profile) && closed.waitForStop() && failed() && !closed.connection.passwordCancelled());
    CHECK(status().message == "The handheld didn't take the password and disconnected. Connect it again.");
    CHECK(closed.device.wrongPasswords == 1 && closed.device.greetings == 1);
    // One that's too long isn't sent, and is asked for again.
    PasswordSession unsent({QString(256, 'x'), "secret"});
    CHECK(unsent.open(profile) && unsent.waitForStop() && succeeded() && !unsent.device.wrongPasswords);
    CHECK(unsent.asked == QList<PasswordSession::Asked>({{"Sam", 0}, {"Sam", 0}}));
    return true;
}

// Cancelling ends the connection, also when the handheld starts over by itself.
bool pocketPcPasswordCancel() {
    TestProfile profile("Pocket PC password cancel");
    for (const bool startsOver : {false, true}) {
        PasswordSession session({""});
        session.device.staysUp = startsOver;
        CHECK(session.open(profile));
        CHECK(until([&] { return session.connection.passwordCancelled(); }));
        if (startsOver) session.device.recradle();
        CHECK(session.waitForStop() && failed() && session.connection.passwordCancelled());
        CHECK(session.asked.size() == 1 && session.device.greetings == 1 && !session.device.rightPasswords && !session.device.wrongPasswords);
    }
    return true;
}

// The question closes when the handheld goes, and with Disconnect, whether or not that waits.
bool pocketPcPasswordEnds() {
    TestProfile profile("Pocket PC password ends");
    for (const int end : {0, 1, 2}) {  // unplugged, stop, stop without waiting
        PasswordSession session({});
        CHECK(session.open(profile) && until([&] { return session.asked.size() == 1; }));
        CHECK(!session.connection.syncing() && !session.passwordsClosed);
        QElapsedTimer time;
        time.start();
        if (end == 0) session.device.unplug();
        else if (end == 1) session.connection.stop();
        else session.connection.requestStop();
        CHECK(!end || session.passwordsClosed == 1);
        CHECK(session.waitForStop(stopMs) && time.elapsed() < stopMs && failed() && session.asked.size() == 1);
        CHECK(!session.connection.passwordCancelled() && status().message == (end ? "Sync cancelled." : "Windows Mobile disconnected."));
        // Too late for any session.
        session.answer("secret");
        CHECK(!session.device.rightPasswords);
    }
    return true;
}

// The automatic tries use the answer again, once each, and only one the handheld has taken.
bool pocketPcPasswordReuse() {
    TestProfile profile("Pocket PC password reuse");
    {
        PasswordSession session({"secret"});
        session.device.refuse990 = true;
        CHECK(session.open(profile) && until([&] { return session.stopped || session.device.rightPasswords == 2; }, pingMs));
        session.device.refuse990 = false;
        CHECK(session.waitForStop() && succeeded() && session.asked.size() == 1);
        CHECK(session.device.greetings == 2 && session.device.rightPasswords == 3 && !session.device.wrongPasswords);
    }
    {
        // Changed on the handheld in between.
        PasswordSession session({"secret"});
        session.device.refuse990 = true;
        CHECK(session.open(profile) && until([&] { return session.stopped || session.device.rightPasswords == 1; }));
        session.device.setPassword("changed");
        CHECK(until([&] { return session.stopped || session.asked.size() == 2; }, pingMs) && !session.stopped);
        CHECK(session.asked[1].wrongTries == 1 && session.device.wrongPasswords == 1 && session.device.greetings == 2);
        session.device.refuse990 = false;
        session.answer("changed");
        CHECK(session.waitForStop() && succeeded() && session.device.wrongPasswords == 1);
    }
    // Started over before it said whether the password was right, on the first connection and on port 990.
    for (const int password : {1, 2}) {
        PasswordSession session({"secret"});
        session.device.muteRestart = password;
        CHECK(session.open(profile) && until([&] { return session.stopped || session.asked.size() == 2; }) && !session.stopped);
        CHECK(session.asked[1].wrongTries == 0 && session.device.rightPasswords == password && session.device.greetings == 2);
        session.answer("secret");
        CHECK(session.waitForStop() && succeeded());
    }
    return true;
}

// The log has a note where the password was, and the bytes before and after it.
bool pocketPcPasswordLog() {
    TestProfile profile("Pocket PC password log");
    QTemporaryDir folder;
    const auto name = folder.path() + "/log";
    qputenv("FRONDLY_POCKET_PC_LOG", QFile::encodeName(name));
    PasswordSession session({"wrongone", "secret"});
    const bool synced = session.open(profile) && session.waitForStop() && succeeded();
    qunsetenv("FRONDLY_POCKET_PC_LOG");
    CHECK(synced && session.device.rightPasswords == 2 && session.device.wrongPasswords == 1);
    QFile file(name);
    CHECK(file.open(QIODevice::ReadOnly));
    const auto lines = file.readAll().split('\n');
    QByteArray sent, logged;
    int notes = 0;
    bool lastNote = false;
    for (const auto& line : lines) {
        if (!line.contains(" P ")) {
            logged += QByteArray::fromHex(line.mid(line.indexOf(" H ") + 3));
            continue;
        }
        const auto text = line.mid(line.indexOf(" P ") + 3);
        const bool note = text.contains("left out");
        CHECK(!note || (!lastNote && !QString::fromLatin1(text).contains(QRegularExpression("[0-9]"))));
        notes += lastNote = note;
        if (!note) sent += QByteArray::fromHex(text);
    }
    logged += '|' + sent;
    for (const QString password : {"wrongone", "secret"}) {
        QByteArray wide(reinterpret_cast<const char*>(password.utf16()), password.size() * 2);
        CHECK(!logged.contains(password.toLatin1()) && !logged.contains(wide));
        // None of these letters is escaped on the cable. Two are enough to see part of it.
        for (auto& byte : wide) byte = char(byte ^ PocketPcSimulator::passwordKey);
        for (qsizetype at = 0; at + 4 <= wide.size(); at += 2) CHECK(!logged.contains(wide.mid(at, 4)));
    }
    CHECK(notes >= 2 && sent.contains("CLIENTSERVER") && sent.size() > 200);
    return true;
}

// Files go both ways, then nothing does, each time over a link of its own.
bool pocketPcFiles() {
    TestProfile profile("Pocket PC");
    const auto folder = QString::fromStdString(frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true));
    const QByteArray large(20000, '~');
    QFile file(folder + "/to handheld.txt");
    CHECK(!folder.isEmpty() && file.open(QIODevice::WriteOnly) && file.write(large) == large.size());
    file.close();
    PocketPcSession session;
    const QString there = "\\My Documents\\Frond Sync\\";
    session.device.store(there + "from handheld.txt", "Hello");
    int partnership = 0;
    QObject::connect(&session.connection, &DeviceConnection::partnershipRequested, [&] { ++partnership; });
    for (const int link : {1, 2}) {
        session.device.writes = 0;
        CHECK(session.open(profile) && !session.connection.syncing());
        CHECK(until([&] { return session.stopped; }));
        if (!succeeded()) qCritical("%s", status().message.c_str());
        CHECK(succeeded() && !partnership && !session.questions && session.connection.leftOut().isEmpty());
        CHECK(session.device.greetings == link && session.device.hangUps == link && session.device.turnedAway == link);
        CHECK((link == 1) == (session.device.writes > 0) && !session.device.unknown);
        const auto stored = session.device.stored();
        // The third is the mark Frond puts in the folder.
        CHECK(stored.size() == 3 && stored.value(there + "to handheld.txt") == large);
        QFile got(folder + "/from handheld.txt");
        CHECK(got.open(QIODevice::ReadOnly) && got.readAll() == "Hello");
    }
    return true;
}

// The first handheld is asked about by name, and so is another one than the saved one.
bool pocketPcQuestion() {
    for (const auto& saved : {Handheld{}, Handheld{"winmo:" + QString("00").repeated(16), "Eve"}}) {
        TestProfile profile(saved.key.isEmpty() ? "Pocket PC new" : "Pocket PC other");
        const auto before = profile.stored();
        for (const int answer : {0, 1, 2}) {  // cancel, stop, use
            PocketPcSession session;
            CHECK(session.open(profile, saved));
            CHECK(until([&] { return session.questions || session.stopped; }));
            CHECK(session.questions == 1 && session.connected.key == pocketPc.key && session.connected.name == "Sam" &&
                  session.connected.model == "Made Up 1000");
            CHECK(session.expected.key == saved.key && profile.stored() == before);
            // Past a check that it's still there.
            const auto versions = session.device.versions.load();
            CHECK(until([&] { return session.device.versions > versions; }) && !session.stopped);
            if (answer == 1) session.connection.requestStop();
            else session.connection.answerHandheld(answer == 2);
            CHECK(until([&] { return session.stopped; }));
            CHECK(session.closed == 1 && succeeded() == (answer == 2));
            if (answer == 2) {
                CHECK(session.replaced && session.replaced->key == pocketPc.key);
                CHECK(profile.assignments().size() == 1 && profile.assignments()[0].deviceKey == pocketPc.key.toStdString());
            } else CHECK(status().message == "Sync cancelled." && !session.replaced && profile.stored() == before);
        }
    }
    return true;
}

// The same ID with another model is asked about. A new name or a model that wasn't saved isn't.
bool pocketPcModel() {
    TestProfile profile("Pocket PC model");
    for (const auto& saved : {Handheld{pocketPc.key, "Sam"}, Handheld{pocketPc.key, "Old name", "Made Up 1000"}}) {
        PocketPcSession session;
        CHECK(session.open(profile, saved));
        CHECK(until([&] { return session.stopped || session.questions; }) && !session.questions && succeeded());
        CHECK(session.connection.handheld().name == "Sam" && session.connection.handheld().model == "Made Up 1000");
    }
    for (const bool use : {false, true}) {
        PocketPcSession session;
        CHECK(session.open(profile, {pocketPc.key, "Sam", "Made Up 2000"}));
        CHECK(until([&] { return session.stopped || session.questions; }) && session.questions == 1);
        CHECK(session.expected.model == "Made Up 2000" && session.connected.model == "Made Up 1000");
        session.connection.answerHandheld(use);
        CHECK(until([&] { return session.stopped; }) && succeeded() == use && bool(session.replaced) == use);
        CHECK(!use || session.replaced->model == "Made Up 1000");
    }
    return true;
}

// Pulled out in the middle of a file, then connected again.
bool pocketPcUnplugged() {
    TestProfile profile("Pocket PC cut");
    const auto folder = QString::fromStdString(frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true));
    const QByteArray large(100000, 'x');
    QFile file(folder + "/large.txt");
    CHECK(file.open(QIODevice::WriteOnly) && file.write(large) == large.size());
    file.close();
    PocketPcSession session;
    session.device.cutAfter = 20000;
    CHECK(session.open(profile));
    CHECK(until([&] { return session.stopped; }) && failed() && !session.connection.isOpen());
    CHECK(session.device.writes > 0 && !session.device.hangUps);
    session.device.cutAfter = -1;
    CHECK(session.open(profile));
    CHECK(until([&] { return session.stopped; }) && succeeded() && session.device.greetings == 2);
    CHECK(session.device.stored().value("\\My Documents\\Frond Sync\\large.txt") == large);
    return true;
}

// Port 990 refuses a few times after a cut link. It can be waited for or stopped.
bool pocketPcWait() {
    TestProfile profile("Pocket PC wait");
    for (const bool stop : {true, false}) {
        PocketPcSession session;
        session.device.refuse990 = true;
        CHECK(session.open(profile));
        CHECK(until([&] { return session.device.refusals >= 2 && status().stage == "waiting"; }));
        CHECK(!session.connection.syncing() && session.connection.answered());
        if (stop) {
            session.connection.requestStop();
            CHECK(!session.stopped);
            CHECK(until([&] { return session.stopped; }, stopMs) && status().message == "Sync cancelled.");
        } else {
            session.device.refuse990 = false;
            CHECK(until([&] { return session.stopped; }) && succeeded());
        }
    }
    return true;
}

// A session gives up on port 990 after about 10 seconds, and a new link follows once the handheld has hung up.
bool pocketPcTries() {
    TestProfile profile("Pocket PC tries");
    {
        PocketPcSession session;
        session.device.refuse990 = true;
        CHECK(session.open(profile));
        CHECK(until([&] { return session.stopped; }, pingMs) && failed() && status().message.find("isn't ready yet") != std::string::npos);
        CHECK(session.device.greetings == 3 && session.device.hangUps == 3 && !session.connection.isOpen());
    }
    {
        // A session that got through starts the count again, so the third refusal here isn't the last try.
        PocketPcSession session;
        session.device.refuse990 = true;
        CHECK(session.open(profile, {}));
        CHECK(until([&] { return session.stopped || session.device.greetings == 3; }, pingMs) && !session.stopped);
        session.device.refuse990 = false;
        CHECK(until([&] { return session.stopped || session.questions == 1; }) && !session.stopped);
        session.device.refuse990 = true;
        session.device.recradle();
        CHECK(until([&] { return session.stopped || session.device.greetings == 5; }, pingMs) && !session.stopped);
        session.device.refuse990 = false;
        CHECK(until([&] { return session.stopped || session.questions == 2; }) && !session.stopped);
        session.connection.answerHandheld(true);
        CHECK(until([&] { return session.stopped; }) && succeeded() && session.device.greetings == 5);
    }
    {
        // Stopped before the handheld has hung up.
        PocketPcSession session;
        session.device.refuse990 = session.device.staysUp = true;
        CHECK(session.open(profile));
        CHECK(until([&] { return session.stopped || failed(); }) && !session.stopped && session.connection.hangsUp());
        session.connection.requestStop();
        CHECK(until([&] { return session.stopped; }, stopMs) && session.device.greetings == 1 && !session.connection.isOpen());
        CHECK(failed() && status().message == "Sync cancelled.");
    }
    {
        // Stopped while the port opens again.
        PocketPcSession session;
        session.device.refuse990 = true;
        std::atomic<int> opened{0};
        session.connection.setPocketPcOpen([&](const PocketPcStop& stop) {
            if (++opened == 1) return session.device.open(stop);
            while (!stop.wait(1000)) {}
            return PocketPcFiles{};
        });
        CHECK(session.connection.start(DeviceConnection::Mode::pocketPc, profile.target(pocketPc), {}, {}, {}).isEmpty());
        CHECK(until([&] { return session.stopped || opened == 2; }) && !session.stopped);
        session.connection.requestStop();
        CHECK(until([&] { return session.stopped; }, stopMs) && status().message == "Sync cancelled." && opened == 2);
    }
    return true;
}

// Stopping while the port opens, and a port that can't be opened.
bool pocketPcOpening() {
    TestProfile profile("Pocket PC opening");
    std::atomic<bool> opening{false};
    Session session;
    session.connection.setPocketPcOpen([&](const PocketPcStop& stop) {
        opening = true;
        while (!stop.wait(1000)) {}
        return PocketPcFiles{};
    });
    const auto start = [&] { return session.connection.start(DeviceConnection::Mode::pocketPc, profile.target(pocketPc), {}, {}, {}).isEmpty(); };
    CHECK(start() && until([&] { return opening.load(); }));
    session.connection.requestStop();
    CHECK(until([&] { return session.stopped; }, stopMs) && status().message == "Sync cancelled.");
    session.stopped = false;
    session.connection.setPocketPcOpen([](const PocketPcStop&) { return PocketPcFiles{-1, -1, "No port."}; });
    CHECK(start() && until([&] { return session.stopped; }, stopMs) && failed() && status().message == "No port.");
    return true;
}

// CLIENT in the middle of a session starts another one on the same port.
bool pocketPcRestart() {
    TestProfile profile("Pocket PC restart");
    PocketPcSession session;
    CHECK(session.open(profile, {}));
    CHECK(until([&] { return session.questions == 1; }));
    std::atomic<int> opened{0};
    session.connection.setPocketPcOpen([&](const PocketPcStop&) {
        ++opened;
        return PocketPcFiles{-1, -1, "Opened again."};
    });
    session.device.recradle();
    CHECK(until([&] { return session.questions == 2 || session.stopped; }, pingMs));
    if (session.stopped) qCritical("%s", status().message.c_str());
    CHECK(!session.stopped && session.closed == 1 && session.device.greetings == 2 && !opened);
    session.connection.answerHandheld(true);
    CHECK(until([&] { return session.stopped; }) && succeeded() && session.device.hangUps == 1);
    return true;
}
#endif

// The device's Pocket Outlook, with only Contacts turned on.
struct PocketOutlook {
    QTcpSocket socket;
    QByteArray received;
    std::string key{"0"};
    bool gotItem{false};

    PocketOutlook() { socket.connectToHost(local, 26675); }
    // One Sync with the key from the last answer.
    bool sync() {
        frondSync::WbxmlNode request(0, 0x05);
        auto& folder = request.Add(0, 0x1c).Add(0, 0x0f);
        folder.Add(0, 0x10, "Contacts");
        folder.Add(0, 0x0b, key);
        folder.Add(0, 0x12, "1");
        if (key != "0") folder.Add(0, 0x13);
        const auto body = frondSync::EncodeWbxml(request);
        socket.write("POST /Microsoft-Server-ActiveSync?Cmd=Sync HTTP/1.1\r\nContent-Length: " + QByteArray::number(qsizetype(body.size())) +
                     "\r\n\r\n" + QByteArray(reinterpret_cast<const char*>(body.data()), qsizetype(body.size())));
        received.clear();
        frondSync::WbxmlNode answer;
        if (!until([&] {
                received += socket.readAll();
                const auto end = received.indexOf("\r\n\r\n");
                std::string error;
                return end >= 0 && frondSync::DecodeWbxml(reinterpret_cast<const uint8_t*>(received.constData()) + end + 4,
                                                          size_t(received.size() - end - 4), answer, error);
            })) return false;
        const auto* list = answer.Find(0, 0x1c);
        const auto* result = list ? list->Find(0, 0x0f) : nullptr;
        if (!result || result->Text(0, 0x0e) != "1") return false;
        key = result->Text(0, 0x0b);
        gotItem = result->Find(0, 0x16);
        return true;
    }
};

// A profile with one contact, whose device syncs only Contacts.
struct ContactProfile : TestProfile {
    bool ready{false};
    explicit ContactProfile(const std::string& name) : TestProfile(name) {
        std::string error;
        frondSync::SyncLibrary library;
        frondSync::SyncProfile profile;
        frondSync::PimRecord record;
        record.kind = frondSync::PimKind::contacts;
        record.fields["lastName"] = "Smith";
        const auto key = mobileHandheld.key.toStdString();
        ready = library.Open(root(), error) && profile.Open(library.ProfilePath(info), error) && profile.SavePimRecord(record, error);
        for (const auto kind : {frondSync::PimKind::calendar, frondSync::PimKind::tasks, frondSync::PimKind::memos})
            ready = ready && profile.SetPimAction(key, kind, frondSync::PimAction::skip, error);
    }
};

// Disconnect, closing the window and a lost link all end the wait for a busy device.
bool stopWhileBusy() {
    enum { disconnected, closed, lost, before };
    for (const int how : {disconnected, closed, lost, before}) {
        ContactProfile profile("Busy " + std::to_string(how));
        CHECK(profile.ready);
        auto session = std::make_unique<Session>();
        auto& connection = session->connection;
        QObject::connect(&connection, &DeviceConnection::partnershipRequested,
                         [] { frondSync::SyncManager::Get().AnswerPartnership(true); });
        CHECK(connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local).isEmpty());
        MobileSimulator mobile(19990);
        std::unique_ptr<PocketOutlook> outlook;
        if (how == before) {
            mobile.syncing = true;  // with an earlier sync
            CHECK(until([&] { return mobile.asked > 0; }));
        } else {
            mobile.syncStarted = [&] { mobile.syncing = true; };
            CHECK(until([&] { return mobile.syncing; }));
            outlook = std::make_unique<PocketOutlook>();
            CHECK(outlook->sync() && outlook->sync() && outlook->gotItem);
        }
        // Past the end of a sync with a device that isn't busy.
        CHECK(!until([&] { return session->stopped; }, how == before ? 300 : 4000) && connection.syncing());
        if (how == closed) {
            QElapsedTimer timer;
            timer.start();
            session.reset();
            CHECK(timer.elapsed() < stopMs);
            continue;
        }
        if (how == lost) {
            outlook->socket.abort();
            mobile.rapi.abort();
            mobile.control.abort();
        } else {
            const HeldProfile hold(profile);
            const auto syncs = status().syncs;
            CHECK(hold.held);
            connection.requestStop();
            CHECK(status().syncs == syncs && !session->stopped && connection.isOpen());
        }
        CHECK(until([&] { return session->stopped; }, stopMs));
        CHECK(failed() || !connection.upToDate());
    }
    return true;
}

// A change the device never confirms leaves the sync incomplete, and the next sync finishes it.
bool unconfirmedChange() {
    ContactProfile profile("Unconfirmed");
    CHECK(profile.ready);
    std::string key{"0"};
    for (const bool confirms : {false, true}) {
        Session session;
        QObject::connect(&session.connection, &DeviceConnection::partnershipRequested,
                         [] { frondSync::SyncManager::Get().AnswerPartnership(true); });
        CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local).isEmpty());
        MobileSimulator mobile(19990);
        mobile.syncStarted = [&] { mobile.syncing = true; };
        CHECK(until([&] { return mobile.syncing; }));
        PocketOutlook outlook;
        outlook.key = key;
        if (!confirms) CHECK(outlook.sync());
        key = outlook.key;
        CHECK(outlook.sync() && outlook.gotItem);
        if (confirms) CHECK(outlook.sync() && !outlook.gotItem);
        mobile.syncing = false;
        // The connection stays open for word of the last answer, 20 seconds at most.
        CHECK(until([&] { return session.stopped; }, confirms ? 18000 : 20000 + hangMs) && succeeded());
        CHECK(session.connection.upToDate() == confirms);
        CHECK(session.connection.leftOut() ==
              (confirms ? "" : "Pocket Outlook: The device didn't confirm 1 change, sync again to finish."));
    }
    return true;
}

// The question left by one session isn't asked on the next Palm listen, and is asked again when the device connects.
bool stalePartnership() {
    TestProfile profile("Stale");
    int asked = 0;
    const auto connectMobile = [&] {
        Session session;
        QObject::connect(&session.connection, &DeviceConnection::partnershipRequested, [&] { ++asked; });
        CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local).isEmpty());
        CHECK(!until([&] { return asked > 0; }, 150));
        MobileSimulator mobile(19990);
        CHECK(until([&] { return asked > 0; }));
        mobile.rapi.abort();
        mobile.control.abort();
        CHECK(until([&] { return session.stopped; }, stopMs));
        return true;
    };
    CHECK(connectMobile() && asked == 1);
    asked = 0;
    {
        Session session;
        QObject::connect(&session.connection, &DeviceConnection::partnershipRequested, [&] { ++asked; });
        CHECK(session.listen(profile.target()));
        CHECK(!until([&] { return asked > 0; }, 150));
        NetworkPalm palm(0x1234, "Dan");
        CHECK(until([&] { return session.stopped; }) && succeeded() && !asked);
    }
    return connectMobile() && asked == 1;
}

// Stopping in the middle returns at once and reports back when the engine has finished.
bool stopWithoutWaiting() {
    TestProfile profile("Stopping");
    Session session;
    CHECK(session.listen(profile.target()));
    CHECK(session.connection.isOpen() && !session.connection.syncing());
    NetworkPalm palm(0x1234, "Dan");
    palm.holdAt = frondSync::dlpReadDBList;
    CHECK(until([&] { return palm.held; }) && session.connection.syncing());
    {
        const HeldProfile hold(profile);
        const auto syncs = status().syncs;
        CHECK(hold.held);
        session.connection.requestStop();
        CHECK(status().syncs == syncs && !session.stopped && session.connection.isOpen());
        CHECK(!session.connection.start(DeviceConnection::Mode::palmNetwork, profile.target(), {}, local, local).isEmpty());
    }
    CHECK(until([&] { return session.stopped; }, stopMs) && failed());
    CHECK(!session.connection.isOpen() && !session.connection.syncing());
    session.stopped = false;
    CHECK(session.listen(profile.target()));
    NetworkPalm again(0x1234, "Dan");
    CHECK(until([&] { return session.stopped; }) && succeeded());
    return true;
}

// With OneNote in use the link stays open after the sync, for calls from another thread, and closes in each of these ways.
bool keptLink() {
    enum { disconnected, stopping, closed, gone, midCall, goneMidCall };
    for (const int how : {disconnected, stopping, closed, gone, midCall, goneMidCall}) {
        TestProfile profile("Kept " + std::to_string(how));
        auto session = std::make_unique<Session>();
        auto& connection = session->connection;
        int kept = 0;
        QObject::connect(&connection, &DeviceConnection::partnershipRequested,
                         [] { frondSync::SyncManager::Get().AnswerPartnership(false); });
        QObject::connect(&connection, &DeviceConnection::linkIsKept, [&] { ++kept; });
        connection.setKeepOpen(true);
        CHECK(connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local).isEmpty());
        CHECK(!connection.kept() && !connection.keptHandheld());
        MobileSimulator mobile(19990);
        CHECK(until([&] { return kept; }) && succeeded());
        CHECK(!until([&] { return session->stopped; }, 300) && connection.isOpen() && connection.kept() && !connection.syncing());

        const auto access = connection.keptHandheld();
        CHECK(access);
        std::atomic<int> removed{-1};
        const auto remove = [&] {
            access->WithClient([&](frondSync::RapiAccess::State state, FrondRapi* client) {
                removed = state == frondSync::RapiAccess::State::ready && FrondRapiRemove(client, reinterpret_cast<const uint16_t*>(u"\\a"));
            });
        };
        mobile.files["\\a"] = "a";
        std::unique_ptr<QThread> worker(QThread::create(remove));
        worker->start();
        CHECK(until([&] { return removed >= 0; }) && removed == 1 && mobile.files.isEmpty());
        worker->wait();

        const bool calling = how == midCall || how == goneMidCall;
        if (calling) {
            removed = -1;
            mobile.silent = true;
            worker.reset(QThread::create(remove));
            worker->start();
            // The window keeps going while the call waits for the handheld.
            CHECK(!until([&] { return session->stopped || removed >= 0; }, 300) && connection.kept());
        }
        QElapsedTimer timer;
        timer.start();
        if (how == closed) session.reset();
        else if (how == stopping) connection.requestStop();
        else if (how == gone || how == goneMidCall) {
            mobile.rapi.abort();
            mobile.control.abort();
        } else connection.stop();
        if (session) CHECK(until([&] { return session->stopped; }) && !connection.kept() && !connection.keptHandheld() && !connection.isOpen());
        CHECK(timer.elapsed() < stopMs && succeeded() && kept == 1);
        if (!calling) {
            removed = -1;
            remove();
        } else {
            worker->wait();
        }
        CHECK(removed == 0);
    }
    // A sync that didn't work closes the link as before.
    TestProfile profile("Kept not");
    Session session;
    session.connection.setKeepOpen(true);
    CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target({"winmo:00", "Other"}), {}, local, local).isEmpty());
    MobileSimulator mobile(19990);
    CHECK(until([&] { return session.questions == 1; }));
    session.connection.answerHandheld(false);
    CHECK(until([&] { return session.stopped; }) && failed() && !session.connection.kept());
    return true;
}

// The group and program are made up, so it doesn't depend on this computer.
bool portProblems() {
    using Member = PortAccess::Member;
    const QString denied = "Frondly isn't allowed to use /dev/ttyS4.";
    CHECK(portDenied("/dev/ttyS4", {false, "uucp", Member::no}) == denied +
          " Add yourself to the uucp group with this command, then log out and back in.\nsudo usermod -aG uucp $USER");
    CHECK(portDenied("/dev/ttyS4", {false, "uucp", Member::afterLogin}) == denied +
          " You're in the uucp group now, so log out and back in.");
    CHECK(portDenied("/dev/ttyS4", {false, "uucp", Member::yes}) == denied);
    CHECK(portBusy("/dev/ttyS4") == "Another program is using /dev/ttyS4.");

    const auto listening = [](quint16 port, QAbstractSocket::SocketError error, const QString& program) {
        return listenProblem(port, error, "Reason", program);
    };
    const auto refused = QAbstractSocket::SocketAccessError;
    const QString command = "Frondly isn't allowed to use port 990. Run this command, then start Frondly again."
                            "\nsudo setcap cap_net_bind_service=ep ";
    CHECK(listening(990, refused, "/usr/bin/frondly") == command + "/usr/bin/frondly");
    CHECK(listening(990, refused, "/home/a b/it's/frondly") == command + "'/home/a b/it'\\''s/frondly'");
    CHECK(listening(990, refused, {}) == "Could not listen on port 990: Reason");
    CHECK(listening(19990, refused, "/usr/bin/frondly") == "Could not listen on port 19990: Reason");
    CHECK(listening(990, QAbstractSocket::AddressInUseError, "/usr/bin/frondly") == "Another program is using port 990.");

    // From the real errors.
    TestProfile profile("Ports");
    QTcpServer other;
    CHECK(other.listen(local, 14238));
    DeviceConnection connection;
    CHECK(connection.start(DeviceConnection::Mode::palmNetwork, profile.target(), {}, local, local) == "Another program is using port 14238.");
    return true;
}

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
bool serialProblems(int, const QString& port) {
    TestProfile profile("Serial");
    DeviceConnection connection;
    const auto start = [&] { return connection.start(DeviceConnection::Mode::palmSerial, profile.target(), port, {}, {}); };
    if (!geteuid()) {
        qInfo("serial port problems: skipped, as root can open every port");
        return true;
    }
    const int other = open(port.toLocal8Bit().constData(), O_RDWR | O_NOCTTY);
    CHECK(other >= 0 && !ioctl(other, TIOCEXCL));
    const auto busy = start();
    ioctl(other, TIOCNXCL);
    close(other);
    CHECK(busy == "Another program is using " + port + ".");
    CHECK(!chmod(port.toLocal8Bit().constData(), 0));
    CHECK(start().startsWith("Frondly isn't allowed to use " + port + "."));
    return true;
}
#endif

bool backupFailure() {
    TestProfile profile("Backup");
    struct Outcome { QString leftOut; std::string message; };
    uint32_t modification = 0;
    Outcome result;
    const auto sync = [&](std::vector<std::string> databases, std::vector<std::string> locked) {
        Session session;
        if (!session.listen(profile.target())) return false;
        NetworkPalm palm(0x1234, "Dan");
        palm.databases = std::move(databases);
        palm.locked = std::move(locked);
        palm.modification = ++modification;
        const bool passed = until([&] { return session.stopped; }) && succeeded();
        result = {session.connection.leftOut(), status().message};
        return passed;
    };
    // Never backed up, so there is nothing to warn about on the first sync or later.
    CHECK(sync({"MemoDB", "ToDoDB"}, {"LockedDB"}));
    CHECK(result.leftOut.isEmpty() && result.message == "Synced. 2 databases backed up.");
    CHECK(sync({"MemoDB"}, {"LockedDB"}));
    CHECK(result.leftOut.isEmpty() && result.message == "Synced. 1 database backed up.");
    // The first failure of one that was backed up before is new, the next one isn't.
    CHECK(sync({"MemoDB"}, {"LockedDB", "ToDoDB"}));
    CHECK(result.leftOut == "Not backed up: ToDoDB.");
    CHECK(sync({}, {"LockedDB", "ToDoDB"}));
    CHECK(result.leftOut.isEmpty() && result.message == "Synced.");
    CHECK(sync({"ToDoDB"}, {"LockedDB", "MemoDB"}));
    CHECK(result.leftOut == "Not backed up: MemoDB.");
    // It worked last time, so it's new again.
    CHECK(sync({"MemoDB"}, {"ToDoDB"}));
    CHECK(result.leftOut == "Not backed up: ToDoDB.");
    // Every failure is in the log.
    frondSync::SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(), error));
    int logged = 0;
    for (const auto& entry : store.LogEntries({})) logged += entry.text.rfind("Not backed up ", 0) == 0;
    CHECK(logged == 9);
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

uint32_t portRate(int master) {
    termios settings{};
    if (tcgetattr(master, &settings)) return 0;
    switch (cfgetospeed(&settings)) {
        case B9600: return 9600;
        case B19200: return 19200;
        case B57600: return 57600;
        case B115200: return 115200;
        default: return 0;
    }
}

// The port follows the rate the handheld agrees to and is back at 9600 for the next HotSync.
bool cradleRate(int master, const QString& port) {
    TestProfile profile("Rate");
    Session session;
    uint32_t used = 0;
    int wrong = 0;
    const auto hotSync = [&](PalmSimulator& palm, const std::function<bool()>& done, int timeoutMs = hangMs) {
        used = 0;
        palm.send = [&](const QByteArray& bytes) {
            wrong += portRate(master) != palm.lineRate;
            if (write(master, bytes.data(), size_t(bytes.size())) < 0) qCritical("write");
        };
        palm.start();
        return until([&] {
            char chunk[256];
            const auto count = read(master, chunk, sizeof(chunk));
            if (count > 0) {
                wrong += portRate(master) != palm.lineRate;
                palm.receive({chunk, qsizetype(count)});
                used = palm.lineRate;
            }
            return done();
        }, timeoutMs);
    };
    const auto listen = [&] {
        return session.connection.start(DeviceConnection::Mode::palmSerial, profile.target(), port, {}, {}).isEmpty();
    };
    // Whether a whole HotSync works at this rate.
    const auto works = [&](uint32_t asked, uint32_t rate) {
        PalmSimulator palm(0x1234, "Dan", true);
        palm.topRate = asked;
        const auto syncs = status().syncs;
        CHECK(hotSync(palm, [&] { return status().syncs == syncs + 1; }));
        CHECK(succeeded() && palm.ended && used == rate && !wrong);
        CHECK(until([&] { return portRate(master) == 9600; }));
        until([] { return false; }, 100);  // the port settles
        return true;
    };
    CHECK(listen());
    CHECK(works(115200, 115200) && works(57600, 57600) && works(9600, 9600));

    // The handheld goes quiet after the change. The next one stays at 9600, then it changes again.
    PalmSimulator lost(0x1234, "Dan", true);
    lost.topRate = 115200;
    lost.quietAtRate = true;
    auto syncs = status().syncs;
    CHECK(hotSync(lost, [&] { return status().syncs == syncs + 1; }, 20000 + hangMs) && failed());
    CHECK(until([&] { return portRate(master) == 9600; }));
    until([] { return false; }, 100);
    CHECK(works(115200, 9600) && works(115200, 115200));

    // The port stops taking the rate it took at the start.
    fastestRate = B9600;
    PalmSimulator refused(0x1234, "Dan", true);
    refused.topRate = 115200;
    syncs = status().syncs;
    CHECK(hotSync(refused, [&] { return status().syncs == syncs + 1; }) && failed() && portRate(master) == 9600);
    CHECK(works(115200, 9600));
    session.connection.stop();

    // A port that only takes less, or only 9600.
    CHECK(listen() && works(115200, 9600));
    session.connection.stop();
    fastestRate = B19200;
    CHECK(listen() && works(115200, 19200));
    fastestRate = B115200;
    session.connection.stop();

    // Stopping while the engine waits for the port. That takes about 100 ms, so a slow computer can miss it.
    for (const bool wait : {true, false}) {
        bool caught = false;
        for (int attempt = 0; attempt < 20 && !caught; ++attempt) {
            CHECK(listen());
            PalmSimulator palm(0x1234, "Dan", true);
            palm.topRate = 115200;
            CHECK(hotSync(palm, [&] { return palm.lineRate == 115200; }));
            until([] { return false; }, 20);
            caught = portRate(master) == 9600;
            QElapsedTimer timer;
            timer.start();
            session.stopped = false;
            if (wait) session.connection.stop();
            else session.connection.requestStop();
            CHECK(until([&] { return session.stopped; }, stopMs) && timer.elapsed() < stopMs);
        }
        CHECK(caught);
    }
    return true;
}

bool palmSerial(int master, const QString& port) {
    DeviceConnection connection;
    const auto error = connection.start(DeviceConnection::Mode::palmSerial, {"Test"}, port, {}, {});
    if (!error.isEmpty()) {
        qCritical().noquote() << error;
        return false;
    }
    // The handheld advertises 115200. The desktop agrees and its first request follows the change.
    const auto wakeup = frondSync::SlpPacket(3, 3, 2, 7, {1, 0xc0, 0, 10, 1, 0, 1, 1, 0, 0, 0, 1, 0xc2, 0});
    if (write(master, wakeup.data(), wakeup.size()) != ssize_t(wakeup.size())) return false;
    QByteArray response;
    if (!until([&] {
            char chunk[64];
            const auto count = read(master, chunk, sizeof(chunk));
            if (count > 0) response.append(chunk, count);
            return response.size() >= 42;
        })) return false;
    if (response.mid(16 + 14, 10) != QByteArray::fromHex("0280010100000001c200")) return false;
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

struct UsbSession : Session {
    std::vector<UsbCable*> cables;
    QString missing;  // one more port on each cable, which can't be opened
    int looks{};
    UsbSession() {
        connection.setUsbPorts([this] {
            ++looks;
            QList<PalmUsbPort> found;
            for (const auto* cable : cables) {
                found += cable->list();
                if (!missing.isEmpty()) found.append({cable->device, 1, missing});
            }
            return found;
        });
    }
    bool listen(const TestProfile& profile) {
        stopped = false;
        return connection.start(DeviceConnection::Mode::palmUsb, profile.target(), {}, {}, {}).isEmpty();
    }
    // Runs a HotSync on one of the cable's ports until done. Each NetSync header has to come by itself.
    bool hotSync(PalmSimulator& palm, UsbCable& cable, size_t port, const std::function<bool()>& done, bool start = true) {
        const int master = cable.ports.at(port).master;
        bool split = true;
        qsizetype body = 0;
        palm.send = [&](const QByteArray& bytes) { if (write(master, bytes.data(), size_t(bytes.size())) < 0) qCritical("write"); };
        if (start) palm.start();
        return until([&] {
            char chunk[4096];
            const auto count = read(master, chunk, sizeof(chunk));
            if (count > 0) {
                const QByteArray bytes(chunk, count);
                if (body) {
                    body -= bytes.size();
                } else if (bytes[0] == 1) {
                    split &= bytes.size() == 6;
                    body = uint8_t(bytes[4]) << 8 | uint8_t(bytes[5]);
                }
                palm.receive(bytes);
            }
            return done();
        }) && split;
    }
    // A whole HotSync. The Palm starts before its port is opened, and the port goes away at the end.
    bool works(bool padp, size_t port, int count = 2) {
        UsbCable cable(count);
        cables = {&cable};
        PalmSimulator palm(0x1234, "Dan", padp);
        palm.topRate = 115200;
        const auto syncs = status().syncs;
        CHECK(hotSync(palm, cable, port, [&] { return status().syncs == syncs + 1; }));
        CHECK(succeeded() && palm.ended && palm.lineRate == 9600);
        cable.unplug();
        cables.clear();
        until([] { return false; }, 400);
        CHECK(until([&] { return !connection.answered(); }));
        // The result stays and it waits for the next one.
        CHECK(succeeded() && status().syncs == syncs + 1 && !stopped && connection.isOpen() && !connection.syncing());
        CHECK(connection.usbProblem().isEmpty());
        return true;
    }
};

bool usbCable() {
    TestProfile profile("Usb");
    UsbSession session;
    CHECK(session.listen(profile) && !session.connection.answered());
    until([] { return false; }, 1000);
    CHECK(session.looks <= 8 && until([&] { return session.looks >= 2; }));
    CHECK(session.works(false, 0) && session.works(false, 1) && session.works(true, 1) && session.works(true, 0, 1));
    session.connection.stop();
    CHECK(session.stopped && status().state == frondSync::SyncStatus::State::off);
    return true;
}

bool usbUnplugged() {
    TestProfile profile("Unplugged");
    UsbSession session;
    CHECK(session.listen(profile));
    for (const bool padp : {false, true}) {
        // Linux can report it on the port or only drop the port from its list.
        for (const bool hangUp : {true, false}) {
            UsbCable cable;
            session.cables = {&cable};
            PalmSimulator palm(0x1234, "Dan", padp);
            palm.holdAt = frondSync::dlpReadDBList;
            const auto syncs = status().syncs;
            CHECK(session.hotSync(palm, cable, 0, [&] { return palm.held; }) && session.connection.syncing());
            if (hangUp) cable.unplug();
            else session.cables.clear();
            CHECK(until([&] { return status().syncs == syncs + 1; }, stopMs) && failed());
            session.cables.clear();
            until([] { return false; }, 300);
            CHECK(failed() && !session.stopped && !session.connection.syncing());
        }
    }
    CHECK(session.works(false, 0));
    return true;
}

bool usbPermission() {
    TestProfile profile("Permission");
    UsbSession session;
    CHECK(session.listen(profile));
    // udev sets it a moment after the port shows up.
    for (const int wait : {300, 0}) {
        UsbCable cable(2, 0);
        session.cables = {&cable};
        if (wait) until([] { return false; }, wait);
        else CHECK(until([&] { return !session.connection.usbProblem().isEmpty(); }));
        const auto problem = session.connection.usbProblem();
        CHECK(wait ? problem.isEmpty() : problem.contains(cable.ports[0].path) || problem.contains(cable.ports[1].path));
        CHECK(wait || problem.contains("group"));
        cable.allow(0600);
        PalmSimulator palm(0x1234, "Dan", false);
        const auto syncs = status().syncs;
        CHECK(session.hotSync(palm, cable, 0, [&] { return status().syncs == syncs + 1; }) && succeeded());
        CHECK(session.connection.usbProblem().isEmpty());
        cable.unplug();
        session.cables.clear();
        until([] { return false; }, 300);
    }
    // One port stays shut, and the other one still syncs.
    UsbCable cable;
    chmod(cable.ports[1].path.toLocal8Bit().constData(), 0);
    session.cables = {&cable};
    PalmSimulator palm(0x1234, "Dan", false);
    const auto syncs = status().syncs;
    CHECK(session.hotSync(palm, cable, 0, [&] { return status().syncs == syncs + 1; }) && succeeded());
    return true;
}

// One of the Palm's ports can't be opened. That only matters until the Palm speaks on the other or is unplugged.
bool usbShutPort() {
    TestProfile profile("Shut");
    UsbSession session;
    const auto problem = [&] { return session.connection.usbProblem(); };
    session.missing = "/nonexistent/ttyUSB1";
    CHECK(session.listen(profile));
    {
        UsbCable cable(1);
        session.cables = {&cable};
        CHECK(until([&] { return problem().contains("/nonexistent/ttyUSB1"); }));
        session.cables.clear();
        CHECK(until([&] { return problem().isEmpty(); }));
    }
    UsbCable cable(1);
    session.cables = {&cable};
    CHECK(until([&] { return !problem().isEmpty(); }));
    PalmSimulator palm(0x1234, "Dan", false);
    const auto syncs = status().syncs;
    CHECK(session.hotSync(palm, cable, 0, [&] { return !palm.calls.empty(); }) && problem().isEmpty());
    CHECK(session.hotSync(palm, cable, 0, [&] { return status().syncs == syncs + 1; }, false) && succeeded());
    // Nor does it come back while the Palm stays plugged in.
    CHECK(!until([&] { return !problem().isEmpty(); }, 4000) && succeeded());
    return true;
}

// The Palm still gets the last acknowledgement when Disconnect comes right after the sync.
bool usbLastBytes() {
    TestProfile profile("End");
    UsbSession session;
    UsbCable cable;
    session.cables = {&cable};
    CHECK(session.listen(profile));
    PalmSimulator palm(0x1234, "Dan", true);
    const auto syncs = status().syncs;
    CHECK(session.hotSync(palm, cable, 0, [&] { return palm.ended; }));
    CHECK(until([&] { return status().syncs == syncs + 1; }) && succeeded());
    until([] { return false; }, 100);
    session.connection.stop();
    CHECK(until([&] {
        cable.listen();
        return !cable.ports[0].heard.isEmpty();
    }));
    return true;
}

bool twoUsbPalms() {
    TestProfile profile("Two");
    UsbSession session;
    CHECK(session.listen(profile));
    UsbCable first, second;
    session.cables = {&first, &second};
    CHECK(until([&] { return session.connection.usbProblem().contains("More than one Palm"); }));
    session.cables = {&second};
    CHECK(until([&] { return session.connection.usbProblem().isEmpty(); }));
    PalmSimulator palm(0x1234, "Dan", false);
    const auto syncs = status().syncs;
    CHECK(session.hotSync(palm, second, 0, [&] { return status().syncs == syncs + 1; }) && succeeded());
    return true;
}

// Nothing is sent to a Palm that is connected but quiet, and it can still start later.
bool quietUsbPalm() {
    TestProfile profile("Quiet");
    UsbSession session;
    CHECK(session.listen(profile));
    UsbCable cable;
    session.cables = {&cable};
    until([&] { cable.listen(); return false; }, 3000);
    CHECK(cable.ports[0].heard.isEmpty() && cable.ports[1].heard.isEmpty() && !session.connection.answered());
    // Noise before the start is dropped.
    CHECK(write(cable.ports[1].master, "\x00\xbe\x01", 3) == 3);
    PalmSimulator palm(0x1234, "Dan", false);
    const auto syncs = status().syncs;
    CHECK(session.hotSync(palm, cable, 1, [&] { return status().syncs == syncs + 1; }) && succeeded());
    return true;
}

bool stopUsbWait() {
    TestProfile profile("Wait");
    UsbSession session;
    UsbCable cable;
    for (const bool plugged : {false, true}) {
        for (const bool wait : {true, false}) {
            if (plugged) session.cables = {&cable};
            CHECK(session.listen(profile));
            until([] { return false; }, 300);
            QElapsedTimer timer;
            timer.start();
            if (wait) session.connection.stop();
            else session.connection.requestStop();
            CHECK(until([&] { return session.stopped; }, stopMs) && timer.elapsed() < stopMs && !session.connection.isOpen());
        }
    }
    return true;
}

// The folder Linux lists USB serial ports in.
bool usbPortList() {
    QTemporaryDir data;
    const QDir root(data.path());
    const auto add = [&](const QString& usb, const QString& vendor, int devnum, const QString& driver, int number, const QString& name) {
        const auto port = root.filePath(usb + '/' + usb + ":1.0/" + name);
        const auto put = [](const QString& path, const QString& text) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(text.toLatin1() + '\n') > 0;
        };
        return root.mkpath(port) && root.mkpath("drivers/" + driver) && root.mkpath("ports") &&
               put(root.filePath(usb + "/idVendor"), vendor) && put(root.filePath(usb + "/devnum"), QString::number(devnum)) &&
               put(port + "/port_number", QString::number(number)) &&
               QFile::link(root.filePath("drivers/" + driver), port + "/driver") &&
               QFile::link(port, root.filePath("ports/" + name));
    };
    CHECK(palmUsbPorts(root.filePath("ports")).isEmpty());
    CHECK(add("1-1", "03f0", 8, "ipaq", 0, "ttyUSB0") && add("1-2", "0830", 9, "visor", 1, "ttyUSB1") &&
          add("1-2", "0830", 9, "visor", 0, "ttyUSB2") && add("1-3", "0830", 10, "ftdi_sio", 0, "ttyUSB3") &&
          add("1-4", "054c", 11, "clie_3.5", 0, "ttyUSB4"));
    CHECK(QFile::link(root.filePath("nothing"), root.filePath("ports/ttyUSB5")));
    const auto ports = palmUsbPorts(root.filePath("ports"));
    CHECK(ports.size() == 3 && ports[0].path == "/dev/ttyUSB2" && ports[1].path == "/dev/ttyUSB1" && ports[2].path == "/dev/ttyUSB4");
    CHECK(ports[0].device == ports[1].device && ports[0].device.endsWith("1-2#9") && ports[1].device != ports[2].device);
    return true;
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
    run("Windows Mobile session", mobileSession());
    run("stop while the device is busy", stopWhileBusy());
    run("unconfirmed change", unconfirmedChange());
    run("partnership question once", stalePartnership());
    run("stop without waiting", stopWithoutWaiting());
    run("link kept for OneNote", keptLink());
    run("backup failure", backupFailure());
    run("port problems", portProblems());
#ifdef FRONDLY_POCKET_PC
    run("Pocket PC writes", pocketPcWrites());
    run("Pocket PC port choice", pocketPcChoice());
    run("Pocket PC access", pocketPcAccess());
    run("Pocket PC files", pocketPcFiles());
    run("Pocket PC question", pocketPcQuestion());
    run("Pocket PC model", pocketPcModel());
    run("Pocket PC unplugged", pocketPcUnplugged());
    run("Pocket PC wait for port 990", pocketPcWait());
    run("Pocket PC tries", pocketPcTries());
    run("Pocket PC opening", pocketPcOpening());
    run("Pocket PC restart", pocketPcRestart());
    run("Pocket PC password", pocketPcPassword());
    run("Pocket PC password cancelled", pocketPcPasswordCancel());
    run("Pocket PC password question ended", pocketPcPasswordEnds());
    run("Pocket PC password reused", pocketPcPasswordReuse());
    run("Pocket PC password log", pocketPcPasswordLog());
#endif
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
    run("serial port problems", runPalmSerial(serialProblems));
    run("shared cradle", runPalmSerial(sharedCradle));
    run("cradle rate", runPalmSerial(cradleRate));
    run("USB port list", usbPortList());
    run("USB cable", usbCable());
    run("USB cable unplugged", usbUnplugged());
    if (geteuid()) run("USB port permission", usbPermission());
    else qInfo("USB port permission: skipped, as root can open every port");
    run("USB port that stays shut", usbShutPort());
    run("end of a USB sync", usbLastBytes());
    run("two USB Palms", twoUsbPalms());
    run("quiet USB Palm", quietUsbPalm());
    run("stop while waiting for USB", stopUsbWait());
#endif
    return failures ? 1 : 0;
}
