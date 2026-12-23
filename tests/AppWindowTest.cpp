#include <QAbstractItemView>
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include <memory>

#include "AppWindow.h"
#include "DavServer.h"
#include "MobileSimulator.h"
#include "PalmSimulator.h"
#include "pim/PimDesktopSync.h"
#include "pim/dav/DavProvider.h"
#include "sync/SyncManager.h"

using namespace frondly::pim;
using frondSync::PimKind;
using Mode = DeviceConnection::Mode;

namespace {

const QHostAddress local(QStringLiteral("127.0.0.1"));
const auto oldSync = QDateTime::fromString("2026-01-02T03:04:05Z", Qt::ISODate);

bool until(const std::function<bool()>& done, int timeoutMs = 10000) {
    QElapsedTimer time;
    time.start();
    while (!done() && time.elapsed() < timeoutMs) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return done();
}

QPushButton* button(QWidget& parent, const QString& text) {
    for (auto* found : parent.findChildren<QPushButton*>())
        if (found->text() == text) return found;
    CHECK(!"button");
    return nullptr;
}

bool shows(QWidget& parent, const QString& text) {
    for (auto* label : parent.findChildren<QLabel*>())
        if (label->isVisible() && label->text().contains(text)) return true;
    return false;
}

struct NetworkPalm : PalmSimulator {
    QTcpSocket socket;
    NetworkPalm() : PalmSimulator(0x1234, "Dan", false) {
        send = [this](const QByteArray& bytes) { socket.write(bytes); };
        QObject::connect(&socket, &QTcpSocket::connected, [this] { start(); });
        QObject::connect(&socket, &QTcpSocket::readyRead, [this] { receive(socket.readAll()); });
        socket.connectToHost(local, 14238);
    }
};

// A profile with one device that synced before, and the window on it.
struct Setup {
    explicit Setup(Mode mode = Mode::palmNetwork) {
        std::string error;
        frondSync::SyncOptions options;
        options.root = folder.path().toStdString();
        frondSync::SyncManager::Get().Configure(options);
        CHECK(library.Open(options.root, error) && library.CreateProfile("Home", info, error));
        CHECK(store.Open(library.ProfilePath(info), error));
        SavedDevice device;
        device.id = "one";
        device.name = "Handheld";
        device.mode = mode;
        device.host = device.peer = local.toString();
        device.profileId = info.id;
        device.profilePcId = store.PcId();
        device.lastSync = oldSync;
        CHECK(changeDevices(folder.path(), device, DeviceChange::add));
        profile = {folder.path(), info.id, {}};
    }
    void open() {
        window = std::make_unique<AppWindow>(19990, folder.path());
        window->show();
        question = window->findChild<QMessageBox*>("closeQuestion");
        CHECK(question);
    }
    void showPage(int row) { window->findChild<QListWidget*>("navigation")->setCurrentRow(row); }
    SavedDevice saved() { return loadDevices(folder.path()).at(0); }

    QTemporaryDir folder;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo info;
    frondSync::SyncProfile store;
    Profile profile;
    std::unique_ptr<AppWindow> window;
    QMessageBox* question{};
};

void partialSync() {
    Setup setup;
    setup.open();
    auto& window = *setup.window;
    const auto sync = [&](bool locked) {
        button(window, "Listen for HotSync")->click();
        NetworkPalm palm;
        palm.lockedDatabase = locked;
        CHECK(until([&] { return button(window, "Listen for HotSync")->isVisible(); }) && palm.ended);
    };
    sync(true);
    CHECK(shows(window, "Partly synced. Not backed up: 1."));
    // The records were synced, so only the message tells about the backup.
    CHECK(setup.saved().lastSync > oldSync && setup.saved().handheld.name == "Dan");
    sync(false);
    CHECK(!shows(window, "Partly synced"));
}

void closeWithoutSync() {
    Setup setup;
    setup.open();
    button(*setup.window, "Listen for HotSync")->click();
    setup.showPage(1);
    CHECK(shows(*setup.window, "Unavailable while HotSync is open."));
    // Nothing is syncing yet, so there is nothing to ask.
    CHECK(setup.window->close() && !setup.question->isVisible());
}

void closeDuringHotSync() {
    Setup setup;
    setup.open();
    auto& window = *setup.window;
    button(window, "Listen for HotSync")->click();
    NetworkPalm palm;
    palm.holdAt = frondSync::dlpReadDBList;
    CHECK(until([&] { return palm.held; }));
    CHECK(!window.close() && setup.question->isVisible());
    CHECK(setup.question->defaultButton()->text() == "Keep open" && setup.question->escapeButton() == setup.question->defaultButton());
    setup.question->defaultButton()->click();
    CHECK(!until([&] { return !window.isVisible() || !setup.question->isHidden(); }, 200));
    CHECK(palm.socket.state() == QAbstractSocket::ConnectedState);
    CHECK(!window.close() && setup.question->isVisible());
    button(*setup.question, "Stop and close")->click();
    CHECK(until([&] { return !window.isVisible(); }));
    CHECK(setup.saved().lastSync == oldSync);
}

// The question from the device stays the only one.
void partnershipFirst() {
    Setup setup(Mode::activeSync);
    setup.open();
    button(*setup.window, "Connect")->click();
    MobileSimulator mobile(19990);
    CHECK(until([&] { return QApplication::activeModalWidget(); }));
    auto* partnership = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    CHECK(partnership && partnership->text() == "Set up a partnership with this handheld?");
    CHECK(!setup.window->close() && !setup.question->isVisible() && partnership->isVisible());
    button(*partnership, "Connect as guest")->click();
    CHECK(until([&] { return button(*setup.window, "Connect")->isVisible(); }));
    CHECK(setup.saved().lastSync > oldSync && setup.window->close());
}

// The write being sent finishes and is recorded. The one after it is left for the next sync.
void closeDuringDesktopSync() {
    Setup setup;
    Server server;
    for (const QByteArray name : {"One", "Two"}) server.put("/book/" + name + ".vcf", card(name, name));
    const auto dav = makeDavProvider(server.url(), {}, {});
    Source source;
    QList<Collection> books;
    CHECK(dav->collections(source.account, books).status == Status::ok && books.size() == 1);
    source.provider = "dav";
    source.collection = books[0];
    source.settings = {{"endpoint", server.url().toString()}, {"username", ""}};
    CHECK(storeSource(setup.profile, PimKind::contacts, source).status == Status::ok);
    const auto apply = [&] {
        Preview shown;
        Outcome outcome;
        CHECK(previewSync(setup.profile, source, *dav, false, shown).status == Status::ok && shown.conflicts.isEmpty());
        CHECK(applySync(setup.profile, source, *dav, false, shown.ticket, outcome).status == Status::ok);
        return outcome.completed;
    };
    CHECK(apply() == 2 && server.writes.isEmpty());
    std::string error;
    for (auto record : setup.store.PimRecords(PimKind::contacts)) {
        record.fields["note"] = "Edited";
        CHECK(setup.store.SavePimRecord(record, error));
    }

    setup.open();
    auto& window = *setup.window;
    setup.showPage(2);
    server.hold = true;
    QTimer answer;
    QObject::connect(&answer, &QTimer::timeout, &window, [&] {
        if (auto* dialog = QApplication::activeModalWidget(); dialog && dialog->windowTitle() == "Preview desktop sync")
            QMetaObject::invokeMethod(button(*dialog, "Sync desktop changes"), &QPushButton::click, Qt::QueuedConnection);
    });
    answer.start(10);
    button(window, "Preview desktop sync…")->click();
    CHECK(until([&] { return server.holding(); }));
    answer.stop();
    CHECK(!window.close() && setup.question->isVisible());
    button(*setup.question, "Stop and close")->click();
    int ticks = 0;
    QTimer beat;
    QObject::connect(&beat, &QTimer::timeout, &window, [&] { ++ticks; });
    beat.start(10);
    CHECK(!until([&] { return !window.isVisible(); }, 600) && ticks > 20);
    CHECK(shows(window, "Stopping the sync…") && !window.close() && !setup.question->isVisible());
    server.release();
    CHECK(until([&] { return !window.isVisible(); }) && server.writes.size() == 1);
    setup.window.reset();
    CHECK(apply() == 1 && server.writes.size() == 2 && apply() == 0);
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    partialSync();
    closeWithoutSync();
    closeDuringHotSync();
    partnershipFirst();
    closeDuringDesktopSync();
    return 0;
}
