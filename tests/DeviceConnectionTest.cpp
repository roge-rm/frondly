#include "HandheldCheck.h"
#include "sync/ActiveSyncWire.h"
namespace frondSync { FrondRapiStream RapiByteStream(SyncStream&); }
#include <QJsonArray>
#include <QJsonObject>
#include <QBuffer>
#include "Storage.h"
#include <atomic>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QProcess>
#include <QSslServer>
#include <QSslKey>
#include <QSslConfiguration>
#include <QtEndian>
#include <QTemporaryDir>
#include <QTemporaryFile>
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
#include "PortAccess.h"
#include "Recovery.h"
#include "PortableProfile.h"
#include "MobileSimulator.h"
#include "SyncSample.h"
#include "PalmSimulator.h"
#include "sync/PalmDb.h"
#include "PalmWrite.h"
#include "sync/PwiNote.h"
#ifdef FRONDLY_POCKET_PC
#include "PocketPcSimulator.h"
#include <signal.h>
#include <sys/file.h>
#include <sys/wait.h>
#endif
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
#include "PalmUsb.h"
#ifdef FRONDLY_PALM_USB
#include "UsbCable.h"
#endif
#endif
#include "sync/AirSync.h"
#include "sync/PocketOutlookNote.h"
#include "sync/PocketOutlookRecord.h"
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
        disconnect = [this] { socket.abort(); };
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

// IrCOMM carries SLP, but the Palm must not change the speed of Pollen's USB port.
bool infraredEndpoint() {
    using namespace frondSync;
    TestProfile profile("Infrared");
    auto& manager = SyncManager::Get();
    auto options = manager.Options();
    options.profile = profile.info.name;
    manager.Configure(options);
    for (bool interrupted : {true, false}) {
        PalmEndpoint endpoint;
        PalmSimulator palm(0x1234, "Dan", true);
        palm.topRate = 115200;
        if (interrupted) palm.holdAt = dlpReadUserInfo;
        auto before = status().syncs;
        endpoint.Start(Transport::infrared);
        auto* pipe = endpoint.Pipe();
        palm.send = [&](const QByteArray& bytes) {
            for (char byte : bytes) pipe->DeviceToHost(reinterpret_cast<const uint8_t*>(&byte), 1);
        };
        palm.start();
        CHECK(until([&] {
            uint8_t packet[37];
            auto n = pipe->HostToDevice(packet, sizeof(packet));
            if (n) palm.receive({reinterpret_cast<const char*>(packet), qsizetype(n)});
            return palm.held || status().syncs > before;
        }));
        CHECK(palm.lineRate == 9600 && status().transport == "infrared");
        if (interrupted) {
            CHECK(palm.held && !palm.ended);
            pipe->Close();
        } else CHECK(palm.ended && succeeded());
        endpoint.Stop();
    }
    return true;
}

bool palmWriteSafety() {
    using namespace frondSync;
    struct Wire : PacketLink {
        Bytes request;
        bool Send(const Bytes& data) override { request = data; return true; }
        bool Receive(Bytes& data, int) override { data = DlpResponse(request.front(), 0, {}); return true; }
        std::string Name() const override { return "netsync"; }
    } wire;
    DlpClient dlp(wire);
    PalmDb db;
    db.name = "TestInstall";
    db.creator = FourCc("TEST");
    db.type = FourCc("DATA");
    PalmRecord record;
    record.uid = 1;
    record.data = {1};
    uint32_t uid{};
    for (int category = 0; category < 16; ++category) {
        record.attributes = recSecret | category;
        CHECK(!dlp.WriteRecord(1, 0, record, uid));
        std::vector<DlpArg> args;
        uint8_t function{};
        CHECK(DlpParseRequest(wire.request, function, args) && args.size() == 1);
        CHECK(args[0].data[6] == recSecret && args[0].data[7] == category);
    }
    db.records = {record};
    auto& r = db.records.front();
    r.data.resize(65491);
    CHECK(palmWriteProblem(db, 0, false).empty() && !dlp.WriteRecord(1, 0, r, uid));
    CHECK(wire.request.size() == 65505);
    r.data.push_back(1);
    wire.request.clear();
    CHECK(!palmWriteProblem(db, 0, false).empty() && dlp.WriteRecord(1, 0, r, uid) == dlpErrSize && wire.request.empty());
    CHECK(palmWriteProblem(db, 0, true).empty() && !palmWriteProblem(db, 100, true).empty());
    db.attributes = dbResource;
    r.type = FourCc("code");
    r.data.resize(65489);
    CHECK(palmWriteProblem(db, 0, false).empty() && !dlp.WriteResource(1, r));
    r.data.push_back(1);
    CHECK(!palmWriteProblem(db, 0, false).empty());
    r.data.clear();
    CHECK(palmWriteProblem(db, 0, false).find("code 0") != std::string::npos);
    db.attributes = 0;
    db.records = {record, record};
    db.records[0].data.clear();
    db.records[1].uid = 2;
    Bytes bytes;
    std::string error;
    PalmDb read;
    CHECK(db.Write(bytes) && PalmDb::Read(bytes, read, error));
    CHECK(read.records[0].data.empty() && read.records[1].data == record.data);
    CHECK(!palmWriteProblem(read, 0, false).empty());

    // Swap two directory entries while leaving the payloads in place.
    PalmDb unordered = db;
    unordered.records.insert(unordered.records.begin(), record);
    unordered.records.front().uid = 3;
    Bytes other;
    CHECK(unordered.Write(other));
    std::swap_ranges(other.begin()+78, other.begin()+86, other.begin()+94);
    CHECK(!PalmDb::Read(other, read, error));
    unordered.records[1].data = {2};
    CHECK(unordered.Write(other));
    std::swap_ranges(other.begin()+78, other.begin()+86, other.begin()+94);
    CHECK(PalmDb::Read(other, read, error) && read.records.at(1).data == Bytes{2});

    TestProfile profile("Unsafe installs");
    SyncProfile store;
    CHECK(store.Open(profile.folder.toStdString(), error));
    InstallItem item;
    CHECK(store.QueueInstall(dan.key.toStdString(), "Empty.pdb", bytes, item, error));
    db.name = "Duplicate";
    db.records = {record, record};
    CHECK(db.Write(bytes) && store.QueueInstall(dan.key.toStdString(), "Duplicate.pdb", bytes, item, error));
    Session session;
    CHECK(session.listen(profile.target(dan)));
    NetworkPalm palm(0x1234, "Dan");
    palm.databases = {"TestInstall", "Duplicate"};
    CHECK(until([&] { return session.stopped; }) && palm.ended);
    CHECK(!palm.count(dlpDeleteDB) && !palm.count(dlpCreateDB) && !palm.count(dlpWriteRecord));
    const auto queue = store.InstallQueue();
    CHECK(queue.size() == 2 && queue[0].state == "failed" && queue[1].state == "failed");
    CHECK(queue[0].message.find("empty record") != std::string::npos && queue[1].message.find("same ID") != std::string::npos);
    return true;
}

bool txRecovery() {
    using namespace frondSync;
    TestProfile profile("TX recovery");
    Session session;
    CHECK(session.listen(profile.target(dan)));
    session.connection.requestStop();
    CHECK(until([&] { return session.stopped; }, stopMs));

    SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(), error));
    PalmDb db;
    db.name = "TestInstall";
    db.creator = FourCc("TEST");
    db.type = FourCc("DATA");
    Bytes file;
    InstallItem item;
    CHECK(db.Write(file) && store.QueueInstall(dan.key.toStdString(), "Test.pdb", file, item, error));
    for (int pass = 0; pass < 5; ++pass) {
        session.stopped = false;
        CHECK(session.listen(profile.target(dan)));
        NetworkPalm palm(0x1234, "Dan");
        palm.databases = {"TXData"};
        palm.recordCount = 87;
        if (pass < 3) {
            palm.stallAtRecord = 86;
            CHECK(until([&] { return palm.held || session.stopped; }, 15000));
            if (!palm.held) qWarning() << status().Describe().c_str() << palm.count(dlpReadRecord) << session.connection.leftOut();
            CHECK(palm.held && palm.count(dlpReadRecord) == 87);
            if (!pass) session.connection.requestStop();
            if (pass == 2) palm.socket.abort();
            CHECK(until([&] { return session.stopped; }, pass ? 25000 : stopMs));
            if (pass) CHECK(failed());
        } else {
            CHECK(until([&] { return session.stopped; }, 15000));
            CHECK(succeeded() && palm.ended && palm.count(dlpReadRecord) == (pass == 3 ? 87 : 0) && session.connection.leftOut().isEmpty());
        }
        CHECK(palm.count(dlpCreateDB) == (pass == 0) && store.InstallQueue(true).empty());
    }
    return true;
}

bool palmSampleFormats() {
    using namespace frondSync;
    for (auto format : {PalmPimFormat::classic, PalmPimFormat::garnet}) {
        for (const auto& row : syncSample::records()) {
            Bytes bytes;
            std::string error;
            PimRecord decoded;
            CHECK(EncodePalmPim(row, format, bytes, error));
            CHECK(DecodePalmPim(row.kind, format, bytes, decoded, error));
            CHECK(syncSample::containsFields(decoded, row));
        }
    }
    return true;
}

// Neither an empty Palm nor a guest file exchange should change the profile's records.
bool sampleSessions(bool palm) {
    TestProfile profile(palm ? "Sample Palm" : "Sample Mobile");
    frondSync::SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(), error) && syncSample::seed(store, profile.folder));
    if (!palm) {
        CHECK(!frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true).empty());
    }
    for (int pass = 0; pass < 3; ++pass) {
        Session session;
        if (palm) {
            CHECK(session.listen(profile.target(dan)));
            NetworkPalm device(0x1234, "Dan");
            if (!pass) device.cutOnCall = 1;
            CHECK(until([&] { return session.stopped; }));
            CHECK(pass ? succeeded() && device.ended : failed() && device.calls.size() == 1);
        } else {
            QObject::connect(&session.connection, &DeviceConnection::partnershipRequested,
                             [] { frondSync::SyncManager::Get().AnswerPartnership(false); });
            const Handheld known{"winmo:" + QString("ab").repeated(16), "Sam"};
            CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target(known), {}, local, local).isEmpty());
            MobileSimulator device(19990);
            if (!pass) device.cutOnCall = 1;
            CHECK(until([&] { return session.stopped; }));
            CHECK(pass ? succeeded() && device.operations.contains(0x1a) : failed() && device.operations.size() == 1);
            CHECK(device.program.isEmpty());
        }
        CHECK(syncSample::intact(store, profile.folder));
    }
    return true;
}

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

// Over IP with a password. The answers are given in turn, and an empty one cancels. With none left the question stays open.
struct LockedSession : Session {
    QStringList answers;
    QList<QPair<QString, int>> asked;  // the name and the wrong tries
    int passwordsClosed{0}, unlocks{0}, unlocksEnded{0}, partnerships{0};
    bool partnership{true};  // whether the partnership question gets an answer
    QString lastStatus;
    std::unique_ptr<MobileSimulator> mobile;
    static constexpr uint32_t key = 0x5a;

    LockedSession(uint32_t lockState, const QStringList& answers, const QString& password = "secret") : answers(answers) {
        QObject::connect(&connection, &DeviceConnection::statusChanged, [this](const QString& text) { lastStatus = text; });
        QObject::connect(&connection, &DeviceConnection::passwordQuestionClosed, [this] { ++passwordsClosed; });
        QObject::connect(&connection, &DeviceConnection::unlockWaitStarted, [this] { ++unlocks; });
        QObject::connect(&connection, &DeviceConnection::unlockWaitEnded, [this] { ++unlocksEnded; });
        QObject::connect(&connection, &DeviceConnection::partnershipRequested, [this] {
            ++partnerships;
            if (partnership) frondSync::SyncManager::Get().AnswerPartnership(false);
        });
        QObject::connect(&connection, &DeviceConnection::passwordQuestion, [this](const QString& name, int wrongTries) {
            asked.append({name, wrongTries});
            if (!this->answers.isEmpty()) answer(this->answers.takeFirst());
        });
        this->lockState = lockState;
        this->password = password;
    }
    // A copy of its own, as it's wiped.
    void answer(const QString& given) {
        QString text(given.constData(), given.size());
        connection.answerPassword(text);
    }
    bool open(const TestProfile& profile) {
        const auto error = connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local);
        if (!error.isEmpty()) qCritical().noquote() << error;
        mobile = std::make_unique<MobileSimulator>(19990);
        mobile->lockState = lockState;
        mobile->password = password;
        return error.isEmpty();
    }
    bool waitForStop(int time = hangMs) { return until([&] { return stopped; }, time) && !connection.isOpen(); }

 private:
    uint32_t lockState;
    QString password;
};

// Windows Mobile 5 takes the password from the computer, and the sync goes on after it.
bool mobilePassword() {
    using Asked = QList<QPair<QString, int>>;
    TestProfile profile("Mobile password");
    CHECK(!frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true).empty());
    {
        LockedSession session(LockedSession::key, {"secret"});
        CHECK(session.open(profile) && session.waitForStop() && succeeded());
        CHECK(session.asked == Asked({{"Sam", 0}}) && session.passwordsClosed == 1 && !session.unlocks);
        CHECK(session.mobile->rightPasswords == 1 && !session.mobile->wrongPasswords && session.mobile->folders == 1 && session.mobile->lists == 1);
        CHECK(!session.connection.passwordCancelled() && session.partnerships == 1);
    }
    {
        LockedSession session(LockedSession::key, {"wrong", "secret"});
        CHECK(session.open(profile) && session.waitForStop() && succeeded());
        CHECK(session.asked == Asked({{"Sam", 0}, {"Sam", 1}}));
        CHECK(session.mobile->rightPasswords == 1 && session.mobile->wrongPasswords == 1 && session.mobile->folders == 1);
    }
    {
        // One that's too long isn't sent, and is asked for again.
        const QString longest(39, 'y');
        LockedSession session(LockedSession::key, {longest + 'y', longest}, longest);
        CHECK(session.open(profile) && session.waitForStop() && succeeded());
        CHECK(session.asked == Asked({{"Sam", 0}, {"Sam", 0}}) && session.mobile->rightPasswords == 1 && !session.mobile->wrongPasswords);
    }
    for (const bool afterWrong : {false, true}) {
        LockedSession session(LockedSession::key, afterWrong ? QStringList{"wrong", ""} : QStringList{""});
        CHECK(session.open(profile) && session.waitForStop() && failed() && session.connection.passwordCancelled());
        CHECK(session.asked.size() == 1 + afterWrong && !session.mobile->rightPasswords && session.mobile->wrongPasswords == afterWrong);
        CHECK(session.mobile->unread().isEmpty() && !session.mobile->versions);
    }
    // Disconnect while the question is open, and while the handheld checks an answer.
    for (const bool sent : {false, true}) {
        LockedSession session(LockedSession::key, sent ? QStringList{"secret"} : QStringList{});
        CHECK(session.open(profile));
        session.mobile->muteReply = true;
        CHECK(until([&] { return session.stopped || (sent ? session.mobile->rightPasswords : session.asked.size()) == 1; }) && !session.stopped);
        CHECK(!session.connection.syncing() && session.connection.checkingPassword() == sent);
        session.connection.requestStop();
        CHECK(session.waitForStop(stopMs) && failed() && !session.connection.passwordCancelled() && session.passwordsClosed == 1);
        session.answer("secret");
        CHECK(session.mobile->rightPasswords == sent && session.mobile->unread().isEmpty());
    }
    return true;
}

// Windows Mobile 6 only takes it on its own screen.
bool mobileUnlock(bool phone = false) {
    TestProfile profile(phone ? "Phone unlock" : "Mobile unlock");
    CHECK(!frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true).empty());
    enum { unlocked, refused, cancelled, stopping };
    for (const int how : {unlocked, refused, cancelled, stopping}) {
        LockedSession session(UINT32_MAX, {});
        CHECK(session.open(profile));
        if (phone) {
            session.mobile->platform = "SmartPhone";
            session.mobile->model = "Keypad";
        }
        CHECK(until([&] { return session.stopped || (session.unlocks && session.mobile->unlockScreens); }) && !session.stopped);
        CHECK(!until([&] { return session.stopped || session.unlocksEnded; }, 300) && !session.connection.syncing());
        if (how == unlocked) session.mobile->unlock();
        else if (how == refused) session.mobile->unlock(false);
        else if (how == cancelled) session.connection.cancelUnlock();
        else session.connection.stop();
        CHECK(session.waitForStop(how == unlocked ? hangMs : stopMs) && session.unlocks == 1 && session.unlocksEnded == 1);
        CHECK(succeeded() == (how == unlocked) && session.connection.passwordCancelled() == (how == cancelled));
        CHECK(session.mobile->unlockScreens == 1 && session.asked.isEmpty() && session.mobile->folders == (how == unlocked));
        if (how == refused) CHECK(status().message == "The handheld wasn't unlocked. Connect it again.");
        if (how == cancelled) CHECK(status().message == "Sync cancelled." && session.mobile->unread().isEmpty());
        // Too late, and the next connection starts clean.
        session.connection.cancelUnlock();
        CHECK(session.connection.passwordCancelled() == (how == cancelled));
    }
    return true;
}

// A handheld that starts over leaves its old connections open. Its new one ends the session and gets nothing from it.
bool mobileRestart() {
    TestProfile profile("Mobile restart");
    {
        // Before the first one has said anything.
        LockedSession session(0, {});
        CHECK(session.connection.start(DeviceConnection::Mode::activeSync, profile.target(mobileHandheld), {}, local, local).isEmpty());
        QTcpSocket first, second;
        first.connectToHost(local, 19990);
        CHECK(until([&] { return session.connection.answered(); }));
        second.connectToHost(local, 19990);
        CHECK(session.waitForStop(stopMs) && failed() && session.lastStatus == "The handheld disconnected.");
        CHECK(until([&] { return second.state() == QAbstractSocket::UnconnectedState; }, stopMs) && second.readAll().isEmpty());
    }
    enum { question, answering, checking, unlocking, syncing };
    for (const int when : {question, answering, checking, unlocking, syncing}) {
        LockedSession session(when == unlocking ? UINT32_MAX : when == syncing ? 0 : LockedSession::key,
                              when == checking ? QStringList{"secret"} : QStringList{});
        session.partnership = false;
        CHECK(session.open(profile));
        session.mobile->muteReply = true;
        CHECK(until([&] {
            return session.stopped || (when == checking ? session.mobile->rightPasswords : when == unlocking ? session.unlocks
                                       : when == syncing ? session.partnerships : int(session.asked.size()));
        }) && !session.stopped);
        QTcpSocket fresh;
        fresh.connectToHost(local, 19990);
        if (when == answering) {
            // The answer comes before the new connection has been looked at.
            CHECK(fresh.waitForConnected(stopMs));
            session.answer("secret");
        }
        CHECK(session.waitForStop(stopMs) && failed() && session.lastStatus == "The handheld disconnected.");
        CHECK(until([&] { return fresh.state() == QAbstractSocket::UnconnectedState; }, stopMs) && fresh.readAll().isEmpty());
        CHECK(session.passwordsClosed == (when <= checking) && session.unlocksEnded == (when == unlocking));
        CHECK(!session.connection.passwordCancelled() && session.asked.size() == (when <= checking));
        session.answer("secret");
        if (when == question) CHECK(!session.mobile->rightPasswords);
        CHECK(!session.connection.isOpen() && session.mobile->control.state() != QAbstractSocket::ConnectingState);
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
    bool add(const QString& socket, const QByteArray& serial, const QString& tty, const QByteArray& product = "1016",
             const QByteArray& vendor = "03f0", int numberOfInterface = 0) {
        const auto device = folder.path() + '/' + socket;
        const auto write = [&](const char* name, const QByteArray& text) {
            QFile file(device + '/' + name);
            return file.open(QIODevice::WriteOnly) && file.write(text + '\n') > 0;
        };
        const auto interface = device + '/' + socket + ":1." + QString::number(numberOfInterface);
        const auto driver = folder.path() + "/drivers/ipaq";
        return QDir().mkpath(driver) && QDir().mkpath(interface + '/' + tty) &&
               QFile::link(driver, interface + "/driver") && write("idVendor", vendor) && write("idProduct", product) &&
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
        CHECK(usb.add("3-5", serial, "ttyUSB3"));
        const auto link = usb.folder.path() + "/3-5/3-5:1.0/driver";
        CHECK(QFile::remove(link) && QFile::link(usb.folder.path() + "/drivers", link));
        const auto ports = pocketPcPorts(usb.folder.path());
        CHECK(ports.size() == 3 && ports.last().manual);
        const auto found = choosePocketPc(ports, {}, false, problem);
        CHECK(found && !found->newer && found->socket == "3-3.2" && found->path == (swapped ? "/dev/ttyUSB0" : "/dev/ttyUSB1"));
        CHECK(choosePocketPc(ports, "3-3.2", false, problem));
        // The newer one is never taken, even in the saved port.
        CHECK(!choosePocketPc(ports, "3-1", false, problem) && problem.contains("newer Windows Mobile"));
        // And the other way round.
        const auto mobile = choosePocketPc(ports, {}, true, problem);
        CHECK(mobile && mobile->newer && mobile->socket == "3-1" && mobile->path == (swapped ? "/dev/ttyUSB1" : "/dev/ttyUSB0"));
        CHECK(choosePocketPc(ports, "3-1", true, problem) && problem.isEmpty());
        CHECK(!choosePocketPc(ports, "3-3.2", true, problem) && problem.endsWith("Add it as Pocket PC 2003."));
        CHECK(!choosePocketPc(ports, "3-9", true, problem) && problem.startsWith("The handheld isn't in USB port 3-9."));
    }
    UsbTree other;
    CHECK(other.add("3-6", "serial", "ttyUSB7", "5678", "1234", 2));
    const auto explicitPorts = pocketPcPorts(other.folder.path());
    for (bool mobile : {false, true}) {
        CHECK(!choosePocketPc(explicitPorts, {}, mobile, problem));
        CHECK(!choosePocketPc(explicitPorts, "3-6", mobile, problem));
        const auto selected = choosePocketPc(explicitPorts, "3-6:1.2 (1234:5678)", mobile, problem);
        CHECK(selected && selected->interface == 2 && selected->path == "/dev/ttyUSB7");
    }
    UsbTree newer;
    CHECK(newer.add("3-1", serial, "ttyUSB0"));
    CHECK(!choosePocketPc(pocketPcPorts(newer.folder.path()), {}, false, problem) && problem.contains("newer Windows Mobile"));
    UsbTree two;
    CHECK(two.add("3-1", {}, "ttyUSB0") && two.add("3-2", {}, "ttyUSB1"));
    const auto ports = pocketPcPorts(two.folder.path());
    CHECK(!choosePocketPc(ports, {}, false, problem) && problem.startsWith("More than one"));
    CHECK(choosePocketPc(ports, "3-2", false, problem) && choosePocketPc(ports, "3-2", false, problem)->path == "/dev/ttyUSB1");
    CHECK(!choosePocketPc({}, {}, false, problem) && problem.startsWith("No older Pocket PC"));
    CHECK(!choosePocketPc({}, {}, true, problem) && problem.contains("PPP or RNDIS"));
    UsbTree both;
    CHECK(both.add("3-1", serial, "ttyUSB0") && both.add("3-2", serial, "ttyUSB1"));
    CHECK(!choosePocketPc(pocketPcPorts(both.folder.path()), {}, true, problem) && problem.startsWith("More than one Windows Mobile handheld"));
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
    DeviceConnection::Mode mode{DeviceConnection::Mode::pocketPc};
    std::string rulesId;
    bool sendMemos{false}, includePrivate{false};
    int partnerships{0};                    // times the partnership question came
    int unasked{0};                         // changes on the handheld before it came
    std::optional<bool> partnership{false};  // the answer to it, or none to leave it open
    PocketPcSession() {
        QObject::connect(&connection, &DeviceConnection::partnershipRequested, [this] {
            ++partnerships;
            unasked = device.changes;
            if (partnership) frondSync::SyncManager::Get().AnswerPartnership(*partnership);
        });
    }
    bool open(const TestProfile& profile, const Handheld& expected = pocketPc) {
        stopped = false;
        connection.setPocketPcOpen(device.opener());
        auto target = profile.target(expected);
        target.sendMemos = sendMemos;
        target.includePrivate = includePrivate;
        target.rulesId = rulesId;
        const auto error = connection.start(mode, target, {}, {}, {});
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
    {
        // A newer handheld never gets the answer again by itself. The older one stands in for it.
        PasswordSession session({"secret"});
        session.mode = DeviceConnection::Mode::windowsMobileUsb;
        session.connection.setHandheldKind(handheldKind(false));
        session.device.refuse990 = true;
        CHECK(session.open(profile) && until([&] { return session.stopped || session.asked.size() == 2; }, pingMs) && !session.stopped);
        CHECK(session.asked[1].wrongTries == 0 && session.device.rightPasswords == 1 && session.device.greetings == 2);
        session.device.refuse990 = false;
        session.answer("secret");
        CHECK(session.waitForStop() && succeeded() && !session.device.wrongPasswords);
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

bool exchangeCapacity() {
    for (int count : {1024, 1025}) {
        TestProfile profile("Folder capacity " + std::to_string(count));
        const auto folder = QString::fromStdString(frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true));
        CHECK(!folder.isEmpty());
        QFile local(folder + "/local.txt");
        CHECK(local.open(QIODevice::WriteOnly) && local.write("keep") == 4);
        local.close();
        PocketPcSession session;
        for (int i = 0; i < count; ++i)
            session.device.store(QString("\\My Documents\\Frond Sync\\file%1.txt").arg(i), "keep");
        const auto before = session.device.stored();
        CHECK(session.open(profile) && until([&] { return session.stopped; }));
        CHECK(session.connection.leftOut().contains("too many files", Qt::CaseInsensitive));
        CHECK(session.device.stored() == before && QDir(folder).entryList(QDir::Files).size() == 1);
    }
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
    for (const int link : {1, 2}) {
        session.device.writes = 0;
        CHECK(session.open(profile) && !session.connection.syncing());
        CHECK(until([&] { return session.stopped; }));
        if (!succeeded()) qCritical("%s", status().message.c_str());
        CHECK(succeeded() && session.partnerships == link && !session.questions && session.connection.leftOut().isEmpty());
        CHECK(QString::fromStdString(status().message).contains("Connected as a guest.") && session.device.storedRegistry().isEmpty());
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

// Nothing is written before the answer. A guest gets no partnership, and one that is set up isn't asked about again.
bool pocketPcPartnership() {
    TestProfile profile("Pocket PC partnership");
    // Files are synced after the question.
    CHECK(!frondSync::ActiveSyncFilesFolder(profile.folder.toStdString(), true).empty());
    {
        // Records have tests of their own.
        std::string error;
        frondSync::SyncProfile store;
        CHECK(store.Open(profile.folder.toStdString(), error));
        for (const auto kind : {frondSync::PimKind::contacts, frondSync::PimKind::calendar, frondSync::PimKind::tasks, frondSync::PimKind::memos})
            CHECK(store.SetPimAction(pocketPc.key.toStdString(), kind, frondSync::PimAction::skip, error));
    }
    const auto words = PocketPcSimulator::words;
    const auto slot = [](int number) { return PocketPcSimulator::partners + QString("\\P%1\\").arg(number); };
    const auto message = [] { return QString::fromStdString(status().message); };
    // Another computer has the first slot.
    QMap<QString, QByteArray> registry{{slot(1) + "PId", words({4, 77})}};
    {
        PocketPcSession session;
        session.device.setRegistry(registry);
        session.partnership.reset();
        CHECK(session.open(profile) && until([&] { return session.partnerships || session.stopped; }));
        CHECK(!until([&] { return session.stopped || session.device.changes; }, 500) && session.partnerships == 1);
        session.connection.stop();
        CHECK(failed() && !session.device.changes);
    }
    {
        // The handheld starts over after the answer, which isn't kept for the new session.
        PocketPcSession session;
        session.device.setRegistry(registry);
        const auto restart = QObject::connect(&session.connection, &DeviceConnection::partnershipRequested, [&] { session.device.recradle(); });
        CHECK(session.open(profile) && until([&] { return session.partnerships == 1 || session.stopped; }));
        QObject::disconnect(restart);
        CHECK(until([&] { return session.stopped; }) && succeeded() && message().contains("Connected as a guest."));
        CHECK(session.partnerships == 2 && session.device.greetings == 2 && session.device.storedRegistry() == registry);
    }
    PocketPcSession session;
    session.device.setRegistry(registry);
    session.partnership = true;
    CHECK(session.open(profile) && until([&] { return session.stopped; }) && succeeded());
    CHECK(session.partnerships == 1 && !session.unasked && message().contains("Desktop partnership verified."));
    const auto paired = session.device.storedRegistry();
    CHECK(paired.size() == 4 && paired.contains(slot(2) + "PId") && paired.contains(slot(2) + "PName"));
    CHECK(paired.value(slot(1) + "PId") == words({4, 77}) && paired.value(PocketPcSimulator::partners + "\\PCur") == words({4, 2}));
    CHECK(session.open(profile) && until([&] { return session.stopped; }) && succeeded());
    CHECK(session.partnerships == 1 && message().contains("Desktop partnership verified.") && session.device.storedRegistry() == paired);
    CHECK(session.connection.leftOut().isEmpty() && session.connection.upToDate());
    // Both slots belong to others, so there's nothing to ask.
    registry[slot(2) + "PId"] = words({4, 78});
    session.device.setRegistry(registry);
    CHECK(session.open(profile) && until([&] { return session.stopped; }) && succeeded());
    CHECK(session.partnerships == 1 && message().count("Both partnerships") == 1 && session.device.storedRegistry() == registry);
    CHECK(session.connection.leftOut() == "Both partnerships on the handheld belong to other computers. Delete one there to sync Pocket Outlook.");
    CHECK(!session.connection.upToDate());
    return true;
}

// The TIME_ZONE_INFORMATION of a handheld 5 hours behind UTC all year.
const QByteArray handheldZone = PocketPcSimulator::words({300}) + QByteArray(168, '\0');

// The handheld's zone, which an appointment is read and made with and which isn't sent.
frondSync::RraValue appointmentZone() {
    return *frondSync::RraZone(frondSync::AirSyncBase64({handheldZone.begin(), handheldZone.end()}));
}

// A record as the handheld has it, over what it had before.
QByteArray handheldRecord(frondSync::PimKind kind, const std::map<std::string, std::string>& fields, const QByteArray& before = {}) {
    using frondSync::PimKind;
    frondSync::RraRecord record;
    std::string error;
    if (!before.isEmpty()) frondSync::DecodeRraRecord({before.begin(), before.end()}, record, error);
    frondSync::PimRecord from;
    from.kind = kind;
    from.fields = fields;
    if (kind == PimKind::calendar) record.values.push_back(appointmentZone());
    (kind == PimKind::contacts ? frondSync::EditRraContact : kind == PimKind::tasks ? frondSync::EditRraTask : frondSync::EditRraAppointment)(record, from);
    record.values.erase(std::remove_if(record.values.begin(), record.values.end(), [](const auto& value) { return value.id == frondSync::rraZoneId; }), record.values.end());
    const auto bytes = frondSync::EncodeRraRecord(record);
    return {reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size())};
}
QByteArray handheldContact(const std::map<std::string, std::string>& fields, const QByteArray& before = {}) {
    return handheldRecord(frondSync::PimKind::contacts, fields, before);
}

// "First Last, company" of each, sorted.
QStringList names(const std::vector<frondSync::PimRecord>& contacts) {
    QStringList all;
    for (const auto& contact : contacts) {
        const auto field = [&](const char* name) {
            const auto at = contact.fields.find(name);
            return at == contact.fields.end() ? QString{} : QString::fromStdString(at->second);
        };
        all += field("firstName") + ' ' + field("lastName") + ", " + field("company");
    }
    all.sort();
    return all;
}
QStringList names(PocketPcSimulator& device) {
    std::vector<frondSync::PimRecord> contacts;
    for (const auto& data : device.storedRecords(PocketPcSimulator::contacts)) {
        frondSync::RraRecord record;
        std::string error;
        contacts.emplace_back();
        if (!frondSync::DecodeRraRecord({data.begin(), data.end()}, record, error)) return {QString::fromStdString(error)};
        frondSync::ApplyRraContact(record, contacts.back());
    }
    return names(contacts);
}

// "Summary date start end" of appointments and "Summary due" of tasks, sorted.
QStringList plans(const std::vector<frondSync::PimRecord>& records) {
    QStringList all;
    for (const auto& record : records) {
        QStringList parts;
        for (const auto* name : {"summary", "date", "startTime", "endTime", "dueDate"})
            if (const auto at = record.fields.find(name); at != record.fields.end() && !at->second.empty()) parts += QString::fromStdString(at->second);
        all += parts.join(' ');
    }
    all.sort();
    return all;
}
QStringList plans(PocketPcSimulator& device, PocketPcSimulator::Type type) {
    std::vector<frondSync::PimRecord> records;
    for (const auto& data : device.storedRecords(type)) {
        frondSync::RraRecord record;
        std::string error;
        records.emplace_back();
        if (!frondSync::DecodeRraRecord({data.begin(), data.end()}, record, error)) return {QString::fromStdString(error)};
        if (type == PocketPcSimulator::appointments) record.values.push_back(appointmentZone());
        (type == PocketPcSimulator::tasks ? frondSync::ApplyRraTask : frondSync::ApplyRraAppointment)(record, records.back(), nullptr);
    }
    return plans(records);
}

struct OutlookSession : PocketPcSession {
    TestProfile profile;
    frondSync::SyncProfile store;
    explicit OutlookSession(const std::string& name) : profile(name) {
        std::string error;
        if (!store.Open(profile.folder.toStdString(), error)) qFatal("%s", error.c_str());
        partnership = true;
    }
    bool sync() {
        const bool done = open(profile) && until([&] { return stopped; });
        if (done && !succeeded()) qWarning("%s", status().message.c_str());
        return done && succeeded();
    }
    frondSync::PimRecord save(frondSync::PimKind kind, const std::map<std::string, std::string>& fields, frondSync::PimRecord record = {}) {
        std::string error;
        record.kind = kind;
        for (const auto& [name, value] : fields) record.fields[name] = value;
        if (!store.SavePimRecord(record, error)) qFatal("%s", error.c_str());
        return record;
    }
    std::vector<frondSync::PimRecord> contacts() { return store.PimRecords(frondSync::PimKind::contacts); }
    std::optional<frondSync::PimRecord> contact(const std::string& lastName) {
        for (const auto& each : contacts())
            if (const auto at = each.fields.find("lastName"); at != each.fields.end() && at->second == lastName) return each;
        return {};
    }
    static bool says(const char* text) { return status().message.find(text) != std::string::npos; }
    bool logged(const QString& text) {
        for (const auto& entry : store.LogEntries({}))
            if (QString::fromStdString(entry.text).contains(text)) return true;
        return false;
    }
};

// Contacts go both ways with a partnership. A guest gets none, and the profile's own memos stay as they are.
bool pocketPcContacts() {
    using frondSync::PimKind;
    OutlookSession session("Pocket PC contacts");
    auto& device = session.device;
    const auto rene = device.addRecord(PocketPcSimulator::contacts, handheldContact({{"firstName", "René"}, {"lastName", "Côté"}, {"company", "Garage"}}));
    session.save(PimKind::contacts, {{"firstName", "Zoë"}, {"lastName", "Made"}, {"company", "Bakery"}});
    const auto memo = session.save(PimKind::memos, {{"text", "Shovel"}});

    session.partnership = false;
    CHECK(session.sync() && !device.replications && session.contacts().size() == 1 && device.storedRecords(PocketPcSimulator::contacts).size() == 1);

    session.partnership = true;
    const QStringList both{"René Côté, Garage", "Zoë Made, Bakery"};
    CHECK(session.sync() && session.says("1 to the device, 1 from it, 0 deleted"));
    CHECK(names(session.contacts()) == both && names(device) == both && session.connection.leftOut().isEmpty());

    // Nothing has changed since.
    const auto writes = device.recordWrites.load();
    const auto before = device.storedRecords(PocketPcSimulator::contacts);
    const auto had = session.contacts();
    CHECK(session.sync() && session.says("0 to the device, 0 from it, 0 deleted"));
    CHECK(device.recordWrites == writes && device.storedRecords(PocketPcSimulator::contacts) == before);
    const auto now = session.contacts();
    CHECK(std::equal(now.begin(), now.end(), had.begin(), had.end(), [](const auto& a, const auto& b) {
        return a.id == b.id && a.revision == b.revision && a.fields == b.fields;
    }));

    // Changed on each side.
    device.changeRecord(PocketPcSimulator::contacts, rene, handheldContact({{"firstName", "René"}, {"lastName", "Côté"}, {"company", "Shipyard"}}, before.value(rene)));
    session.save(PimKind::contacts, {{"company", "Library"}}, *session.contact("Made"));
    const QStringList changed{"René Côté, Shipyard", "Zoë Made, Library"};
    CHECK(session.sync() && session.says("1 to the device, 1 from it, 0 deleted"));
    CHECK(names(session.contacts()) == changed && names(device) == changed);

    // Deleted on each side.
    std::string error;
    const auto made = *session.contact("Made");
    CHECK(session.store.DeletePimRecord(made.id, made.revision, error));
    device.removeRecord(PocketPcSimulator::contacts, rene);
    device.addRecord(PocketPcSimulator::contacts, handheldContact({{"firstName", "Ann"}, {"lastName", "Stays"}}));
    CHECK(session.sync() && session.says("0 to the device, 1 from it, 2 deleted"));
    CHECK(names(session.contacts()) == QStringList{"Ann Stays, "} && names(device) == names(session.contacts()) && device.recordDeletes == 1);

    CHECK(!device.unknown && session.partnerships == 2);
    const auto kept = session.store.FindPimRecord(memo.id);
    CHECK(kept && !kept->deleted && kept->revision == memo.revision && kept->fields == memo.fields);
    return true;
}

// The calendar and tasks go both ways with the contacts, over one pair of connections.
bool pocketPcCalendarAndTasks() {
    using frondSync::PimKind;
    using Simulator = PocketPcSimulator;
    OutlookSession session("Pocket PC calendar and tasks");
    auto& device = session.device;
    device.setRegistry({{"Time\\TimeZoneInformation", Simulator::words({3}) + handheldZone}});
    const auto dentist = device.addRecord(Simulator::appointments, handheldRecord(PimKind::calendar,
        {{"summary", "Dentist"}, {"date", "2027-01-15"}, {"startTime", "10:00"}, {"endTime", "11:00"}}));
    const auto shovel = device.addRecord(Simulator::tasks, handheldRecord(PimKind::tasks, {{"summary", "Shovel"}, {"dueDate", "2027-01-16"}}));
    device.addRecord(Simulator::contacts, handheldContact({{"lastName", "Côté"}}));
    auto meeting = session.save(PimKind::calendar, {{"summary", "Meeting"}, {"date", "2027-01-18"}, {"startTime", "20:00"}, {"endTime", "21:30"}});
    auto sweep = session.save(PimKind::tasks, {{"summary", "Sweep"}, {"dueDate", "2027-01-19"}});
    const auto calendar = [&] { return plans(session.store.PimRecords(PimKind::calendar)); };
    const auto tasks = [&] { return plans(session.store.PimRecords(PimKind::tasks)); };
    const auto same = [&] { return calendar() == plans(device, Simulator::appointments) && tasks() == plans(device, Simulator::tasks); };

    CHECK(session.sync() && session.says("2 to the device, 3 from it, 0 deleted") && device.replications == 1);
    CHECK(session.connection.leftOut().isEmpty() && session.connection.upToDate());
    CHECK(calendar() == QStringList({"Dentist 2027-01-15 10:00 11:00", "Meeting 2027-01-18 20:00 21:30"}));
    CHECK(tasks() == QStringList({"Shovel 2027-01-16", "Sweep 2027-01-19"}) && same());

    const auto writes = device.recordWrites.load();
    CHECK(session.sync() && session.says("0 to the device, 0 from it, 0 deleted") && device.recordWrites == writes && same());

    // Changed on each side, and one task on both.
    device.changeRecord(Simulator::appointments, dentist, handheldRecord(PimKind::calendar,
        {{"summary", "Dentist"}, {"date", "2027-01-15"}, {"startTime", "13:00"}, {"endTime", "14:00"}}, device.storedRecords(Simulator::appointments)[dentist]));
    device.changeRecord(Simulator::tasks, shovel, handheldRecord(PimKind::tasks,
        {{"summary", "Shovel there"}, {"dueDate", "2027-01-16"}}, device.storedRecords(Simulator::tasks)[shovel]));
    meeting = session.save(PimKind::calendar, {{"startTime", "19:00"}}, *session.store.FindPimRecord(meeting.id));
    sweep = session.save(PimKind::tasks, {{"dueDate", "2027-01-20"}}, *session.store.FindPimRecord(sweep.id));
    for (const auto& each : session.store.PimRecords(PimKind::tasks))
        if (each.id != sweep.id) session.save(PimKind::tasks, {{"summary", "Shovel here"}}, each);
    CHECK(session.sync() && session.says("1 conflicts kept as copies") && session.connection.leftOut().isEmpty());
    CHECK(calendar() == QStringList({"Dentist 2027-01-15 13:00 14:00", "Meeting 2027-01-18 19:00 21:30"}));
    CHECK(tasks() == QStringList({"Shovel here 2027-01-16", "Shovel there 2027-01-16", "Sweep 2027-01-20"}) && same());

    // Deleted on each side.
    std::string error;
    meeting = *session.store.FindPimRecord(meeting.id);
    CHECK(session.store.DeletePimRecord(meeting.id, meeting.revision, error));
    // The handheld keeps its original ID. Its conflicting copy on the computer has a new one.
    device.removeRecord(Simulator::tasks, shovel);
    CHECK(session.sync() && session.says("0 to the device, 0 from it, 2 deleted") && device.recordDeletes == 1);
    CHECK(calendar() == QStringList{"Dentist 2027-01-15 13:00 14:00"} && tasks() == QStringList({"Shovel here 2027-01-16", "Sweep 2027-01-20"}) && same());

    // One kind the handheld doesn't have doesn't stop the others.
    device.noTasks = true;
    session.save(PimKind::calendar, {{"summary", "Holiday"}, {"date", "2027-02-15"}});
    CHECK(session.sync() && session.connection.leftOut() == "Pocket Outlook sync failed: The handheld doesn't sync tasks.");
    CHECK(!session.connection.upToDate() && session.logged("Pocket Outlook synced: 1 to the device, 0 from it, 0 deleted."));
    CHECK(session.logged("Tasks: The handheld doesn't sync tasks.") && plans(device, Simulator::appointments) == calendar() && !device.unknown);
    return true;
}

// A note as the handheld has it.
QByteArray handheldNote(const std::string& text, const std::string& folder) {
    frondSync::RraRecord note;
    frondSync::PimRecord memo;
    memo.kind = frondSync::PimKind::memos;
    memo.fields = {{"text", text}};
    memo.category = folder;
    frondSync::EditRraNote(note, memo);
    frondSync::NameRraNote(note, note, [](const std::string&) { return false; }, false);
    std::string why;
    const auto bytes = frondSync::WriteRraNote(note, why);
    if (!bytes) qFatal("%s", why.c_str());
    return PocketPcSimulator::storedNote({reinterpret_cast<const char*>(bytes->data()), qsizetype(bytes->size())});
}
// "folder: text" of each, sorted.
QStringList memos(const std::vector<frondSync::PimRecord>& records) {
    QStringList all;
    for (const auto& memo : records) all += QString::fromStdString(memo.category + ": " + memo.fields.at("text"));
    all.sort();
    return all;
}
QStringList memos(PocketPcSimulator& device) {
    std::vector<frondSync::PimRecord> all;
    for (const auto& data : device.storedRecords(PocketPcSimulator::notes)) {
        bool unknown = false;
        const auto note = frondSync::ReadRraNote({1, {data.begin(), data.end()}}, unknown);
        if (!note || unknown) return {"unreadable"};
        all.emplace_back();
        frondSync::ApplyRraNote(*note, all.back());
    }
    return memos(all);
}

bool pocketPcOriginal() {
    using frondSync::PimKind;
    OutlookSession session("Mixed note");
    session.rulesId = "mixed";
    auto raw = handheldNote("Drawing", "Business");
    const auto start = raw.indexOf("{\\pwi");
    CHECK(start>0);
    if (qEnvironmentVariableIsSet("FRONDLY_TEST_PWI")) {
        QFile file(qEnvironmentVariable("FRONDLY_TEST_PWI"));
        CHECK(file.open(QIODevice::ReadOnly));
        raw = raw.left(start) + file.readAll();
    } else {
        raw.append(QByteArray::fromHex("8300dd000c008300"));
    }
    frondSync::SyncRules preview;
    preview.noteProfile = session.profile.folder.toStdString();
    preview.items[int(PimKind::memos)].preview = true;
    preview.keepNote("Test.pwi",{raw.begin(),raw.end()});
    CHECK(!QDir(session.profile.folder + "/Note originals").exists());
    session.device.addRecord(PocketPcSimulator::notes,raw);
    const auto before = session.device.storedRecords(PocketPcSimulator::notes);
    CHECK(session.sync() && before==session.device.storedRecords(PocketPcSimulator::notes));
    session.save(PimKind::contacts, {{"lastName","Example"}});
    for (int i=0;i<2;++i) {
        CHECK(session.sync());
        CHECK(before==session.device.storedRecords(PocketPcSimulator::notes));
        CHECK(session.store.PimRecords(PimKind::memos).empty());
    }
    QDir archive(session.profile.folder + "/Note originals");
    const auto files = archive.entryList({"*.pwi"}, QDir::Files);
    CHECK(files.size()==1);
    QFile original(archive.filePath(files.first()));
    CHECK(original.open(QIODevice::ReadOnly) && original.readAll()==raw.mid(start));
    return true;
}

bool airDetails(frondSync::PimKind kind) {
    using namespace frondSync;
    const bool calendar = kind == PimKind::calendar;
    const bool contact = kind == PimKind::contacts;
    TestProfile test(contact ? "Contact details" : calendar ? "Calendar details" : "Task details");
    SyncProfile profile;
    std::string error;
    CHECK(profile.Open(test.folder.toStdString(), error));
    // The device sends a change based on its old copy immediately after the desktop edit.
    HandheldCheck check;
    check.rules = std::make_shared<SyncRules>();
    int conflicts = 0;
    check.rules->ask = [&](const std::string&, int choices) {
        if (choices >= 2) ++conflicts;
        return choices >= 2 ? "handheld" : "apply";
    };
    struct Reset { ~Reset() { SetHandheldCheck({}); } } reset;
    SetHandheldCheck(check);
    SyncJudge judge;
    configureAirJudge(judge, {kind});
    AirSyncServer server(profile, "winmo:details", {kind});
    server.SetJudge(judge);
    server.SetDeviceTimeZone(AirSyncBase64(Bytes(172)));
    WbxmlNode original(0, 0x1d);
    const int page = contact ? 1 : calendar ? 4 : 9;
    const int title = contact ? 0x1f : calendar ? 0x26 : 0x20;
    if (contact) {
        original.Add(1, 0x1f, "Alex");
        original.Add(1, 0x3c, "SGVsbG8=");
        original.Add(1, 0x08, "1980-02-01T00:00:00.000Z");
        for (int tag : {0x13, 0x0c, 0x27, 0x20, 0x12, 0x26, 0x2b, 0x32, 0x1b})
            original.Add(1, tag, std::to_string(tag));
        auto& categories = original.Add(1, 0x15);
        categories.Add(1, 0x16, "Work");
        categories.Add(1, 0x16, "School");
    } else if (calendar) {
        original.Add(4, 0x05, AirSyncBase64(Bytes(172)));
        original.Add(4, 0x06, "0");
        original.Add(4, 0x07).Add(4, 0x08).Add(4, 0x09, "guest@example.test");
        original.Add(4, 0x0d, "1");
        original.Add(4, 0x27, "20270201T230000Z");
        original.Add(4, 0x12, "20270202T020000Z");
        original.Add(4, 0x26, "Night");
        original.Add(4, 0x28, "same-series");
        original.Add(4, 0x24, "15");
        auto& repeat = original.Add(4, 0x1b);
        repeat.Add(4, 0x1c, "0");
        repeat.Add(4, 0x1f, "1");
        auto& list = original.Add(4, 0x14);
        auto& gone = list.Add(4, 0x13);
        gone.Add(4, 0x15, "1");
        gone.Add(4, 0x16, "20270203T230000Z");
        auto& moved = list.Add(4, 0x13);
        moved.Add(4, 0x16, "20270204T230000Z");
        moved.Add(4, 0x27, "20270204T220000Z");
    } else {
        original.Add(9, 0x20, "Task");
        original.Add(9, 0x0c, "2027-02-01T14:45:00.000Z");
        original.Add(9, 0x0f).Add(9, 0x10, "0");
        original.Add(9, 0x1b, "1");
        original.Add(9, 0x1c, "2027-02-01T14:30:00.000Z");
    }
    std::string key = "0", serverId;
    for (int pass = 0; pass < 5; ++pass) {
        WbxmlNode request(0, 5);
        auto& folder = request.Add(0, 0x1c).Add(0, 0x0f);
        folder.Add(0, 0x0b, key);
        folder.Add(0, 0x12, AirSyncFolderId(kind));
        if (pass == 1) {
            auto& item = folder.Add(0, 0x16).Add(0, 7);
            item.Add(0, 0x0c, "example");
            item.children.push_back(original);
        }
        if (pass == 2) folder.Add(0, 0x13, "1");
        if (pass == 3) {
            auto& item = folder.Add(0, 0x16).Add(0, 8);
            item.Add(0, 0x0d, serverId);
            auto& updated = item.Add(0, 0x1d);
            for (const auto& node : original.children) {
                if (calendar && (node.tag == 7 || node.tag == 0x14)) continue;
                if (kind == PimKind::tasks && (node.tag == 0x0f || node.tag == 0x1b || node.tag == 0x1c)) continue;
                updated.children.push_back(node);
            }
        }
        if (pass == 4) folder.Add(0, 0x16).Add(0, 9).Add(0, 0x0d, serverId);
        const auto reply = server.Handle({"POST", "/Microsoft-Server-ActiveSync?Cmd=Sync", {}, EncodeWbxml(request)});
        WbxmlNode result;
        CHECK(reply.status == 200 && DecodeWbxml(reply.body.data(), reply.body.size(), result, error));
        const auto* list = result.Find(0, 0x1c);
        const auto* collection = list ? list->Find(0, 0x0f) : nullptr;
        CHECK(collection && collection->Text(0, 0x0e) == "1");
        key = collection->Text(0, 0x0b);
        if (pass == 1) {
            auto rows = profile.PimRecords(kind);
            CHECK(rows.size() == 1);
            auto& row = rows.front();
            if (!contact) CHECK(calendar ? row.fields["endDate"] == "2027-02-02" : row.fields["dueTime"] == "14:45");
            row.fields[contact ? "firstName" : "summary"] = "Edited";
            CHECK(profile.SavePimRecord(row, error));
        } else if (pass == 2) {
            const auto* commands = collection->Find(0, 0x16);
            CHECK(commands && commands->children.size() == 1);
            serverId = commands->children.front().Text(0, 0x0d);
            CHECK(!serverId.empty());
            const auto* data = commands->children.front().Find(0, 0x1d);
            CHECK(data && data->Text(page, title) == "Edited");
            for (const auto& node : original.children) {
                if (node.tag == title) continue;
                const auto* after = data->Find(node.page, node.tag);
                if (!after || EncodeWbxml(*after) != EncodeWbxml(node)) qWarning("Changed tag %x", node.tag);
                CHECK(after && EncodeWbxml(*after) == EncodeWbxml(node));
            }
        } else if (pass == 3) {
            auto rows = profile.PimRecords(kind);
            CHECK(rows.size() == 1);
            auto& row = rows.front();
            CHECK((!row.extras.count(pimMovedKey) || row.extras.at(pimMovedKey).empty()) && !row.extras.count("airsync.attendees") &&
                  !row.extras.count("airsync.taskRepeat") && !row.extras.count("airsync.reminderTime"));
            row.secret = true;
            CHECK(profile.SavePimRecord(row, error));
        } else if (pass == 4) {
            const auto rows = profile.PimRecords(kind);
            CHECK(rows.size() == 1 && rows.front().secret);
            if (!contact) CHECK(conflicts == 1);
            CHECK(server.Waiting() == 1);
        }
    }
    return true;
}

// After receiving a reply WM5 can advance its key without repeating a refused item.
bool airDeferred() {
    using namespace frondSync;
    TestProfile test("AirSync deferred changes");
    HandheldCheck check;
    check.rules = std::make_shared<SyncRules>();
    check.rules->scope = "frondly-rules:held";
    check.rules->ask = [](const std::string&, int) { return "apply"; };
    struct Reset { ~Reset() { SetHandheldCheck({}); } } reset;
    SetHandheldCheck(check);
    const auto kind = PimKind::contacts;
    std::string key = "0", error;
    std::map<std::string, std::string> ids;
    for (int pass = 0; pass < 6; ++pass) {
        SyncProfile profile;
        CHECK(profile.Open(test.folder.toStdString(), error));
        SyncJudge judge;
        AirSyncServer server(profile, "winmo:held", {kind});
        check.rules->items[0].direction = pass == 2 || pass == 3 ? Direction::send : Direction::both;
        configureAirJudge(judge, {kind});
        server.SetJudge(judge);
        WbxmlNode frame(0, 5);
        auto& folder = frame.Add(0, 0x1c).Add(0, 0x0f);
        folder.Add(0, 0x0b, key);
        folder.Add(0, 0x12, AirSyncFolderId(kind));
        if (pass) folder.Add(0, 0x13, "1");
        if (pass == 1 || pass == 2) {
            auto& commands = folder.Add(0, 0x16);
            const auto add = [&](const std::string& name) {
                auto& item = commands.Add(0, 7);
                item.Add(0, 0x0c, name);
                item.Add(0, 0x1d).Add(1, 0x1f, name);
            };
            if (pass == 1) {
                add("Alice");
                add("Ben");
            } else {
                CHECK(!ids["Alice"].empty() && !ids["Ben"].empty());
                auto& edit = commands.Add(0, 8);
                edit.Add(0, 0x0d, ids["Alice"]);
                edit.Add(0, 0x1d).Add(1, 0x1f, "Ally");
                commands.Add(0, 9).Add(0, 0x0d, ids["Ben"]);
                add("Claire");
            }
        }
        const auto answer = server.Handle({"POST", "/Microsoft-Server-ActiveSync?Cmd=Sync", {}, EncodeWbxml(frame)});
        WbxmlNode result;
        CHECK(answer.status == 200 && DecodeWbxml(answer.body.data(), answer.body.size(), result, error));
        const auto* collections = result.Find(0, 0x1c);
        const auto* reply = collections ? collections->Find(0, 0x0f) : nullptr;
        CHECK(reply && reply->Text(0, 0x0e) == "1" && !reply->Find(0, 0x16));
        key = reply->Text(0, 0x0b);
        if (const auto* responses = reply->Find(0, 0x06))
            for (const auto& item : responses->children)
                if (item.tag == 7) ids[item.Text(0, 0x0c)] = item.Text(0, 0x0d);
        server.FinishReceipts();
        CHECK(profile.HeldChanges("airsync:winmo:held/Contacts", error).size() == (pass == 2 || pass == 3 ? 3 : 0));
        if (!pass) continue;
        auto rows = profile.PimRecords(kind);
        CHECK(rows.size() == 2);
        std::set<std::string> names;
        for (auto& record : rows) names.insert(record.fields["firstName"]);
        CHECK(names.count(pass < 4 ? "Alice" : "Ally"));
        CHECK(names.count(pass < 4 ? "Ben" : "Claire"));
    }
    return true;
}

bool airRules(bool legacyReply = false, bool fallback = false) {
    using namespace frondSync;
    TestProfile test(fallback ? "AirSync default privacy" : legacyReply ? "AirSync legacy rules" : "AirSync rules");
    SyncProfile profile;
    std::string error;
    CHECK(profile.Open(test.folder.toStdString(),error));
    HandheldCheck check;
    check.rules = std::make_shared<SyncRules>();
    auto& rules = *check.rules;
    rules.scope = "frondly-rules:air";
    int asked = 0;
    rules.ask = [&](const std::string&, int) { ++asked; return "apply"; };
    struct Reset { ~Reset() { SetHandheldCheck({}); } } reset;
    SetHandheldCheck(check);
    const auto kind = PimKind::contacts;
    PimRecord local;
    local.kind = kind;
    local.fields["firstName"] = "Computer";
    CHECK(profile.SavePimRecord(local,error));
    const auto folderId = AirSyncFolderId(kind);

    std::string key = "0", id;
    for (int pass = 0; pass < 6; ++pass) {
        rules.items[0] = {pass < 2 ? Direction::receive : pass == 3 ? Direction::send : Direction::both, pass != 4,false};
        SyncJudge judge;
        configureAirJudge(judge, {kind});
        if (fallback && pass == 5) judge.rules.clear();
        AirSyncServer server(profile,"winmo:rules",{kind});
        server.SetJudge(judge);
        WbxmlNode frame(0,5);
        auto& folder = frame.Add(0,0x1c).Add(0,0x0f);
        folder.Add(0,0x0b,key);
        folder.Add(0,0x12,folderId);
        if (pass) folder.Add(0,0x13,"1");
        if (pass == 3) {
            auto& change = folder.Add(0,0x16).Add(0,8);
            change.Add(0,0x0d,id);
            change.Add(0,0x1d).Add(1,0x1f,"Handheld");
        }
        if (pass >= 4) folder.Add(0,0x16).Add(0,9).Add(0,0x0d,id);
        const auto request = AirSyncRequest{"POST","/Microsoft-Server-ActiveSync?Cmd=Sync",{},EncodeWbxml(frame)};
        const auto answer = server.Handle(request);
        WbxmlNode result;
        CHECK(answer.status == 200 && DecodeWbxml(answer.body.data(),answer.body.size(),result,error));
        const auto* collections = result.Find(0,0x1c);
        const auto* reply = collections ? collections->Find(0,0x0f) : nullptr;
        CHECK(reply && reply->Text(0,0x0e) == "1");
        key = reply->Text(0,0x0b);
        const auto* changes = reply->Find(0,0x16);
        if (pass == 2) {
            CHECK(changes && changes->children.size() == 1);
            id = changes->children.front().Text(0,0x0d);
            CHECK(!id.empty());
        } else CHECK(!changes);
        if (pass < 5) { CHECK(profile.FindPimRecord(local.id)->revision == local.revision && !asked); }
        else {
            CHECK(profile.FindPimRecord(local.id)->deleted && asked == 1);
            CHECK(server.Handle(request).body == answer.body && asked == 1);
            const std::string scope = "airsync:winmo:rules/Contacts";
            const auto cached = profile.DeviceValue(scope, "airsync-delete-reply");
            CHECK(cached.size() > 128 && cached[128] == ':');
            if (legacyReply) {
                const auto header = cached.find(';', 128);
                CHECK(header != std::string::npos);
                CHECK(profile.SetDeviceValue(scope, "airsync-delete-reply",
                    cached.substr(0,128) + "Lrules2/2/2/2/2/" + cached.substr(header+1), &error));
            } else rules.items[0].direction = Direction::receive;
            SyncJudge retry;
            configureAirJudge(retry, {kind});
            if (fallback) {
                retry.rules.clear();
                check.includePrivate = [] { return true; };
                SetHandheldCheck(check);
            }
            AirSyncServer resumed(profile,"winmo:rules",{kind});
            resumed.SetJudge(retry);
            const auto repeated = resumed.Handle(request);
            WbxmlNode decoded;
            CHECK(repeated.status == 200 && DecodeWbxml(repeated.body.data(), repeated.body.size(), decoded, error));
            const auto* list = decoded.Find(0,0x1c);
            const auto* next = list ? list->Find(0,0x0f) : nullptr;
            CHECK(next && next->Text(0,0x0e) == "1" && next->Text(0,0x0b) != key && !next->Find(0,0x16));
            CHECK(profile.FindPimRecord(local.id)->deleted && asked == 1);
        }
    }
    rules.items[0].direction = Direction::both;
    rules.items[0].preview = true;
    auto edited = local;
    edited.id = 0;
    edited.secret = true;
    edited.fields["firstName"] = "Hidden value";
    CHECK(profile.SavePimRecord(edited,error));
    auto stale = edited;
    rules.ask = [&](const std::string& text,int) {
        if (text.find("Hidden value") != std::string::npos) return "leaked";
        profile.SavePimRecord(edited,error);
        return "apply";
    };
    bool rejected = false;
    try { review(profile,kind,&stale,nullptr,true); }
    catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);
    rules.finish(profile,1);
    CHECK(profile.DeviceValue(rules.scope,"changes").find("Hidden value") == std::string::npos);
    return true;
}

bool fileRules() {
    using namespace frondSync;
    OutlookSession session("File rules");
    session.rulesId = "file";
    SyncRules rules;
    rules.scope = "frondly-rules:file";
    const auto folder = QString::fromStdString(ActiveSyncFilesFolder(session.profile.folder.toStdString(),true));
    const QString path = "\\My Documents\\Frond Sync\\";
    QFile localFile(folder + "/new.txt");
    CHECK(localFile.open(QIODevice::WriteOnly) && localFile.write("local") == 5);
    localFile.close();
    session.device.store(path+"incoming.txt","remote");
    const auto note = WritePwiNote("A test memo");
    CHECK(note);
    session.device.store(path+"note.pwi",QByteArray(reinterpret_cast<const char*>(note->data()),note->size()));
    rules.items[3].direction = Direction::off;
    for (auto direction : {Direction::off,Direction::receive,Direction::send}) {
        rules.items[4].direction = direction;
        rules.save(session.store);
        CHECK(session.sync());
        CHECK(session.device.stored().contains(path+"new.txt") == (direction == Direction::send));
        CHECK(QFile::exists(folder+"/incoming.txt") == (direction != Direction::off));
        CHECK(!QFile::exists(folder+"/note.pwi") && session.store.PimRecords(PimKind::memos).empty());
    }
    rules.items[3] = {Direction::receive,true,true};
    rules.items[4].direction = Direction::receive;
    rules.save(session.store);
    int previews = 0;
    QObject::connect(&session.connection,&DeviceConnection::rulePreview,[&](quint64 id,const QString&,int) {
        ++previews;
        session.connection.answerRescue(id,"apply");
    });
    CHECK(session.sync() && previews && QFile::exists(folder+"/note.pwi"));
    CHECK(session.store.PimRecords(PimKind::memos).size() == 1);
    return true;
}

bool directionRules() {
    using namespace frondSync;
    CHECK(!largeRemoval(0,0) && largeRemoval(1,1) && !largeRemoval(2,4));
    CHECK(largeRemoval(3,12) && !largeRemoval(3,13) && !largeRemoval(19,100) && largeRemoval(20,100));
    OutlookSession session("Rule matrix");
    SyncRules rules;
    rules.scope = "frondly-rules:matrix";
    std::string error;
    CHECK(session.store.SetPimAction("old",PimKind::tasks,PimAction::skip,error));
    rules.load(session.store,"old",true,false);
    CHECK(rules.items[2].off() && !rules.items[3].send() && rules.items[3].receive());
    rules.save(session.store);
    SyncRules other;
    other.scope = "frondly-rules:second";
    other.load(session.store,"old",true,true);
    CHECK(other.items[3].send());
    auto& device = session.device;
    session.rulesId = "matrix";
    const auto kind = PimKind::contacts;
    const auto type = PocketPcSimulator::contacts;
    const auto remote = device.addRecord(type, handheldContact({{"lastName","Remote"}}));
    session.save(kind,{{"lastName","Local"}});
    auto& contacts = rules.items[0];
    contacts.direction = Direction::off;
    rules.save(session.store);
    CHECK(session.sync() && session.contacts().size() == 1 && device.storedRecords(type).size() == 1);
    int prompts = 0;
    QString answer = "apply";
    QObject::connect(&session.connection,&DeviceConnection::rulePreview,[&](quint64 id, const QString&, int choices) {
        ++prompts;
        session.connection.answerRescue(id,choices == 1 && answer == "computer" ? QString("apply") : answer);
        session.connection.answerRescue(id,"computer");
    });
    contacts = {Direction::receive,false,true};
    rules.save(session.store);
    CHECK(session.sync() && prompts == 1 && session.contacts().size() == 2 && device.storedRecords(type).size() == 1);
    auto runs = rules.history(session.store);
    const auto added = runs.first().toObject()["records"].toArray().first().toObject();
    CHECK(added["id"].toInteger() == session.contact("Remote")->id);
    CHECK(session.sync() && prompts == 1);
    auto edit = [&](const char* company) {
        device.changeRecord(type,remote,handheldContact({{"lastName","Remote"},{"company",company}},device.storedRecords(type).value(remote)));
    };
    edit("Away");
    CHECK(session.sync() && session.contact("Remote")->fields["company"] == "Away");
    auto changed = rules.history(session.store).first().toObject()["records"].toArray().first().toObject();
    CHECK(!rules.undo(session.store,added) && rules.undo(session.store,changed) && !rules.undo(session.store,changed));
    session.save(kind,{{"company","Here"}},*session.contact("Remote"));
    edit("New");
    CHECK(session.sync() && session.contact("Remote")->fields["company"] == "Here");
    contacts.direction = Direction::send;
    rules.save(session.store);
    const auto before = device.storedRecords(type).value(remote);
    CHECK(session.sync() && device.storedRecords(type).size() == 2 && device.storedRecords(type).value(remote) == before);
    contacts.direction = Direction::both;
    rules.save(session.store);
    answer.clear();
    CHECK(session.sync() && session.contact("Remote")->fields["company"] == "Here");
    answer = "handheld";
    CHECK(session.sync() && session.contact("Remote")->fields["company"] == "New");
    device.removeRecord(type,remote);
    CHECK(session.sync() && session.contact("Remote"));
    contacts.deletes = true;
    rules.save(session.store);
    answer = "apply";
    CHECK(session.sync() && !session.contact("Remote"));
    CHECK(!session.logged("New"));
    const auto remaining = session.contact("Local");
    CHECK(remaining);
    session.save(kind,{{"company","Later"}},*remaining);
    device.removeRecord(type,device.storedRecords(type).firstKey());
    answer.clear();
    CHECK(session.sync() && session.contact("Local") && device.storedRecords(type).empty());
    answer = "computer";
    CHECK(session.sync() && session.contact("Local") && device.storedRecords(type).size() == 1);
    CHECK(names(session.contacts()) == names(device));
    const auto writes = device.recordWrites.load();
    CHECK(session.sync() && device.recordWrites == writes && device.storedRecords(type).size() == 1);
    return true;
}

bool palmRules() {
    using namespace frondSync;
    TestProfile test("Rule Palm");
    SyncProfile profile;
    std::string error;
    CHECK(profile.Open(test.folder.toStdString(),error));
    SyncRules rules;
    rules.scope = "frondly-rules:palm";
    auto target = test.target(dan);
    target.rulesId = "palm";
    for (int pass = 0; pass < 6; ++pass) {
        rules.items[3] = {pass == 0 ? Direction::off : Direction::receive,true,false};
        rules.save(profile);
        Session session;
        int prompts = 0;
        QObject::connect(&session.connection,&DeviceConnection::rulePreview,[&](quint64 id,const QString& text,int) {
            if (text.contains("2 of 2") && text.contains("100%")) ++prompts;
            session.connection.answerRescue(id,pass == 4 ? "apply" : "");
        });
        CHECK(session.listen(target));
        NetworkPalm palm(0x1234,"Dan");
        palm.memo = true;
        palm.databases = {"MemoDB"};
        palm.recordCount = pass <= 2 ? 2 : 0;
        if (pass == 2) {
            palm.stallAtRecord = 1;
            CHECK(until([&]{return session.stopped;}) && failed());
            CHECK(profile.PimRecords(PimKind::memos).size() == 2);
            continue;
        }
        CHECK(until([&]{return session.stopped;}));
        if (!succeeded()) qWarning() << pass << status().message.c_str();
        CHECK(succeeded());
        CHECK(!palm.count(dlpWriteRecord) && !palm.count(dlpDeleteRecord));
        CHECK(profile.PimRecords(PimKind::memos).size() == (pass == 1 || pass == 3 ? 2 : 0));
        CHECK(prompts == (pass == 3 || pass == 4 ? 1 : 0));
    }
    return true;
}

bool sharedDetails(bool palmFirst) {
    using namespace frondSync;
    OutlookSession session(palmFirst ? "Palm before Pocket" : "Pocket before Palm");
    session.device.setRegistry({{"Time\\TimeZoneInformation", PocketPcSimulator::words({3}) + handheldZone}});
    session.sendMemos = true;
    auto person = session.save(PimKind::contacts, {{"lastName", "東京"}, {"custom9", "Only here"},
                                                  {"phone7", "555"}, {"phoneLabel7", "7"}});
    session.save(PimKind::memos, {{"text", "Résumé"}});
    session.save(PimKind::memos, {{"text", "東京"}});
    session.save(PimKind::memos, {{"text", std::string(5000, 'a')}});
    PimRecord secret;
    secret.secret = true;
    session.save(PimKind::tasks, {{"summary", "Local task"}}, secret);
    session.save(PimKind::memos, {{"text", "Local memo"}}, secret);
    const auto palmSync = [&]() -> bool {
        Session link;
        CHECK(link.listen(session.profile.target(dan)));
        NetworkPalm palm(0x1234, "Dan");
        palm.memo = true;
        palm.databases = {"MemoDB"};
        CHECK(until([&] { return link.stopped; }));
        if (!succeeded()) qWarning() << status().message.c_str();
        CHECK(succeeded() && palm.count(dlpWriteRecord) == 1);
        CHECK(palm.writtenMemo == QByteArray::fromHex("52e973756de900"));
        return true;
    };
    if (palmFirst) CHECK(palmSync());
    CHECK(session.sync());
    CHECK(session.device.storedRecords(PocketPcSimulator::tasks).empty());
    CHECK(session.device.storedRecords(PocketPcSimulator::notes).size() == 2);
    if (!palmFirst) CHECK(palmSync());
    session.includePrivate = true;
    CHECK(session.sync());
    CHECK(session.device.storedRecords(PocketPcSimulator::tasks).size() == 1);
    session.includePrivate = false;
    session.device.removeRecord(PocketPcSimulator::tasks, session.device.storedRecords(PocketPcSimulator::tasks).firstKey());
    CHECK(session.sync());
    const auto tasks = session.store.PimRecords(PimKind::tasks);
    CHECK(tasks.size() == 1 && tasks.front().secret);
    CHECK(session.store.PimRecords(PimKind::memos).size() == 4);
    std::string error;
    CHECK(session.store.SetPimAction(dan.key.toStdString(), PimKind::memos, PimAction::handheldOverwrites, error));
    Session overwrite;
    CHECK(overwrite.listen(session.profile.target(dan)));
    NetworkPalm empty(0x1234, "Dan");
    empty.memo = true;
    empty.databases = {"MemoDB"};
    CHECK(until([&] { return overwrite.stopped; }) && succeeded());
    const auto remaining = session.store.PimRecords(PimKind::memos);
    CHECK(remaining.size() == 3);
    CHECK(std::none_of(remaining.begin(), remaining.end(), [](const auto& row) { return row.fields.at("text") == "Résumé"; }));
    const auto stored = session.store.FindPimRecord(person.id);
    CHECK(stored && syncSample::containsFields(*stored, person));
    return true;
}

bool overnightDetails() {
    using namespace frondSync;
    PimRecord event;
    event.kind = PimKind::calendar;
    event.fields = {{"date","2027-02-01"},{"startTime","23:00"},{"endDate","2027-02-02"},{"endTime","02:00"},{"busyStatus","1"}};
    RraRecord raw;
    raw.values.push_back(appointmentZone());
    EditRraAppointment(raw, event);
    PimRecord shown;
    ApplyRraAppointment(raw, shown, nullptr);
    shown.fields["summary"] = "Edited";
    EditRraAppointment(raw, shown);
    PimRecord again;
    ApplyRraAppointment(raw, again, nullptr);
    CHECK(again.fields["endTime"] == "02:00" && syncSample::containsFields(again, event));
    PimRecord task;
    task.kind = PimKind::tasks;
    task.fields = {{"summary","Task"}, {"dueDate","2027-02-02"}, {"dueTime","13:14"},
                   {"complete","1"}, {"completionDate","2027-02-01"}, {"alarmTime","09:00"}, {"alarmDays","1"}};
    RraRecord wire;
    EditRraTask(wire, task);
    wire.values.push_back({0x7001, 65, {9,8,7}});
    PimRecord decoded;
    ApplyRraTask(wire, decoded, nullptr);
    decoded.fields["summary"] = "Edited";
    EditRraTask(wire, decoded);
    PimRecord result;
    ApplyRraTask(wire, result, nullptr);
    task.fields["summary"] = "Edited";
    CHECK(syncSample::containsFields(result, task));
    CHECK(std::any_of(wire.values.begin(), wire.values.end(), [](const RraValue& v) {
        return v.id == 0x7001 && v.data == Bytes({9,8,7});
    }));
    return true;
}

bool pocketPcSample(bool se = false) {
    using Sim = PocketPcSimulator;
    OutlookSession session(se ? "Sample SE" : "Sample Pocket PC");
    if (se) session.device.ceMinor = 21;
    session.includePrivate = true;
    auto& device = session.device;
    device.setRegistry({{"Time\\TimeZoneInformation", Sim::words({3}) + handheldZone}});
    session.sendMemos = true;
    CHECK(syncSample::seed(session.store, session.profile.folder));
    CHECK(session.sync());
    CHECK(session.says("5 to the device, 0 from it, 0 deleted"));
    CHECK(syncSample::intact(session.store, session.profile.folder));
    CHECK(memos(device) == QStringList{": Résumé"});
    auto expected = syncSample::records();
    for (auto type : {Sim::contacts, Sim::appointments, Sim::tasks}) {
        for (const auto& bytes : device.storedRecords(type)) {
            frondSync::RraRecord record;
            frondSync::PimRecord row;
            std::string error;
            CHECK(frondSync::DecodeRraRecord({bytes.begin(), bytes.end()}, record, error));
            if (type == Sim::contacts) frondSync::ApplyRraContact(record, row);
            else if (type == Sim::tasks) frondSync::ApplyRraTask(record, row, nullptr);
            else {
                record.values.push_back(appointmentZone());
                frondSync::ApplyRraAppointment(record, row, nullptr);
            }
            const auto match = std::find_if(expected.begin(), expected.end(), [&](const auto& wanted) {
                return row.secret == wanted.secret && row.category == wanted.category && syncSample::containsFields(row, wanted);
            });
            CHECK(match != expected.end());
            expected.erase(match);
        }
    }
    CHECK(expected.size() == 1 && expected.front().kind == frondSync::PimKind::memos);
    const auto snapshot = [&] {
        return QList{device.storedRecords(Sim::contacts), device.storedRecords(Sim::appointments),
                     device.storedRecords(Sim::tasks), device.storedRecords(Sim::notes)};
    };
    const auto first = snapshot();
    const auto start = device.operations().size();
    CHECK(device.recordWrites == 5 && session.sync());
    CHECK(session.says("0 to the device, 0 from it, 0 deleted") && snapshot() == first && !device.recordDeletes);
    CHECK(syncSample::intact(session.store, session.profile.folder));
    const auto log = device.operations();
    CHECK(log.size() > start && std::none_of(log.begin() + start, log.end(), [](auto op) {
        return op.channel == Sim::Operation::recordWrite;
    }));
    return true;
}

// Notes from the handheld sync both ways. The profile's own memos go when they're chosen, and what stays isn't a failure.
bool pocketPcMemos() {
    using frondSync::PimKind;
    OutlookSession session("Pocket PC memos");
    auto& device = session.device;
    const auto here = [&] { return memos(session.store.PimRecords(PimKind::memos)); };
    device.addRecord(PocketPcSimulator::notes, handheldNote("Milk", "Business"));
    session.save(PimKind::memos, {{"text", "Shovel"}});
    const QStringList both{": Shovel", "Business: Milk"};
    for (const char* counts : {"0 to the device, 1 from it, 0 deleted.", "0 to the device, 0 from it, 0 deleted."}) {
        CHECK(session.sync() && session.says((std::string(counts) + " Memos that stay in the profile: 1.").c_str()));
        CHECK(frondSync::SyncManager::Get().Options().sendMemos == false && here() == both && memos(device) == QStringList{"Business: Milk"});
        CHECK(session.connection.leftOut().isEmpty() && session.connection.upToDate());
    }
    // Beside something that was skipped it's told once.
    const auto large = session.save(PimKind::contacts, {{"lastName", "Large"}, {"note", std::string(70000, 'x')}});
    CHECK(session.sync() && session.connection.leftOut() ==
          "Pocket Outlook synced: 0 to the device, 0 from it, 0 deleted, 1 skipped. Memos that stay in the profile: 1.");
    std::string error;
    CHECK(session.store.DeletePimRecord(large.id, large.revision, error));

    session.sendMemos = true;
    CHECK(session.sync() && session.says("1 to the device, 0 from it, 0 deleted.") && !session.says("stay in the profile"));
    CHECK(frondSync::SyncManager::Get().Options().sendMemos == true && here() == both && memos(device) == both);

    // One with letters that Notes can't store stays here, and the sync is still complete.
    const auto letters = session.save(PimKind::memos, {{"text", "\u041b\u043e\u043f\u0430\u0442\u0430"}});
    CHECK(session.sync() && session.says("0 to the device, 0 from it, 0 deleted. Memos that stay in the profile: 1."));
    CHECK(session.connection.leftOut().isEmpty() && session.connection.upToDate() && memos(device) == both);
    CHECK(session.store.DeletePimRecord(letters.id, letters.revision, error));

    // The one that went keeps syncing.
    session.sendMemos = false;
    for (const auto& each : session.store.PimRecords(PimKind::memos))
        session.save(PimKind::memos, {{"text", each.fields.at("text") + " here"}}, each);
    CHECK(session.sync() && session.says("2 to the device, 0 from it, 0 deleted.") && !session.says("stay in the profile"));
    CHECK(here() == QStringList({": Shovel here", "Business: Milk here"}) && memos(device) == here() && !device.unknown);

    // Other kinds of handheld aren't told either way.
    session.connection.start(DeviceConnection::Mode::activeSync, session.profile.target(mobileHandheld), {}, local, local);
    CHECK(!frondSync::SyncManager::Get().Options().sendMemos);
    session.connection.stop();
    return true;
}

// What a sync left for later or couldn't send is told whole, in the result and the log.
bool pocketPcContactProblems() {
    using frondSync::PimKind;
    OutlookSession session("Pocket PC contact problems");
    auto& device = session.device;
    session.save(PimKind::contacts, {{"lastName", "Made"}});
    CHECK(session.sync() && device.storedRecords(PocketPcSimulator::contacts).size() == 1);

    std::string error;
    const auto made = *session.contact("Made");
    CHECK(session.store.DeletePimRecord(made.id, made.revision, error));
    device.cutOnDelete = true;
    CHECK(session.open(session.profile) && until([&] { return session.stopped; }) && failed() && device.storedRecords(PocketPcSimulator::contacts).size() == 1);
    device.cutOnDelete = false;
    const QString cut = "Pocket Outlook synced: 0 to the device, 0 from it, 0 deleted. "
                        "The last sync was cut off, so deletes wait for the next one, sync again to finish.";
    CHECK(session.sync());
    CHECK(session.connection.leftOut() == cut && !session.connection.upToDate() && session.logged(cut));
    CHECK(session.says(cut.toUtf8().constData()) && device.storedRecords(PocketPcSimulator::contacts).size() == 1);
    CHECK(session.sync() && session.connection.leftOut().isEmpty() && session.connection.upToDate() && device.storedRecords(PocketPcSimulator::contacts).isEmpty());

    // An interrupted overwrite also leaves a new, unlinked contact alone on the first retry.
    const auto key = pocketPc.key.toStdString();
    device.addRecord(PocketPcSimulator::contacts, handheldContact({{"lastName", "Unlinked"}}));
    CHECK(session.store.SetPimAction(key, PimKind::contacts, frondSync::PimAction::desktopOverwrites, error));
    CHECK(session.store.SetDeviceValue(key, "replication-cut", "Contacts,", &error));
    CHECK(session.sync() && device.storedRecords(PocketPcSimulator::contacts).size() == 1);
    CHECK(session.connection.leftOut().contains("deletes wait"));
    CHECK(session.sync() && device.storedRecords(PocketPcSimulator::contacts).isEmpty());

    session.save(PimKind::contacts, {{"firstName", "Large"}, {"lastName", "Note"}, {"note", std::string(70000, 'x')}});
    const QString skipped = "Pocket Outlook synced: 0 to the device, 0 from it, 0 deleted, 1 skipped.";
    CHECK(session.sync() && session.connection.leftOut() == skipped && session.logged(skipped) && device.storedRecords(PocketPcSimulator::contacts).isEmpty());
    CHECK(session.logged("Skipped records in Contacts.") && session.contact("Note"));

    // A partner slot that can't be read: files still sync, as a guest.
    auto registry = device.storedRegistry();
    const auto id = PocketPcSimulator::partners + "\\P1\\PId";
    CHECK(registry.contains(id));
    registry[id] = PocketPcSimulator::words({4}) + "ab";
    device.setRegistry(registry);
    const QString unread = "Couldn't read the handheld's partnerships (P1\\PId, 2 bytes).";
    CHECK(session.sync() && session.connection.leftOut() == unread && session.logged(unread) && device.storedRegistry() == registry);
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

// Stands in for Frond's link. It stays in one state until it's lost.
struct StillLink : HandheldLink {
    State state;
    explicit StillLink(State state) : state(state) {}
    void FromDevice(const uint8_t*, size_t, uint64_t) override {}
    size_t ToDevice(uint8_t*, size_t, uint64_t) override { return 0; }
    bool PasswordOnWire() const override { return false; }
    void Service(uint64_t) override {}
    void Lost() override { state = State::closed; }
    State GetState() const override { return state; }
};

// A newer handheld on a cable that doesn't answer gets its port opened once more with a new session and link.
bool windowsMobileGreeting() {
    CHECK(handheldKind(true).greetingMs == 15000 && handheldKind(true).cutGreetingMs == 60000 && !handheldKind(false).greetingMs);
    CHECK(handheldKind(true).wokenGreetingMs == 75000 && !handheldKind(false).wokenGreetingMs);
    TestProfile profile("Windows Mobile greeting");
    const auto mode = DeviceConnection::Mode::windowsMobileUsb;
    using State = HandheldLink::State;
    const QString unplug = "The handheld didn't answer. Unplug the cable, plug it back in and connect again.";
    std::atomic<int> opened{0}, links{0};
    std::vector<std::shared_ptr<frondSync::ActiveSyncSession>> sessions;
    std::atomic<int> port{-1};
    std::atomic<bool> closedBefore{true};
    PocketPcSimulator device;
    device.silent = true;
    const auto kind = [&](State state, int time) {
        HandheldKind kind = handheldKind(true);
        kind.session = [&, make = kind.session] { return sessions.emplace_back(make()); };
        kind.link = [&, state](const auto& session) {
            if (session == sessions.back()) ++links;
            return std::make_unique<StillLink>(state);
        };
        kind.greetingMs = time;
        return kind;
    };
    const auto start = [&](DeviceConnection& connection, const HandheldKind& kind) {
        opened = links = 0;
        sessions.clear();
        connection.setHandheldKind(kind);
        connection.setPocketPcOpen([&](const PocketPcStop& stop) {
            if (++opened > 1) closedBefore = closedBefore && fcntl(port, F_GETFD) < 0;
            const auto files = device.open(stop);
            port = files.port;
            return files;
        });
        return connection.start(mode, profile.target(mobileHandheld), {}, {}, {}).isEmpty();
    };
    {
        Session session;
        QElapsedTimer time;
        time.start();
        CHECK(start(session.connection, kind(State::waiting, 300)) && until([&] { return session.stopped; }));
        CHECK(failed() && QString::fromStdString(status().message) == unplug && !session.connection.isOpen());
        CHECK(opened == 2 && links == 2 && sessions.size() == 2 && sessions[0] != sessions[1] && closedBefore);
        CHECK(time.elapsed() >= 600 && !session.connection.answered());
        // Each start gets its own second try.
        session.stopped = false;
        CHECK(start(session.connection, kind(State::waiting, 50)) && until([&] { return session.stopped; }) && opened == 2 && closedBefore);
    }
    {
        // Only a missing greeting counts.
        Session session;
        CHECK(start(session.connection, kind(State::negotiating, 50)));
        CHECK(!until([&] { return session.stopped; }, 500) && opened == 1 && session.connection.isOpen());
        session.connection.requestStop();
        CHECK(until([&] { return session.stopped; }, stopMs) && status().message == "Sync cancelled.");
    }
    {
        // Stopped during the second try.
        Session session;
        CHECK(start(session.connection, kind(State::waiting, 1000)) && until([&] { return session.stopped || links == 2; }) && !session.stopped);
        session.connection.requestStop();
        CHECK(until([&] { return session.stopped; }, stopMs) && status().message == "Sync cancelled." && opened == 2);
    }
    // An older one can take as long as it likes.
    PocketPcSession older;
    older.device.silent = true;
    CHECK(older.open(profile) && !until([&] { return older.stopped; }, 500));
    return true;
}

// The simulator is an older handheld, so its session and link stand in for the newer ones.
bool windowsMobileCable() {
    TestProfile profile("Windows Mobile cable");
    {
        // Frond's link for the newer ones takes CLIENT and PPP, and turns the older one's connection away.
        PocketPcSession session;
        session.mode = DeviceConnection::Mode::windowsMobileUsb;
        CHECK(session.open(profile) && until([&] { return session.stopped; }) && failed());
        CHECK(session.device.greetings == 1 && session.device.turnedAway == 1 && session.device.hangUps == 1 && !session.connection.answered());
    }
    {
        // Only the connection after a cut one gets the longer time.
        PocketPcSession session;
        session.mode = DeviceConnection::Mode::windowsMobileUsb;
        auto kind = handheldKind(false);
        kind.greetingMs = 200;
        kind.cutGreetingMs = 2000;
        session.connection.setHandheldKind(kind);
        const auto unanswered = [&] {
            session.device.silent = true;
            QElapsedTimer time;
            time.start();
            const bool ended = session.open(profile) && until([&] { return session.stopped; }) && failed();
            session.device.silent = false;
            return ended ? time.elapsed() : -1;
        };
        CHECK(session.open(profile) && until([&] { return session.stopped; }) && succeeded() && session.device.hangUps == 1);
        const auto clean = unanswered();
        CHECK(clean >= 400 && clean < 2000);
        session.partnership.reset();
        const int before = session.partnerships;
        CHECK(session.open(profile) && until([&] { return session.stopped || session.partnerships > before; }) && !session.stopped);
        session.device.unplug();
        CHECK(until([&] { return session.stopped; }));
        CHECK(unanswered() >= 2200);
        const auto after = unanswered();
        CHECK(after >= 400 && after < 2000);
    }
    {
        // It answers the second time. The first handheld is asked about.
        PocketPcSession session;
        session.mode = DeviceConnection::Mode::windowsMobileUsb;
        auto kind = handheldKind(false);
        kind.greetingMs = 500;
        session.connection.setHandheldKind(kind);
        std::atomic<int> opened{0};
        session.connection.setPocketPcOpen([&](const PocketPcStop& stop) {
            session.device.silent = ++opened == 1;
            return session.device.open(stop);
        });
        CHECK(session.connection.start(session.mode, profile.target({}), {}, {}, {}).isEmpty());
        CHECK(until([&] { return session.stopped || session.questions == 1; }) && !session.stopped && opened == 2);
        CHECK(session.expected.key.isEmpty() && session.connected.key == pocketPc.key && session.connection.answered());
        session.connection.answerHandheld(true);
        CHECK(until([&] { return session.stopped; }) && succeeded() && session.partnerships == 1 && opened == 2);
    }
    // The link stays open for OneNote, until it's stopped or the handheld goes.
    for (const bool unplug : {false, true}) {
        PocketPcSession session;
        session.mode = DeviceConnection::Mode::windowsMobileUsb;
        session.connection.setHandheldKind(handheldKind(false));
        session.connection.setKeepOpen(true);
        CHECK(session.open(profile) && until([&] { return session.stopped || session.connection.kept(); }) && !session.stopped && succeeded());
        CHECK(session.connection.keptHandheld() && !until([&] { return session.stopped; }, 300) && !session.connection.syncing());
        if (unplug) session.device.unplug();
        else session.connection.requestStop();
        CHECK(until([&] { return session.stopped; }) && succeeded() && !session.connection.kept() && !session.connection.isOpen());
        CHECK(session.device.hangUps == !unplug && session.device.greetings == 1);
    }
    return true;
}
// The computer's side of openPocketPc() for one newer handheld in USB port 3-1, with a simulated handheld behind it.
struct SimulatedComputer {
    PocketPcSimulator& device;
    QTemporaryFile usb;      // stands in for the USB device, so it can be locked
    int usbError{0};         // what opening it fails with, or zero
    std::atomic<int> restarts{0};
    PocketPcFiles held;      // the handheld's serial port, or none while the driver is off

    explicit SimulatedComputer(PocketPcSimulator& device) : device(device) {
        if (!usb.open()) qFatal("temporary file");
    }
    ~SimulatedComputer() { drop(); }
    void drop() {
        if (held.port >= 0) ::close(held.port);
        held = {};
    }
    QString path() const {
        std::array<char, 64> name{};
        return held.port >= 0 && !ttyname_r(held.port, name.data(), name.size()) ? QString::fromLatin1(name.data()) : QString{};
    }
    PocketPcSystem system() {
        return {[this] {
                    // Linux forgets this on the last close, and here one stays open.
                    if (held.port >= 0) ioctl(held.port, TIOCNXCL);
                    return QList<PocketPcPort>{{"3-1", true, usb.fileName(), 0, path()}};
                },
                [this](const QString& name) {
                    if (!usbError) return ::open(QFile::encodeName(name).constData(), O_RDWR | O_CLOEXEC);
                    errno = usbError;
                    return -1;
                },
                [this](int, int, const PocketPcStop& stop) {
                    drop();
                    ++restarts;
                    held = device.open(stop);
                    return QString{};
                },
                [this](const QString& socket, const QString& name, int) { return socket == "3-1" && name == path(); }};
    }
};

// A newer handheld is restarted before its port opens. Without permission for that the port is just opened, with the
// shorter time and a second try.
bool windowsMobileRestart() {
    TestProfile profile("Windows Mobile restart");
    struct Cable : PocketPcSession {
        SimulatedComputer computer{device};
        std::atomic<int> opened{0};
        explicit Cable(int greetingMs, int wokenGreetingMs = 60000) {
            mode = DeviceConnection::Mode::windowsMobileUsb;
            auto kind = handheldKind(false);
            kind.greetingMs = greetingMs;
            kind.wokenGreetingMs = wokenGreetingMs;
            connection.setHandheldKind(kind);
        }
        bool sync(const TestProfile& profile) {
            stopped = false;
            connection.setPocketPcOpen([this](const PocketPcStop& stop) {
                ++opened;
                return openPocketPc({}, true, stop, computer.system());
            });
            return connection.start(mode, profile.target(pocketPc), {}, {}, {}).isEmpty() && until([this] { return stopped; }, pingMs);
        }
        QString message() const { return QString::fromStdString(status().message); }
    };
    {
        // Each sync restarts it.
        Cable cable(5000);
        CHECK(cable.sync(profile) && succeeded() && cable.computer.restarts == 1 && cable.device.hangUps == 1);
        CHECK(cable.sync(profile) && succeeded() && cable.computer.restarts == 2 && cable.device.hangUps == 2);
    }
    {
        // A restarted one gets the longer time on the same port.
        Cable cable(500, 10000);
        cable.device.greetingDelayMs = 1500;
        CHECK(cable.sync(profile) && succeeded() && cable.computer.restarts == 1 && cable.opened == 1);
    }
    {
        // And no second restart when even that runs out.
        Cable cable(300, 1500);
        cable.device.silent = true;
        QElapsedTimer time;
        time.start();
        CHECK(cable.sync(profile) && failed() && cable.computer.restarts == 1 && cable.opened == 1 && time.elapsed() >= 1500);
        CHECK(cable.message() == "The handheld didn't answer. Unplug the cable, plug it back in and connect again.");
    }
    {
        // Another copy of Frondly has it, and mustn't lose its driver.
        Cable cable(5000);
        const int other = ::open(QFile::encodeName(cable.computer.usb.fileName()).constData(), O_RDWR | O_CLOEXEC);
        CHECK(other >= 0 && !flock(other, LOCK_EX | LOCK_NB));
        const bool ended = cable.sync(profile);
        ::close(other);
        CHECK(ended && failed() && !cable.computer.restarts && cable.message().startsWith("Another program is using "));
    }
    for (const int error : {EACCES, EPERM}) {
        {
            // Just plugged in.
            Cable cable(5000);
            cable.computer.usbError = error;
            cable.computer.held = cable.device.open({});
            CHECK(cable.sync(profile) && succeeded() && !cable.computer.restarts && cable.device.greetings == 1);
        }
        Cable cable(300);
        cable.computer.usbError = error;
        cable.device.silent = true;
        cable.computer.held = cable.device.open({});
        CHECK(cable.sync(profile) && failed() && !cable.computer.restarts && cable.opened == 2);
        CHECK(cable.message() == "The handheld didn't answer. " + restartDenied());
    }
    {
        Cable cable(5000);
        cable.computer.usbError = EIO;
        cable.computer.held = cable.device.open({});
        CHECK(cable.sync(profile) && failed() && cable.message().startsWith("Could not open " + cable.computer.usb.fileName()));
    }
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
    // A fresh partnership uploads first. The desktop starts a second round for its own changes.
    bool uploadFirst(MobileSimulator& mobile) {
        if (!sync() || gotItem || !sync() || gotItem) return false;
        mobile.syncing = false;
        return until([&] { return mobile.syncing; });
    }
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
            CHECK(outlook->uploadFirst(mobile) && outlook->sync() && outlook->gotItem);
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
        if (!confirms) CHECK(outlook.uploadFirst(mobile));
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
    CHECK(result.leftOut.isEmpty() && result.message == "Synced.\n2 databases backed up.");
    CHECK(sync({"MemoDB"}, {"LockedDB"}));
    CHECK(result.leftOut.isEmpty() && result.message == "Synced.\n1 database backed up.");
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
    session.connection.requestStop();
    CHECK(until([&] { return session.stopped; }, stopMs));
    session.stopped = false;
    CHECK(session.connection.start(DeviceConnection::Mode::palmSerial, profile.target(dan), port, {}, {}).isEmpty());
    PalmSimulator again(0x1234, "Dan", true);
    const auto previous = status().syncs;
    CHECK(hotSync(again, [&] { return status().syncs > previous; }) && succeeded());
    return true;
}

uint32_t portRate(int master) {
    termios settings{};
    if (tcgetattr(master, &settings)) return 0;
    switch (cfgetospeed(&settings)) {
        case B9600: return 9600;
        case B19200: return 19200;
        case B38400: return 38400;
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
    CHECK(works(115200, 115200) && works(57600, 57600) && works(38400, 38400) && works(19200, 19200) && works(9600, 9600));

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
    bool listen(const TestProfile& profile, const QString& socket = {}) {
        stopped = false;
        return connection.start(DeviceConnection::Mode::palmUsb, profile.target(), socket, {}, {}).isEmpty();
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

bool zireGreeting() {
    TestProfile profile("Zire USB");
    UsbSession session;
    UsbCable cable(1);
    const auto master = cable.ports.front().master;
    termios settings{};
    CHECK(!tcgetattr(master, &settings));
    settings.c_lflag |= ICANON | ECHO | IEXTEN;
    settings.c_cc[VLNEXT] = 0x16;
    CHECK(!tcsetattr(master, TCSANOW, &settings));
    const auto header = QByteArray::fromHex("01ff00000016");
    const auto body = QByteArray::fromHex("90010000000000000020000000080000010000000000");
    int scans = 0;
    bool ready = false;
    session.connection.setUsbPorts([&] {
        // The header arrives during the identity check. In cooked mode Ctrl-V consumes its length.
        if (++scans == 2)
            ready = !tcgetattr(master, &settings) && !(settings.c_lflag & (ICANON | ECHO | IEXTEN)) &&
                    write(master, header.data(), header.size()) == header.size();
        return cable.list();
    });
    CHECK(session.listen(profile));
    CHECK(until([&] { return scans >= 2; }) && ready);
    PalmSimulator palm(0x1234, "Dan", false);
    const auto syncs = status().syncs;
    CHECK(write(master, body.data(), body.size()) == body.size());
    CHECK(session.hotSync(palm, cable, 0, [&] { return status().syncs == syncs + 1; }, false));
    CHECK(succeeded() && palm.ended);
    session.connection.stop();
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
    session.connection.stop();
    UsbCable chosen;
    first.device = "3-1#10";
    chosen.device = "3-2#11";
    session.cables = {&first, &chosen};
    CHECK(session.listen(profile, "3-2"));
    PalmSimulator again(0x1234, "Dan", false);
    const auto previous = status().syncs;
    CHECK(session.hotSync(again, chosen, 0, [&] { return status().syncs > previous; }) && succeeded());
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
    CHECK(add("1-5", "082d", 12, "visor", 0, "ttyUSB6") && add("1-6", "054c", 13, "clie_5", 1, "ttyUSB7"));
    const auto ports = palmUsbPorts(root.filePath("ports"));
    CHECK(ports.size() == 5 && ports[3].path == "/dev/ttyUSB6" && ports[4].path == "/dev/ttyUSB7");
    CHECK(ports[0].path == "/dev/ttyUSB2" && ports[1].path == "/dev/ttyUSB1" && ports[2].path == "/dev/ttyUSB4");
    CHECK(ports[0].device == ports[1].device && ports[0].device.endsWith("1-2#9") && ports[1].device != ports[2].device);
    return true;
}
#endif

bool recoveryLinks() {
    using namespace frondSync;
    QTemporaryDir parent;
    {
        Session session;
        SyncTarget target{};
        target.readOnly = true;
        CHECK(session.listen(target));
        NetworkPalm palm(0x1234, "Dan");
        palm.memo = true;
        palm.databases = {"MemoDB"};
        palm.recordCount = 2;
        QObject::connect(&session.connection, &DeviceConnection::rescuePreview, [&](quint64 id, const QString&) {
            session.connection.answerRescue(id, parent.path());
        });
        CHECK(until([&] { return session.stopped; }) && succeeded());
    }
    QDir dir(parent.path());
    CHECK(dir.cd(dir.entryList({"Frondly-*"}, QDir::Dirs).value(0)));
    const auto copy = recovery::open(dir.path());
    CHECK(copy.items.value("MemoDB #1").label.contains("Keep"));
    const auto root = QString::fromStdString(TestProfile::root());
    qint64 id{};
    CHECK(portable::recover(root, "Memo recovery", copy, {"MemoDB #1", "MemoDB #2"}, id).isEmpty());
    CHECK(portable::resume(root, id).isEmpty());
    SyncLibrary library;
    SyncProfile profile;
    std::string error;
    CHECK(library.Open(TestProfile::root(), error) && profile.Open(library.ProfilePath(*library.FindProfile(id)), error));
    for (int pass : {0, 1, 2, 3}) {
        CHECK(profile.SetPimAction(dan.key.toStdString(), PimKind::memos,
                                   pass ? PimAction::synchronize : PimAction::handheldOverwrites, error));
        Session session;
        CHECK(session.listen({"Memo recovery", id, profile.PcId(), dan}));
        NetworkPalm palm(0x1234, "Dan");
        palm.memo = true;
        palm.databases = {"MemoDB"};
        palm.recordCount = pass ? 2 : 0;
        if (pass == 1) palm.stallAtRecord = 1;
        CHECK(until([&] { return session.stopped; }));
        if ((pass >= 2) != succeeded()) qWarning() << pass << status().message.c_str();
        CHECK(pass >= 2 ? succeeded() : failed());
        CHECK(!palm.count(dlpWriteRecord) && !palm.count(dlpDeleteRecord));
        CHECK(profile.PimRecords(PimKind::memos).size() == 2);
    }
    return true;
}

bool palmRestore() {
    using namespace frondSync;
    TestProfile profile("Recovery");
    SyncProfile desktop;
    std::string error;
    PimRecord memo;
    memo.fields["text"] = "Keep";
    CHECK(desktop.Open(profile.folder.toStdString(), error) && desktop.SavePimRecord(memo, error));
    QTemporaryDir parent;
    QString source, app;
    int saved = 0;
    for (int pass : {0, 1, 2, 3, 4, 9, 5, 6, 7, 8}) {
        Session session;
        auto target = profile.target();
        target.readOnly = true;
        if (!pass || pass == 7) target.backup.restore.compare = [&](const QString& folder) {
            (pass == 7 ? app : source) = folder;
        };
        else {
            if (pass == 8) source = app;
            target.readOnly = false;
            target.restorePalm = true;
            CHECK(VerifyBackup(source));
            const auto item = recovery::open(source).items.value("Example");
            CHECK(item.palm);
            target.backup.restore = {source.toStdString(), "Example", item.hash.toStdString()};
        }
        CHECK(session.listen(target));
        const bool reset = pass >= 4 && pass <= 6;
        NetworkPalm palm(reset ? 0 : 0x4321, reset ? "" : "Sam");
        palm.restoring = true;
        if (!pass || saved) {
            palm.databases = {"Example"};
            palm.recordCount = pass ? saved : 2;
        }
        if (pass == 7) {
            palm.application = true;
            palm.recordCount = 1;
        }
        if (pass == 1 || pass == 8) palm.product = 2;
        if (pass == 2) palm.freeRam = 16;
        if (pass == 3) palm.databases = {"Other"};
        bool asked = false;
        QObject::connect(&session.connection, &DeviceConnection::rescuePreview, [&](quint64 id, const QString&) {
            session.connection.answerRescue(id, parent.path());
        });
        QObject::connect(&session.connection, &DeviceConnection::restorePreview, [&](quint64 id, const QString& text) {
            asked = text.contains("Example") && text.contains("Target backup");
            if (pass == 4) palm.cutOnCall = int(palm.calls.size()) + 3;
            session.connection.answerRescue(id, pass == 3 ? "" : "restore");
        });
        CHECK(until([&] { return session.stopped; }));
        CHECK(desktop.FindPimRecord(memo.id) && !desktop.FindPimRecord(memo.id)->deleted);
        CHECK(!palm.count(dlpDeleteDB) && !palm.count(dlpWriteUserInfo));
        if (!pass || pass == 7) { CHECK(succeeded()); }
        else if (pass < 4 || pass == 8 || pass == 9) {
            CHECK(failed() && asked == (pass == 3) && !palm.count(dlpCreateDB) && !palm.count(dlpWriteRecord));
        } else {
            saved = palm.recordCount;
            if (pass == 4) { CHECK(failed() && asked && saved == 1); }
            else {
                if (!succeeded()) qWarning() << status().message.c_str();
                CHECK(succeeded() && saved == 2 && !palm.count(dlpCreateDB));
                CHECK(palm.count(dlpWriteRecord) == (pass == 5 ? 1 : 0));
            }
        }
    }
    CHECK(QDir(parent.path()).entryList({"*.restore.json"}, QDir::Files).size() == 2);
    return true;
}

bool palmRescue() {
    using namespace frondSync;
    TestProfile profile("Rescue");
    SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(), error));
    PalmDb db;
    db.name = "Pending";
    db.type = FourCc("DATA");
    db.creator = FourCc("TEST");
    Bytes bytes;
    InstallItem item;
    CHECK(db.Write(bytes) && store.QueueInstall(dan.key.toStdString(), "Pending.pdb", bytes, item, error));
    PimRecord memo;
    memo.fields["text"] = "Pending deletion";
    CHECK(store.SavePimRecord(memo, error) && store.DeletePimRecord(memo.id, memo.revision, error));
    for (int pass : {-1, 0, 1, 2}) {
        QTemporaryDir parent;
        Session session;
        auto target = profile.target();
        target.readOnly = true;
        CHECK(session.listen(target));
        NetworkPalm palm(0x1234, "Dan");
        palm.databases = {"First", "Second"};
        palm.locked = {"Locked"};
        palm.recordCount = 1;
        QString preview;
        QObject::connect(&session.connection, &DeviceConnection::rescuePreview, [&](quint64 id, const QString& text) {
            preview = text;
            if (pass == 1) palm.cutOnCall = int(palm.calls.size()) + 8;
            session.connection.answerRescue(id, pass < 0 ? profile.folder : pass ? parent.path() : QString{});
        });
        CHECK(until([&] { return session.stopped; }));
        CHECK(preview.contains("Locked (cannot open)") && preview.contains("First (1 records"));
        CHECK(!session.questions && !session.replaced && store.PendingInstalls(dan.key.toStdString()).size() == 1);
        CHECK(store.FindPimRecord(memo.id) && store.FindPimRecord(memo.id)->deleted);
        for (auto call : palm.calls) {
            switch (call) {
                case dlpReadSysInfo: case dlpReadUserInfo: case dlpReadStorageInfo: case dlpReadDBList:
                case dlpOpenConduit: case dlpOpenDB: case dlpReadOpenDBInfo: case dlpCloseDB:
                case dlpReadAppBlock: case dlpReadSortBlock: case dlpReadRecord: case dlpEndOfSync:
                case dlpGetSysDateTime: break;
                default: CHECK(false);
            }
        }
        CHECK(!palm.ended || palm.endStatus != dlpTermNormal);
        QDir dir(parent.path());
        const auto folders = dir.entryList({"Frondly-*"}, QDir::Dirs);
        if (pass <= 0) {
            if (pass < 0) CHECK(failed() && status().message.find("outside") != std::string::npos);
            CHECK(folders.empty() && !palm.count(dlpReadRecord));
            continue;
        }
        CHECK(folders.size() == 1 && dir.cd(folders.first()));
        QFile report(dir.filePath("Inventory.txt"));
        CHECK(report.open(QIODevice::ReadOnly));
        CHECK(report.readAll().startsWith(pass == 1 ? "Interrupted" : "Partial"));
        QFile first(dir.filePath("2-First.pdb"));
        CHECK(first.open(QIODevice::ReadOnly));
        const auto data = first.readAll();
        CHECK(PalmDb::Read(Bytes(data.begin(), data.end()), db, error) && db.name == "First" && db.records.size() == 1);
        CHECK(dir.exists("3-Second.pdb") == (pass == 2));
        if (pass == 2) {
            const auto partial = recovery::open(dir.path());
            CHECK(!partial.omissions.empty() && partial.items.contains("Second"));
        }
    }
    Session session;
    CHECK(session.listen(profile.target(dan)));
    NetworkPalm palm(0x1234, "Dan");
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && palm.count(dlpCreateDB) == 1 && store.InstallQueue(true).empty());
    return true;
}

bool importedProfilePause() {
    TestProfile profile("Needs review");
    QFile marker(profile.folder + "/Review");
    CHECK(marker.open(QIODevice::WriteOnly));
    marker.close();
    Session session;
    CHECK(!session.connection.start(DeviceConnection::Mode::palmNetwork, profile.target(), {}, local, local).isEmpty());
    CHECK(!session.connection.isOpen());
    auto target = profile.target();
    target.readOnly = true;
    CHECK(session.listen(target));
    session.connection.stop();
    CHECK(marker.remove());
    CHECK(session.listen(profile.target()));
    session.connection.stop();
    return true;
}

bool requiredBackup() {
    using namespace frondSync;
    TestProfile profile("Before writes");
    SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(), error));
    PalmDb db;
    db.name = "Queued";
    db.creator = FourCc("TEST");
    db.type = FourCc("DATA");
    InstallItem item;
    Bytes data;
    CHECK(db.Write(data) && store.QueueInstall(dan.key.toStdString(), "Queued.pdb", data, item, error));
    QTemporaryDir parent;
    std::atomic<int> completed{};
    auto target = profile.target(dan);
    target.backup = {"first-device", [&](const auto&) { return parent.path().toStdString(); }, [&](const auto&) { ++completed; }};
    for (bool locked : {true, false}) {
        Session session;
        CHECK(session.listen(target));
        NetworkPalm palm(0x1234, "Dan");
        palm.databases = {"Data"};
        palm.recordCount = 1;
        if (locked) palm.locked = {"Locked"};
        CHECK(until([&] { return session.stopped; }));
        if (locked) {
            CHECK(failed() && !completed && !palm.count(dlpCreateDB) && !palm.count(dlpWriteUserInfo));
            CHECK(store.PendingInstalls(dan.key.toStdString()).size() == 1);
        } else {
            if (!succeeded()) qWarning() << status().message.c_str();
            CHECK(succeeded() && completed == 1 && palm.count(dlpCreateDB) == 1);
        }
    }
    QDir dir(parent.path());
    int verified = 0;
    for (const auto& name : dir.entryList({"Frondly-*"}, QDir::Dirs)) {
        if (name.endsWith(".partial")) {
            CHECK(!VerifyBackup(dir.filePath(name)));
            continue;
        }
        ++verified;
        CHECK(VerifyBackup(dir.filePath(name)));
        QFile saved(dir.filePath(name + "/2-Data.pdb"));
        CHECK(saved.open(QIODevice::Append) && saved.write("!") == 1);
        saved.close();
        CHECK(!VerifyBackup(dir.filePath(name)));
    }
    CHECK(verified == 1);
    return true;
}

bool mobileBackup() {
    using namespace frondSync;
    TestProfile profile("Mobile backup");
    SyncProfile store;
    std::string error;
    CHECK(store.Open(profile.folder.toStdString(), error));
    PimRecord contact;
    contact.kind = PimKind::contacts;
    contact.fields["name"] = "Before";
    CHECK(store.SavePimRecord(contact, error));
    QTemporaryDir parent;
    Session session;
    auto target = profile.target(mobileHandheld);
    target.backup = {"mobile-device", [&](const auto&) { return parent.path().toStdString(); },
        [](const auto&) { throw std::runtime_error("Simulated schedule write failure"); }};
    CHECK(session.connection.start(DeviceConnection::Mode::activeSync, target, {}, local, local).isEmpty());
    MobileSimulator mobile(19990);
    mobile.files["\\pim.vol"] = "raw Outlook";
    CHECK(until([&] { return session.stopped; }));
    CHECK(failed() && status().message.find("schedule write failure") != std::string::npos);
    for (auto op : mobile.operations) CHECK(op == 0x43 || op == 0x4b || op == 0x1a || op == 0x16 || op == 0x17 || op == 0x19);
    QDir dir(parent.path());
    CHECK(dir.cd(dir.entryList({"Frondly-*"}, QDir::Dirs).value(0)) && VerifyBackup(dir.path()));
    CHECK(dir.entryList({"*-Desktop-*.json"}, QDir::Files).size() == 4);
    QFile outlook(dir.filePath(dir.entryList({"*-pim.vol"}, QDir::Files).value(0)));
    CHECK(outlook.open(QIODevice::ReadOnly) && outlook.readAll() == "raw Outlook");
    QFile contacts(dir.filePath(dir.entryList({"*-Desktop-contacts.json"}, QDir::Files).value(0)));
    CHECK(contacts.open(QIODevice::ReadOnly) && contacts.readAll().contains("Before"));
    const auto copy = recovery::open(dir.path());
    const auto key = "Desktop-contacts.json #" + QString::number(contact.id);
    CHECK(copy.items.value(key).label.contains("Before"));
    const auto item = copy.items.value(key);
    auto other = item;
    other.hash = "changed";
    CHECK(recovery::change(&item, &other) == "Replace" && recovery::change(&item, nullptr) == "Add");
    CHECK(recovery::change(nullptr, &item).contains("delete"));
    QTemporaryDir root;
    qint64 id{};
    CHECK(portable::recover(root.path(), "Recovered", copy, {key, key}, id).isEmpty());
    CHECK(portable::paused(root.path(), id));
    SyncLibrary library;
    SyncProfile recovered;
    CHECK(library.Open(root.path().toStdString(), error));
    CHECK(recovered.Open(library.ProfilePath(*library.FindProfile(id)), error));
    CHECK(recovered.PimRecords(PimKind::contacts).size() == 1);
    CHECK(recovered.PimRecords(PimKind::contacts).front().fields == contact.fields);
    return true;
}

bool mobileNotes() {
    Session session;
    QTemporaryDir parent;
    SyncTarget target{};
    target.readOnly = true;
    CHECK(session.connection.start(DeviceConnection::Mode::activeSync,target,{},local,local).isEmpty());
    MobileSimulator mobile(19990);
    mobile.listDocuments = true;
    const auto note = frondSync::WritePwiNote("Folder note");
    CHECK(note);
    const QByteArray data(reinterpret_cast<const char*>(note->data()),note->size());
    const QString path = "\\My Documents\\Business\\Example.pwi";
    mobile.files[path] = data;
    mobile.files["\\My Documents\\Frond Sync\\Example.pwi"] = data;
    const auto original = mobile.files;
    QObject::connect(&session.connection, &DeviceConnection::rescuePreview, [&](quint64 id, const QString&) {
        session.connection.answerRescue(id,parent.path());
    });
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && mobile.files==original);
    QDir dir(parent.path());
    CHECK(dir.cd(dir.entryList({"Frondly-*"},QDir::Dirs).value(0)));
    const auto copy = recovery::open(dir.path());
    for (const auto& key : original.keys()) {
        const auto item = copy.items.value(key);
        CHECK(item.document && !item.record && recovery::contents(dir.path(),item)==data);
    }
    return true;
}

bool storageSession(bool palm) {
    Session session;
    QTemporaryDir temp;
    QFile f(temp.filePath("sample"));
    const QByteArray content(19001,'X');
    CHECK(f.open(QIODevice::WriteOnly) && f.write(content)==content.size());
    f.close();
    SyncTarget target{};
    target.backup.browser=std::make_shared<storage::Browser>();
    std::atomic<bool> passed=false;
    target.backup.browser->run=[&](storage::Stores stores,const storage::Alive&,QString){
        auto& s=stores.first();
        const auto rows=storage::listing(s,{});
        storage::require(rows.size()==1,"Expected one entry");
        if (palm) {
            QBuffer buffer;
            buffer.open(QIODevice::WriteOnly);
            storage::fetch(s,"/First",&buffer);
            passed=s.databases && rows.first().description.contains("TEST") && buffer.data().startsWith("First");
        } else {
            storage::require(storage::listing(s,"/My Documents").size()==1026,"Incomplete large folder");
            storage::send(s,"/My Documents/Été.txt",temp.filePath("sample"));
            s.rename("/My Documents/Été.txt","/My Documents/After.txt");
            QBuffer buffer;
            buffer.open(QIODevice::WriteOnly);
            storage::fetch(s,"/My Documents/After.txt",&buffer);
            passed=buffer.data()==content;
            s.remove("/My Documents/After.txt");
        }
    };
    if (palm) {
        CHECK(session.listen(target));
        NetworkPalm device(0x1234,"Dan");
        device.databases={"First"};
        device.recordCount=1;
        CHECK(until([&]{return session.stopped;}));
        CHECK(std::find(device.calls.begin(),device.calls.end(),frondSync::dlpWriteUserInfo)==device.calls.end());
    } else {
        CHECK(session.connection.start(DeviceConnection::Mode::activeSync,target,{},local,local).isEmpty());
        MobileSimulator device(19990);
        device.listDocuments=true;
        for (int i=0;i<1025;++i)
            device.files[QString("\\My Documents\\Item%1").arg(i)]="X";
        device.files["\\My Documents\\Photo"]="Picture";
        CHECK(until([&]{return session.stopped;}));
        CHECK(device.files.size()==1026 && !device.operations.contains(0x59));
    }
    if (!passed || !succeeded()) qWarning() << (palm ? "Palm" : "Mobile") << status().Describe().c_str();
    CHECK(passed && succeeded());
    return true;
}

bool mobileRescue() {
    Session session;
    SyncTarget target{};
    target.readOnly = true;
    CHECK(session.connection.start(DeviceConnection::Mode::activeSync, target, {}, local, local).isEmpty());
    MobileSimulator mobile(19990);
    QString preview;
    QObject::connect(&session.connection, &DeviceConnection::rescuePreview, [&](quint64 id, const QString& text) {
        preview = text;
        session.connection.answerRescue(id, {});
    });
    CHECK(until([&] { return session.stopped; }));
    CHECK(preview.contains("(empty)") && mobile.lists == 3);
    for (auto op : mobile.operations) CHECK(op == 0x43 || op == 0x4b || op == 0x1a);
    return true;
}

#ifdef FRONDLY_POCKET_PC
bool pocketRescue(bool recover = false, int major = 4, QByteArray platform = "PocketPC") {
    PocketPcSession session;
    session.device.ceMajor = major;
    session.device.ceMinor = major == 4 ? 20 : 0;
    session.device.platformName = platform;
    QTemporaryDir parent;
    session.device.store("\\My Documents\\Example.txt", "Example");
    session.device.store("\\My Documents\\Growing.txt", "");
    const auto note = frondSync::WritePwiNote("Typed note");
    CHECK(note);
    const QByteArray raw(reinterpret_cast<const char*>(note->data()), note->size());
    session.device.store("\\My Documents\\Note.pwi", raw);
    session.device.store("\\Application Data\\Example.dat", "Settings");
    session.connection.setPocketPcOpen(session.device.opener());
    SyncTarget target{};
    target.readOnly = true;
    CHECK(session.connection.start(session.mode, target, {}, {}, {}).isEmpty());
    QObject::connect(&session.connection, &DeviceConnection::rescuePreview, [&](quint64 id, const QString&) {
        if (!recover) session.device.store("\\My Documents\\Growing.txt", "More");
        session.connection.answerRescue(id, parent.path());
    });
    CHECK(until([&] { return session.stopped; }));
    CHECK(succeeded() && !session.device.changes && !session.partnerships && !session.device.unknown);
    QDir dir(parent.path());
    CHECK(dir.cd(dir.entryList({"Frondly-*"}, QDir::Dirs).value(0)));
    if (recover) {
        const auto copy = recovery::open(dir.path());
        CHECK(copy.os.startsWith(QString("Windows CE %1.").arg(major)) && copy.os.endsWith("Made Up 1000"));
        QTemporaryDir root;
        qint64 id{};
        CHECK(portable::recover(root.path(), "Files", copy, {"\\My Documents\\Note.pwi"}, id).isEmpty());
        frondSync::SyncLibrary library;
        std::string error;
        CHECK(library.Open(root.path().toStdString(), error));
        QFile file(QString::fromStdString(library.ProfilePath(*library.FindProfile(id))) + "/Files/Note.pwi");
        CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == raw);
        return true;
    }
    CHECK(session.connection.leftOut() == QString::fromStdString(status().message));
    CHECK(!dir.exists("2-Growing.txt") && status().message.find("skipped 1") != std::string::npos);
    QFile original(dir.filePath("3-Note.pwi"));
    CHECK(original.open(QIODevice::ReadOnly) && original.readAll() == raw);
    QFile text(dir.filePath(dir.entryList({"*-Note.pwi.txt"}, QDir::Files).value(0)));
    CHECK(text.open(QIODevice::ReadOnly) && text.readAll() == "Typed note");
    QFile settings(dir.filePath("4-Example.dat"));
    CHECK(settings.open(QIODevice::ReadOnly) && settings.readAll() == "Settings");
    QFile file(dir.filePath("1-Example.txt"));
    CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == "Example");
    return true;
}

bool otherCradles() {
    for (bool mobile : {false, true}) {
        PocketPcSimulator device;
        SimulatedComputer pc(device);
        PocketPcStop stop;
        pc.held = device.open(stop);
        auto system = pc.system();
        const QString socket = "3-1:1.2 (1234:5678)";
        system.ports = [&] { return QList<PocketPcPort>{{socket, !mobile, {}, 2, pc.path(), true}}; };
        const auto files = openPocketPc(socket, mobile, stop, system);
        CHECK(files.port >= 0 && files.usb == -1 && !pc.restarts);
        ::close(files.port);
    }
    return true;
}

bool earlyWindows(int major, QByteArray platform) {
    TestProfile profile("Early CE " + platform.toStdString() + std::to_string(major));
    PocketPcSession session;
    session.device.ceMajor = major;
    session.device.ceMinor = major == 4 ? 20 : 0;
    session.device.platformName = platform;
    CHECK(session.open(profile));
    CHECK(until([&] { return session.stopped; }) && failed());
    CHECK(status().message.find("Connect read-only") != std::string::npos);
    CHECK(!session.device.changes && !session.partnerships && !session.device.reads);
    return pocketRescue(true, major, platform);
}
#endif

#include "PollenTest.h"
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir data;
    if (!data.isValid()) return 1;
    frondSync::SyncOptions options;
    options.root = data.path().toStdString();
    frondSync::SyncManager::Get().Configure(options);
    if (app.arguments().contains("--tx-retry")) return txRecovery() ? 0 : 1;
    if (app.arguments().contains("--ir")) {
        if (!pollenFrames() || !infraredEndpoint()) return 1;
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
        if (!runPalmSerial(pollenUsb)) return 1;
#endif
        return pollenTls() ? 0 : 1;
    }
    if (app.arguments().contains("--storage")) {
#ifdef FRONDLY_POCKET_PC
        if (!exchangeCapacity() || !pocketPcFiles()) return 1;
#endif
        if (!palmWriteSafety() || !storageSession(true) || !storageSession(false)) return 1;
        qInfo("Palm and Windows Mobile storage passed");
        return 0;
    }
    if (!palmNetwork()) {
        qCritical("Palm network handshake failed.");
        return 1;
    }
    if (!activeSync()) {
        qCritical("ActiveSync control handshake failed.");
        return 1;
    }
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
    if (app.arguments().contains("--zire")) return zireGreeting() && usbCable() ? 0 : 1;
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
#ifdef FRONDLY_POCKET_PC
    if (app.arguments().contains("--organiser-retry")) {
        run("Pocket PC calendar and tasks", pocketPcCalendarAndTasks());
        run("Pocket PC cut and skipped contacts", pocketPcContactProblems());
        run("stop while the device is busy", stopWhileBusy());
        run("unconfirmed change", unconfirmedChange());
        return failures ? 1 : 0;
    }
    if (app.arguments().contains("--coverage") || app.arguments().size() == 1) {
        if (app.arguments().contains("--coverage")) {
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
            run("Serial cradle speeds", runPalmSerial(cradleRate));
            run("Palm, Handspring and CLIÉ USB", usbPortList());
#endif
            run("Classic and Garnet records", palmSampleFormats());
            run("Windows USB selection", pocketPcChoice());
        }
        run("Manual serial interfaces", otherCradles());
        run("Pocket PC 2003 SE", pocketPcSample(true));
        run("Phone unlock", mobileUnlock(true));
        run("Early Pocket PC", earlyWindows(3, "PocketPC"));
        run("Handheld PC", earlyWindows(3, "H/PC"));
        run("Other CE 4.20", earlyWindows(4, "H/PC"));
        if (app.arguments().contains("--coverage")) return failures ? 1 : 0;
    }
    if (app.arguments().contains("--air-deferred")) {
        run("AirSync deferred changes across restarts", airDeferred());
        return failures ? 1 : 0;
    }
    if (app.arguments().contains("--rules") || app.arguments().size() == 1) {
        run("AirSync deferred changes across restarts", airDeferred());
        run("AirSync directional changes and replay", airRules() && airRules(true) && airRules(false, true));
        run("File directions", fileRules());
        run("Pocket PC direction matrix", directionRules());
        run("Palm bulk deletions", palmRules());
        if (app.arguments().contains("--rules")) return failures ? 1 : 0;
    }
    if (app.arguments().contains("--details") || app.arguments().size() == 1) {
        run("Air contacts", airDetails(frondSync::PimKind::contacts));
        run("Air calendar", airDetails(frondSync::PimKind::calendar));
        run("Air tasks", airDetails(frondSync::PimKind::tasks));
        run("Overnight details", overnightDetails());
        run("Palm before Pocket PC", sharedDetails(true));
        run("Pocket PC before Palm", sharedDetails(false));
        if (app.arguments().contains("--details")) return failures ? 1 : 0;
    }
    if (app.arguments().contains("--notes") || app.arguments().size()==1) {
        run("Windows Mobile note folders",mobileNotes());
        run("Pocket PC mixed original", pocketPcOriginal());
        if (app.arguments().contains("--notes")) {
            run("Pocket PC memo opt-in", pocketPcMemos());
            return failures ? 1 : 0;
        }
    }
#endif
    if (app.arguments().contains("--restore") || app.arguments().size() == 1) {
        run("Palm restore", palmRestore());
        run("Recovery links", recoveryLinks());
        if (app.arguments().contains("--restore")) {
            run("Mobile records", mobileBackup());
#ifdef FRONDLY_POCKET_PC
            run("Pocket files", pocketRescue(true));
#endif
            return failures ? 1 : 0;
        }
    }
    if (app.arguments().contains("--rescue") || (!app.arguments().contains("--sample") && !app.arguments().contains("--connections"))) {
        run("Imported profile pause", importedProfilePause());
        run("Required backup", requiredBackup());
        run("Mobile backup", mobileBackup());
        run("Palm rescue", palmRescue());
        run("Mobile rescue", mobileRescue());
#ifdef FRONDLY_POCKET_PC
        run("Pocket PC rescue", pocketRescue());
#endif
        if (app.arguments().contains("--rescue")) return failures ? 1 : 0;
    }
    if (!app.arguments().contains("--sample")) run("TX recovery", txRecovery());
    if (app.arguments().contains("--connections")) {
        run("different handheld", cancelled(0x5678, "Sam"));
        run("port problems", portProblems());
        run("password", mobilePassword());
        run("unlock", mobileUnlock());
#ifdef FRONDLY_POCKET_PC
        run("Pocket PC port choice", pocketPcChoice());
        run("Pocket PC files", pocketPcFiles());
#endif
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
        run("shared cradle", runPalmSerial(sharedCradle));
        run("USB port list", usbPortList());
        run("two USB Palms", twoUsbPalms());
#endif
        return failures ? 1 : 0;
    }
    run("Palm sample formats", palmSampleFormats());
    run("Palm sample", sampleSessions(true));
    run("Mobile sample", sampleSessions(false));
#ifdef FRONDLY_POCKET_PC
    run("Pocket PC sample", pocketPcSample());
#endif
    if (app.arguments().contains("--sample")) return failures ? 1 : 0;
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
    run("Windows Mobile 5 password", mobilePassword());
    run("Windows Mobile 6 unlock", mobileUnlock());
    run("Windows Mobile restarted", mobileRestart());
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
    run("Pocket PC partnership", pocketPcPartnership());
    run("Pocket PC contacts", pocketPcContacts());
    run("Pocket PC calendar and tasks", pocketPcCalendarAndTasks());
    run("Pocket PC memos", pocketPcMemos());
    run("Pocket PC cut and skipped contacts", pocketPcContactProblems());
    run("Pocket PC question", pocketPcQuestion());
    run("Pocket PC model", pocketPcModel());
    run("Pocket PC unplugged", pocketPcUnplugged());
    run("Pocket PC wait for port 990", pocketPcWait());
    run("Pocket PC tries", pocketPcTries());
    run("Pocket PC opening", pocketPcOpening());
    run("Pocket PC restart", pocketPcRestart());
    run("Windows Mobile greeting", windowsMobileGreeting());
    run("Windows Mobile on a USB cable", windowsMobileCable());
    run("Windows Mobile restart on a USB cable", windowsMobileRestart());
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
    run("Zire USB greeting", zireGreeting());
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
