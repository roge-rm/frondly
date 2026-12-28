// Finding the Palm conduit helper, and HotSyncs where conduits can't run.
#include <memory>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>

#include <sys/resource.h>

#include "DeviceConnection.h"
#include "HelperPaths.h"
#include "PalmConduitProcess.h"
#include "PalmSimulator.h"
#include "SyncSample.h"
#include "sync/SyncManager.h"

#define CHECK(condition) \
    if (!(condition)) { \
        qCritical("%s:%d: %s", __func__, __LINE__, #condition); \
        return false; \
    }

namespace {

constexpr int timeoutMs = 120000;  // Only reached when something hangs.
constexpr char hostVariable[] = "FROND_PALM_CONDUIT_HOST";

bool write(const QString& path, const QByteArray& data = "x") {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).path()) && file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// Runs a copy of this program from a layout, since the lookup starts from where the program is.
QString found(const QString& program, const QString& given = {}) {
    QProcess process;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove(hostVariable);
    if (!given.isEmpty()) environment.insert(hostVariable, given);
    process.setProcessEnvironment(environment);
    process.start(program, {"--find"});
    return process.waitForFinished(timeoutMs) && process.exitCode() == 0 ? QString::fromLocal8Bit(process.readAllStandardOutput()) : "failed";
}

bool lookup() {
    QTemporaryDir made;
    const QDir root(QFileInfo(made.path()).canonicalFilePath());
    const auto bin = root.filePath("usr/bin/frondly");
    const auto installed = QDir::cleanPath(root.filePath("usr/bin/" FRONDLY_HELPER_DIR "/installer-shims"));
    CHECK(root.mkpath("usr/bin") && root.mkpath("build") && QFile::copy(QCoreApplication::applicationFilePath(), bin));
    CHECK(found(bin).isEmpty());

    // A build with only the 32-bit tools has no x86 folder.
    CHECK(write(installed + "/PalmConduitHost.exe") && found(bin) == installed + "/PalmConduitHost.exe");
    CHECK(write(installed + "/x86/PalmConduitHost.exe") && found(bin) == installed + "/x86/PalmConduitHost.exe");
    CHECK(found(bin, "/chosen/host.exe") == "/chosen/host.exe");

    const auto build = root.filePath("build/frondly"), built = root.filePath("build/installer-shims/x86/PalmConduitHost.exe");
    CHECK(QFile::copy(bin, build) && write(built) && found(build) == built);
    return true;
}

// A HotSync with a registered conduit that can't start.
bool withoutConduits(const char* name, const std::string& expected) {
    std::string error;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo info;
    frondSync::SyncProfile profile;
    CHECK(library.Open(frondSync::SyncManager::Get().Root(), error) && library.CreateProfile(name, info, error));
    const auto folder = library.ProfilePath(info);
    CHECK(profile.Open(folder, error));
    CHECK(write(QString::fromStdString(folder) + "/conduits/registered/54657374.conf", "name \"C:\\\\Test\\\\Test.dll\"\n"));

    const QHostAddress local(QStringLiteral("127.0.0.1"));
    DeviceConnection connection;
    bool stopped = false;
    QObject::connect(&connection, &DeviceConnection::stopped, [&] { stopped = true; });
    const auto problem = connection.start(DeviceConnection::Mode::palmNetwork, {name, info.id, profile.PcId(), {}}, {}, local, local);
    if (!problem.isEmpty()) qCritical().noquote() << problem;
    CHECK(problem.isEmpty());
    QTcpSocket socket;
    PalmSimulator palm(0x1234, "Dan", false);
    palm.send = [&](const QByteArray& bytes) { socket.write(bytes); };
    QObject::connect(&socket, &QTcpSocket::connected, [&] { palm.start(); });
    QObject::connect(&socket, &QTcpSocket::readyRead, [&] { palm.receive(socket.readAll()); });
    socket.connectToHost(local, 14238);
    QElapsedTimer timer;
    timer.start();
    while (!stopped && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    const auto status = frondSync::SyncManager::Get().Status();
    qInfo("%s", status.message.c_str());
    CHECK(stopped && status.state == frondSync::SyncStatus::State::done);
    CHECK(status.message.find("Palm conduits didn't run: " + expected) != std::string::npos);
    // The backup and the end of the sync still happen.
    CHECK(palm.ended && palm.endStatus == 0 && palm.count(frondSync::dlpReadDBList) && palm.count(frondSync::dlpWriteUserInfo));
    const auto log = profile.LogEntries("palm:00001234:Dan");
    CHECK(std::any_of(log.begin(), log.end(), [&](const auto& entry) { return entry.text == "Palm conduits didn't run: " + expected; }));
    return true;
}

bool recordDetails(const std::string& root) {
    using namespace frondSync;
    SyncProfile store;
    std::string error;
    SyncLibrary library;
    ProfileInfo info;
    CHECK(library.Open(root, error) && library.CreateProfile("Details", info, error));
    CHECK(store.Open(library.ProfilePath(info), error));
    for (auto format : {PalmPimFormat::classic, PalmPimFormat::garnet}) {
        for (auto source : syncSample::records()) {
            const bool contact = source.kind == PimKind::contacts;
            if (contact) {
                source.fields["phone1"] = "555";
                source.fields["phoneLabel1"] = "7";
                source.fields["phone7"] = "456";
                source.fields["street2"] = "Second";
                source.fields["birthday"] = "1980-10-20";
                source.fields["custom9"] = "Extra";
            }
            const auto tail = format == PalmPimFormat::classic ? "palm-classic.tail" : "palm-garnet.tail";
            source.extras[tail] = {0, 0x81, 0xff};
            source.extras["other"] = {4, 5};
            Bytes raw;
            CHECK(EncodePalmPim(source, format, raw, error));
            PimRecord native;
            CHECK(DecodePalmPim(source.kind, format, raw, native, error));
            native.category = source.category;
            native.secret = source.secret;
            auto row = source;
            ApplyPalmPim(native, format, row);
            CHECK(store.SavePimRecord(row, error));
            auto saved = store.FindPimRecord(row.id);
            CHECK(saved && saved->extras == source.extras && syncSample::containsFields(*saved, source));
            saved->category = "Edited";
            CHECK(store.SavePimRecord(*saved, error));
            const auto again = store.FindPimRecord(row.id);
            Bytes changed;
            CHECK(again && again->secret == source.secret && again->category == "Edited");
            CHECK(EncodePalmPim(*again, format, changed, error) && changed == raw);
        }
    }
    return true;
}

// Wine isn't to blame when the computer is out of something.
bool outOfFiles() {
    rlimit before{};
    CHECK(!getrlimit(RLIMIT_NOFILE, &before));
    const rlimit none{0, before.rlim_max};
    CHECK(!setrlimit(RLIMIT_NOFILE, &none));
    frondSync::ConduitProcess process(nullptr);
    const bool started = process.Start("host.exe", "test.dll", "wine");
    const auto problem = process.StartProblem();
    CHECK(!setrlimit(RLIMIT_NOFILE, &before));
    qInfo("%s", problem.c_str());
    CHECK(!started && problem == "Couldn't start the Palm conduit host: Too many open files.");
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--find")) {
        findPalmConduitHost();
        fputs(qgetenv(hostVariable).constData(), stdout);
        return 0;
    }
    QTemporaryDir data;
    if (!data.isValid()) return 1;
    frondSync::SyncOptions options;
    options.root = data.path().toStdString();
    frondSync::SyncManager::Get().Configure(options);
    int failures = 0;
    const auto run = [&](const char* name, bool passed) {
        qInfo("%s: %s", name, passed ? "passed" : "FAILED");
        failures += !passed;
    };
    run("Record details", recordDetails(options.root));
    if (app.arguments().contains("--details")) return failures ? 1 : 0;
    run("finding the helper", lookup());
    qunsetenv(hostVariable);
    run("no helper", withoutConduits("No helper", "The helper PalmConduitHost.exe is missing."));
    const auto host = data.filePath("PalmConduitHost.exe");
    write(host);
    qputenv(hostVariable, host.toLocal8Bit());
    qputenv("PATH", data.path().toLocal8Bit());
    run("no Wine", withoutConduits("No Wine", "Couldn't start Wine. Check that it's installed."));
    write(data.filePath("wine"));
    run("Wine that can't run", withoutConduits("Bad Wine", "Couldn't start Wine: Permission denied."));
    run("no room for the helper", outOfFiles());
    return failures ? 1 : 0;
}
