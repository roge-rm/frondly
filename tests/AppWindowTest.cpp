#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTabBar>
#include <QTableWidget>
#include <QTimer>
#include <QWindow>

#include <algorithm>
#include <memory>

#include "AppWindow.h"
#include "DavServer.h"
#include "MobileSimulator.h"
#include "PalmSimulator.h"
#ifdef FRONDLY_POCKET_PC
#include "PocketPcSimulator.h"
#endif
#ifdef FRONDLY_PALM_USB
#include "UsbCable.h"
#endif
#include "onenote/OneNoteSync.h"
#include "sync/PocketOutlookRecord.h"
#include "pim/PimDesktopSync.h"
#include "pim/dav/DavProvider.h"
#include "sync/SyncManager.h"

using namespace frondly::pim;
using frondSync::PimKind;
using Mode = DeviceConnection::Mode;

namespace {

const QHostAddress local(QStringLiteral("127.0.0.1"));
const auto oldSync = QDateTime::fromString("2026-01-02T03:04:05Z", Qt::ISODate);

bool until(const std::function<bool()>& done, int timeoutMs = 30000) {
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
        device.sendMemos = mode == Mode::pocketPc;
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
    uint32_t modification = 0;
    const auto sync = [&](bool locked) {
        button(window, "Listen for HotSync")->click();
        NetworkPalm palm;
        if (locked) palm.locked = {"MemoDB"};
        else palm.databases = {"MemoDB"};
        palm.modification = ++modification;
        CHECK(until([&] { return button(window, "Listen for HotSync")->isVisible(); }) && palm.ended);
    };
    sync(true);
    CHECK(shows(window, "Synced.") && !shows(window, "Partly synced"));
    sync(false);
    CHECK(shows(window, "Synced. 1 database backed up."));
    sync(true);
    CHECK(shows(window, "Partly synced. Not backed up: MemoDB."));
    // The records were synced, so only the message tells about the backup.
    CHECK(setup.saved().lastSync > oldSync && setup.saved().handheld.name == "Dan");
    sync(false);
    CHECK(!shows(window, "Partly synced"));
}

// Backups and the Sync log can be read while the profile is in use, before and during a sync.
void readWhileListening() {
    Setup setup;
    frondSync::PalmDb database;
    database.name = "SavedDB";
    frondSync::Bytes file;
    std::string error;
    CHECK(database.Write(file, &error) && setup.store.StoreBackup("palm:00001234:Dan", database, file, error));
    setup.store.Log("palm:00001234:Dan", "Not backed up SavedDB");
    setup.open();
    auto& window = *setup.window;
    QTabBar* tabs{};
    for (auto* found : window.findChildren<QTabBar*>("sectionTabs"))
        if (found->accessibleName() == "Device sections") tabs = found;
    CHECK(tabs && tabs->count() == 4);
    const auto tab = [&](const QString& name) {
        for (int i = 0; i < tabs->count(); ++i)
            if (tabs->tabText(i) == name) return i;
        CHECK(!"tab");
        return -1;
    };
    const auto shown = [&](const char* name) {
        for (auto* found : window.findChildren<QWidget*>(name))
            if (found->isVisible()) return found;
        CHECK(!"shown");
        return static_cast<QWidget*>(nullptr);
    };
    const auto rows = [&](const char* name) { return qobject_cast<QTableWidget*>(shown(name))->rowCount(); };
    const auto check = [&](int logged) {
        CHECK(tabs->isTabEnabled(tab("Backups")) && tabs->isTabEnabled(tab("Sync log")) && !tabs->isTabEnabled(tab("Apps")));
        tabs->setCurrentIndex(tab("Backups"));
        CHECK(rows("syncBackups") == 1 && !shown("backupRestore")->isEnabled());
        auto* device = qobject_cast<QComboBox*>(shown("syncBackupDevice"));
        device->setCurrentIndex(-1);
        device->setCurrentIndex(0);
        CHECK(rows("syncBackups") == 1 && !shown("backupRestore")->isEnabled());
        qobject_cast<QTableWidget*>(shown("syncBackups"))->selectRow(0);
        CHECK(shown("backupExport")->isEnabled());
        tabs->setCurrentIndex(tab("Sync log"));
        CHECK(rows("syncLog") == logged);
    };
    tabs->setCurrentIndex(tab("Backups"));
    CHECK(shown("backupRestore")->isEnabled());
    button(window, "Listen for HotSync")->click();
    CHECK(tabs->currentIndex() == 0 && shows(window, "Press HotSync on the handheld"));
    check(1);
    {
        NetworkPalm palm;
        palm.holdAt = frondSync::dlpReadDBList;
        CHECK(until([&] { return palm.held; }));
        check(2);
        tabs->setCurrentIndex(tab("Backups"));
        button(window, "Disconnect")->click();
        CHECK(until([&] { return button(window, "Listen for HotSync")->isVisible(); }));
    }
    CHECK(tabs->currentIndex() == tab("Backups") && shown("backupRestore")->isEnabled() && tabs->isTabEnabled(tab("Apps")));
    CHECK(window.close());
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

#ifdef FRONDLY_PALM_USB
void usbCable() {
    Setup setup(Mode::palmUsb);
    setup.open();
    auto& window = *setup.window;
    CHECK(shows(window, "USB cable  ·  Home") && !shows(window, "USB cable ("));
    button(window, "Listen for HotSync")->click();
    CHECK(shows(window, "Press HotSync on the handheld"));
    button(window, "Disconnect")->click();
    CHECK(until([&] { return button(window, "Listen for HotSync")->isVisible(); }));
    CHECK(window.close());
}

// A port that can't be opened doesn't keep a sync on the other one from being shown and remembered.
void usbShutPort() {
    Setup setup(Mode::palmUsb);
    setup.open();
    auto& window = *setup.window;
    UsbCable before(1), cable(1);
    auto* plugged = &before;
    window.setUsbPorts([&] {
        if (!plugged) return QList<PalmUsbPort>{};
        return plugged->list() << PalmUsbPort{plugged->device, 1, "/nonexistent/ttyUSB1"};
    });
    button(window, "Listen for HotSync")->click();
    CHECK(until([&] { return shows(window, "Could not open /nonexistent/ttyUSB1"); }));
    plugged = nullptr;
    CHECK(until([&] { return shows(window, "Press HotSync on the handheld"); }));
    plugged = &cable;
    CHECK(until([&] { return shows(window, "Could not open /nonexistent/ttyUSB1"); }));

    PalmSimulator palm(0x1234, "Dan", false);
    const int master = cable.ports[0].master;
    palm.send = [&](const QByteArray& bytes) { CHECK(write(master, bytes.data(), size_t(bytes.size())) == bytes.size()); };
    palm.start();
    CHECK(until([&] {
        char chunk[4096];
        const auto count = read(master, chunk, sizeof(chunk));
        if (count > 0) palm.receive({chunk, qsizetype(count)});
        return shows(window, "Synced.");
    }));
    CHECK(!shows(window, "Could not open") && setup.saved().lastSync > oldSync && setup.saved().handheld.name == "Dan");
    button(window, "Disconnect")->click();
    CHECK(until([&] { return button(window, "Listen for HotSync")->isVisible(); }) && window.close());
}
#endif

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

// Names the handheld's folder once the profile has used it.
void filesFolder() {
    const auto showFiles = [](QWidget& window) {
        for (auto* tabs : window.findChildren<QTabBar*>())
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->isVisible() && tabs->tabText(i) == "Files") return tabs->setCurrentIndex(i);
        CHECK(!"tab");
    };
    for (const bool before : {false, true}) {
        Setup setup(Mode::activeSync);
        const std::string guid = "abababababababababababababababab";  // the simulator's
        CHECK(!frondSync::ActiveSyncFilesFolder(setup.library.ProfilePath(setup.info), true).empty());
        // As a profile that synced files before Frond asked for the folder has it.
        if (before) {
            auto device = setup.saved();
            device.handheld = {QString::fromStdString("winmo:" + guid), "Sam"};
            CHECK(changeDevices(setup.folder.path(), device, DeviceChange::rememberSync));
            CHECK(setup.store.SetDeviceValue("winmo:" + guid + ":" + guid, "activesync-files-v1", ""));
        }
        setup.open();
        auto& window = *setup.window;
        showFiles(window);
        CHECK(shows(window, before ? "The Home folder syncs with \\My Documents\\Frond Sync on Handheld."
                                   : "The Home folder syncs with Frond Sync in the documents folder on Handheld."));
        button(window, "Connect")->click();
        MobileSimulator mobile(19990);
        mobile.documents = "\\Mes documents";
        CHECK(until([&] { return QApplication::activeModalWidget(); }));
        button(*QApplication::activeModalWidget(), "Connect as guest")->click();
        CHECK(until([&] { return button(window, "Connect")->isVisible(); }) && mobile.lists == 1);
        showFiles(window);
        CHECK(shows(window, before ? "syncs with \\My Documents\\Frond Sync on Handheld."
                                   : "syncs with \\Mes documents\\Frond Sync on Handheld."));
        CHECK(window.close());
    }
}

#ifdef FRONDLY_POCKET_PC
// An older Pocket PC on a USB cable has files, apps, contacts, calendar, tasks and memos.
void olderPocketPc() {
    PocketPcSimulator device;
    Setup setup(Mode::pocketPc);
    setup.open();
    auto& window = *setup.window;
    window.setPocketPcOpen(device.opener());
    QStringList tabs;
    for (auto* found : window.findChildren<QTabBar*>("sectionTabs"))
        if (found->accessibleName() == "Device sections")
            for (int i = 0; i < found->count(); ++i)
                if (found->isTabVisible(i)) tabs << found->tabText(i);
    CHECK(tabs.contains("Files") && tabs.contains("Apps") && !tabs.contains("Backups"));
    for (const int page : {1, 2}) {
        setup.showPage(page);
        CHECK(!shows(window, "doesn't sync"));
    }
    setup.showPage(0);

    device.refuse990 = true;
    button(window, "Connect")->click();
    CHECK(until([&] { return shows(window, "Handheld isn't ready to sync yet."); }));
    device.refuse990 = false;
    const auto question = [&] {
        for (auto* box : window.findChildren<QMessageBox*>())
            if (box->isVisible()) return box;
        return static_cast<QMessageBox*>(nullptr);
    };
    CHECK(until([&] { return question(); }));
    CHECK(question()->windowTitle() == "New handheld" && question()->text().startsWith("“Sam (Made Up 1000)” connected for the first time.") &&
          question()->text().contains("Its records sync"));
    button(*question(), "Use this handheld")->click();
    CHECK(until([&] { return question() && question()->windowTitle() == "ActiveSync partnership"; }) && !device.changes);
    button(*question(), "Connect as guest")->click();
    CHECK(until([&] { return button(window, "Connect")->isVisible(); }) && device.storedRegistry().isEmpty());
    CHECK(shows(window, "No CABs queued.") && setup.saved().handheld.name == "Sam" && setup.saved().lastSync > oldSync);
    CHECK(setup.saved().handheld.model == "Made Up 1000");
    CHECK(setup.saved().sendMemos && frondSync::SyncManager::Get().Options().sendMemos == true);

    // With a partnership its contacts are on their page, and what was left out is told whole.
    frondSync::PimRecord large, contact;
    large.kind = contact.kind = PimKind::contacts;
    large.fields = {{"lastName", "Large"}, {"note", std::string(70000, 'x')}};
    contact.fields = {{"lastName", "Côté"}, {"firstName", "René"}};
    std::string error;
    CHECK(setup.store.SavePimRecord(large, error));
    frondSync::RraRecord record;
    frondSync::EditRraContact(record, contact);
    const auto bytes = frondSync::EncodeRraRecord(record);
    device.addRecord(PocketPcSimulator::contacts, {reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size())});
    button(window, "Connect")->click();
    CHECK(until([&] { return question() && question()->windowTitle() == "ActiveSync partnership"; }));
    question()->button(QMessageBox::Yes)->click();
    CHECK(until([&] { return button(window, "Connect")->isVisible(); }));
    CHECK(shows(window, "Partly synced. Pocket Outlook synced: 0 to the device, 1 from it, 0 deleted, 1 skipped."));
    const auto cells = [&](const char* name) {
        QStringList found;
        for (const auto* table : window.findChildren<QTableWidget*>(name))
            for (int row = 0; table->isVisible() && row < table->rowCount(); ++row) found += table->item(row, 0)->text();
        return found;
    };
    for (auto* found : window.findChildren<QTabBar*>("sectionTabs"))
        for (int i = 0; i < found->count(); ++i)
            if (found->isVisible() && found->tabText(i) == "Sync log") found->setCurrentIndex(i);
    CHECK(cells("syncLog").filter("0 deleted, 1 skipped.").size() == 1);
    setup.showPage(1);
    CHECK(cells("syncRecords").filter("Côté").size() == 1);
    setup.showPage(0);

    // The saved one isn't asked about. The window closes once the handheld has hung up.
    device.refuse990 = true;
    button(window, "Connect")->click();
    CHECK(until([&] { return shows(window, "Handheld isn't ready to sync yet."); }) && !question());
    window.close();
    if (setup.question->isVisible()) button(*setup.question, "Stop and close")->click();
    CHECK(until([&] { return !window.isVisible(); }) && device.hangUps == 3);
}

// Windows Mobile on a USB cable has no address, and syncs records like over IP. The simulator is an older handheld,
// so its session and link stand in.
void windowsMobileCable() {
    PocketPcSimulator device;
    Setup setup(Mode::windowsMobileUsb);
    setup.open();
    auto& window = *setup.window;
    CHECK(shows(window, "USB cable") && !shows(window, local.toString()));
    for (const int page : {1, 2}) {
        setup.showPage(page);
        CHECK(!shows(window, "doesn't sync"));
    }
    setup.showPage(0);
    auto kind = handheldKind(false);
    kind.greetingMs = 300;
    window.setHandheldKind(kind);
    window.setPocketPcOpen(device.opener());
    device.silent = true;
    button(window, "Connect")->click();
    CHECK(shows(window, "Connecting to Handheld…"));
    CHECK(until([&] { return button(window, "Connect")->isVisible(); }) && shows(window, "Unplug the cable, plug it back in and connect again."));
    device.silent = false;
    button(window, "Connect")->click();
    const auto question = [&] {
        for (auto* box : window.findChildren<QMessageBox*>())
            if (box->isVisible()) return box;
        return static_cast<QMessageBox*>(nullptr);
    };
    CHECK(until([&] { return question(); }) && question()->windowTitle() == "New handheld" && question()->text().contains("Its records sync"));
    button(*question(), "Use this handheld")->click();
    CHECK(until([&] { return question() && question()->windowTitle() == "ActiveSync partnership"; }));
    button(*question(), "Connect as guest")->click();
    CHECK(until([&] { return button(window, "Connect")->isVisible(); }) && setup.saved().handheld.name == "Sam");
    CHECK(setup.saved().mode == Mode::windowsMobileUsb && setup.saved().lastSync > oldSync && window.close());
}

// Asked again after a wrong one, cancelled, and closed with the connection.
void passwordQuestion() {
    PocketPcSimulator device;
    device.setPassword("secret");
    Setup setup(Mode::pocketPc);
    setup.open();
    auto& window = *setup.window;
    window.setPocketPcOpen(device.opener());
    auto* question = window.findChild<QDialog*>("passwordQuestion");
    CHECK(question && !question->isVisible());
    auto* field = question->findChild<QLineEdit*>();
    auto* buttons = question->findChild<QDialogButtonBox*>();
    auto* ok = buttons->button(QDialogButtonBox::Ok);
    const auto connect = [&] {
        button(window, "Connect")->click();
        CHECK(until([&] { return question->isVisible(); }));
        CHECK(field->text().isEmpty() && !ok->isEnabled());
    };
    const auto ended = [&] { return button(window, "Connect")->isVisible(); };

    connect();
    // Disconnect and closing the window still work.
    CHECK(!question->isModal() && !QApplication::activeModalWidget() && question->focusWidget() == field);
    CHECK(field->echoMode() == QLineEdit::Password && field->maxLength() == 255);
    CHECK(shows(*question, "Enter the password for “Sam”.") && shows(window, "Waiting for your answer"));
    field->setText("wrong");
    {
        // A dialog that opens over it doesn't block it or empty the field.
        QDialog over(&window);
        const auto belongsTo = [&](QWidget& owner) { return question->isVisible() && question->windowHandle()->transientParent() == owner.windowHandle(); };
        over.open();
        CHECK(until([&] { return belongsTo(over); }));
        over.close();
        CHECK(until([&] { return belongsTo(window); }) && field->text() == "wrong" && question->focusWidget() == field);
    }
    CHECK(ok->isEnabled());
    ok->click();
    CHECK(until([&] { return shows(*question, "That password was wrong."); }));
    CHECK(field->text().isEmpty() && !ok->isEnabled() && device.wrongPasswords == 1);
    buttons->button(QDialogButtonBox::Cancel)->click();
    CHECK(until(ended) && shows(window, "Cancelled") && !shows(window, "wasn't entered") && device.greetings == 1);
    setup.showPage(1);
    CHECK(!shows(window, "Cancelled"));
    setup.showPage(0);

    // The handheld goes, Disconnect is clicked, or the window closes.
    connect();
    field->setText("half");
    device.unplug();
    CHECK(until([&] { return !question->isVisible(); }) && field->text().isEmpty());
    CHECK(until(ended) && shows(window, "disconnected"));
    connect();
    button(window, "Disconnect")->click();
    CHECK(!question->isVisible() && until(ended));
    connect();
    window.close();
    CHECK(!question->isVisible() && until([&] { return !window.isVisible(); }));
    CHECK(!device.rightPasswords);
}
#endif

// Over IP. Windows Mobile 5 has its password asked for here, and Windows Mobile 6 on its own screen.
void lockedWindowsMobile() {
    Setup setup(Mode::activeSync);
    setup.open();
    auto& window = *setup.window;
    auto* question = window.findChild<QDialog*>("passwordQuestion");
    auto* message = window.findChild<QMessageBox*>("unlockMessage");
    CHECK(question && message && !message->isVisible());
    const auto ended = [&] { return button(window, "Connect")->isVisible(); };
    const auto connect = [&](uint32_t lockState) {
        button(window, "Connect")->click();
        auto mobile = std::make_unique<MobileSimulator>(19990);
        mobile->lockState = lockState;
        mobile->password = "secret";
        CHECK(until([&] { return lockState == UINT32_MAX ? message->isVisible() : question->isVisible(); }));
        return mobile;
    };
    const auto connectAsGuest = [&] {
        CHECK(until([&] { return QApplication::activeModalWidget(); }) && !message->isVisible() && !question->isVisible());
        button(*QApplication::activeModalWidget(), "Connect as guest")->click();
        CHECK(until(ended) && shows(window, "No CABs queued."));
    };
    {
        const auto mobile = connect(0x5a);
        CHECK(shows(*question, "Enter the password for “Sam”.") && shows(window, "Waiting for your answer"));
        mobile->muteReply = true;
        question->findChild<QLineEdit*>()->setText("secret");
        question->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        CHECK(until([&] { return shows(window, "Waiting for the handheld to check the password…"); }) && !question->isVisible());
        QTcpSocket fresh;
        fresh.connectToHost(local, 19990);
        CHECK(until(ended) && shows(window, "The handheld disconnected."));
    }
    {
        const auto mobile = connect(0x5a);
        question->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel)->click();
        CHECK(until(ended) && shows(window, "Cancelled") && !mobile->rightPasswords);
    }
    {
        const auto mobile = connect(UINT32_MAX);
        CHECK(message->text() == "Unlock the handheld to continue." && message->buttons().size() == 1 && !message->isModal());
        CHECK(until([&] { return shows(window, "Waiting for the handheld to be unlocked"); }) && !shows(window, "Syncing"));
        button(*message, message->button(QMessageBox::Cancel)->text())->click();
        CHECK(!message->isVisible() && until(ended) && shows(window, "Cancelled"));
    }
    {
        const auto mobile = connect(UINT32_MAX);
        button(window, "Disconnect")->click();
        CHECK(!message->isVisible() && until(ended));
    }
    const auto mobile = connect(UINT32_MAX);
    mobile->unlock();
    connectAsGuest();
    CHECK(window.close());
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

// A category too long for a Palm. An older Pocket PC takes it, and a Palm's profile leaves it on the desktop.
void sourceLimits() {
    const QByteArray category = "CATEGORIES:Longer than a Palm category\r\n";
    for (const auto mode : {Mode::pocketPc, Mode::palmNetwork}) for (const auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos}) {
        Setup setup(mode);
        Server server;
        server.calendar = kind != PimKind::contacts;
        const QByteArray item = kind == PimKind::tasks ? "VTODO" : kind == PimKind::memos ? "VJOURNAL" : "VEVENT";
        if (server.calendar)
            server.put("/book/One.ics", "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Made up//EN\r\nBEGIN:" + item +
                "\r\nUID:One\r\nDTSTAMP:20270101T000000Z\r\nSUMMARY:One\r\n" + (kind != PimKind::calendar ? "" : "DTSTART:20270115T100000\r\nDTEND:20270115T110000\r\n") +
                category + "END:" + item + "\r\nEND:VCALENDAR\r\n");
        else server.put("/book/One.vcf", card("One", "One", category));
        const auto dav = makeDavProvider(server.url(), {}, {});
        Source source;
        QList<Collection> books;
        CHECK(dav->collections(source.account, books).status == Status::ok);
        const auto book = std::find_if(books.cbegin(), books.cend(), [&](const auto& each) { return each.kind == kind; });
        CHECK(book != books.cend());
        source.provider = "dav";
        source.collection = *book;
        source.settings = {{"endpoint", server.url().toString()}, {"username", ""}};
        CHECK(storeSource(setup.profile, kind, source).status == Status::ok);
        setup.open();
        setup.showPage(2);
        auto* kinds = setup.window->findChild<QComboBox*>("pimKind");
        kinds->setCurrentIndex(kinds->findData(int(kind)));
        CHECK(until([&] { return button(*setup.window, "Preview desktop sync…")->isEnabled(); }));
        QTimer answer;
        bool shown = false;
        QObject::connect(&answer, &QTimer::timeout, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog || dialog->windowTitle() != "Preview desktop sync") return;
            shown = true;
            auto* sync = button(*dialog, "Sync desktop changes");
            CHECK(sync->isEnabled() == (mode == Mode::pocketPc));
            if (sync->isEnabled()) QMetaObject::invokeMethod(sync, &QPushButton::click, Qt::QueuedConnection);
            else dialog->reject();
        });
        answer.start(10);
        button(*setup.window, "Preview desktop sync…")->click();
        const auto count = [&] { return setup.store.PimRecords(kind).size(); };
        CHECK(until([&] { return shown && (mode == Mode::palmNetwork || count() == 1); }));
        answer.stop();
        CHECK(until([&] { return button(*setup.window, "Preview desktop sync…")->isEnabled(); }));
        CHECK(count() == (mode == Mode::pocketPc) && setup.window->close());
    }
}

// Stands in for Wine and our helper, with one empty section.
void writeFakeWine(const QString& path) {
    const auto xml = [](const QByteArray& text) {
        return ("<?xml version=\"1.0\"?><one:" + text).replace("ID=", "xmlns:one=\"http://schemas.microsoft.com/office/onenote/2010/onenote\" ID=").toHex();
    };
    QFile script(path);
    CHECK(script.open(QIODevice::WriteOnly));
    // While there is a hold file, the hierarchy waits for it to go and then fails.
    script.write("#!/bin/sh\ndir=${0%/*}\necho 'frondly ready'\nwhile read -r op rest; do case $op in\n"
        "hierarchy) if [ -e \"$dir/hold\" ]; then : > \"$dir/held\"; n=0\n"
        "  while [ -e \"$dir/hold\" ] && [ $n -lt 600 ]; do sleep 0.05; n=$((n+1)); done\n"
        "  echo 'frondly error 80004005'; continue; fi\n"
        "  echo 'frondly ok " + xml("Notebook ID=\"n\" name=\"Notes\" path=\"C:\\Notes\"><one:Section ID=\"s\" name=\"Trips\"/></one:Notebook>") + "';;\n"
        "pages) echo 'frondly ok " + xml("Section ID=\"s\"/>") + "';;\n*) echo 'frondly error 80004005';;\nesac; done\n");
    CHECK(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
}

#ifdef FRONDLY_POCKET_PC
// Disconnect during a OneNote sync over a USB cable hangs up. The window can be closed while it does.
void oneNoteOnCable(const QString& wine) {
    const auto hold = wine + "/hold", held = wine + "/held";
    for (const bool closing : {false, true}) {
        PocketPcSimulator handheld;
        handheld.staysUp = closing;
        Setup setup(Mode::windowsMobileUsb);
        setup.open();
        auto& window = *setup.window;
        window.setHandheldKind(handheldKind(false));
        window.setPocketPcOpen(handheld.opener());
        auto* sync = button(window, "Sync notes");
        window.findChild<QLineEdit*>("oneNotePrefix")->setText(wine);
        window.findChild<QPushButton*>("oneNoteLoad")->click();
        CHECK(until([&] { return window.findChild<QComboBox*>("oneNoteSection")->count() == 1; }));
        button(window, "Connect")->click();
        const auto answer = [&](const QString& title, const QString& text) {
            QMessageBox* box = nullptr;
            CHECK(until([&] {
                for (auto* found : window.findChildren<QMessageBox*>())
                    if (found->isVisible() && found->windowTitle() == title) box = found;
                return box;
            }));
            button(*box, text)->click();
        };
        answer("New handheld", "Use this handheld");
        answer("ActiveSync partnership", "Connect as guest");
        CHECK(until([&] { return sync->isEnabled(); }));
        QFile::remove(held);
        QFile file(hold);
        CHECK(file.open(QIODevice::WriteOnly));
        sync->click();
        CHECK(until([&] { return QFile::exists(held); }) && !handheld.hangUps);
        auto* disconnect = button(window, "Disconnect");
        disconnect->click();
        CHECK(until([&] { return shows(window, "Disconnecting…"); }) && disconnect->isVisible() && !disconnect->isEnabled());
        CHECK(file.remove());
        if (closing) {
            CHECK(!window.close());
            if (setup.question->isVisible()) button(*setup.question, "Stop and close")->click();
            CHECK(until([&] { return !window.isVisible(); }));
            continue;
        }
        CHECK(until([&] { return button(window, "Connect")->isVisible(); }) && handheld.hangUps == 1);
        CHECK(!shows(window, "The handheld disconnected.") && window.close());
    }
}
#endif

// OneNote uses the link after the sync. Leaving in the middle finishes there first.
void oneNoteOnLink() {
    if (!oneNote::available()) return;
    QTemporaryDir wine;
    CHECK(QDir(wine.path()).mkdir("drive_c"));
    QFile registry(wine.filePath("system.reg"));
    CHECK(registry.open(QIODevice::WriteOnly));
    writeFakeWine(wine.filePath("wine"));
    const auto path = qgetenv("PATH");
    qputenv("PATH", QFile::encodeName(wine.path()) + ':' + path);

    {
        // Saved before there was a choice.
        QSettings().setValue("onenote/socket", "/run/rapi.sock");
        Setup setup;
        setup.open();
        setup.showPage(2);
        auto& window = *setup.window;
        CHECK(window.findChild<QComboBox*>("oneNoteDevice")->currentText() == "Frond emulator");
        CHECK(window.findChild<QLineEdit*>("oneNoteSocket")->text() == "/run/rapi.sock");
        CHECK(!window.findChild<QLineEdit*>("oneNoteSocket")->isHidden());
        QSettings().remove("onenote/socket");
    }
    const auto hold = [&] {
        QFile::remove(wine.filePath("held"));
        QFile file(wine.filePath("hold"));
        CHECK(file.open(QIODevice::WriteOnly));
    };
    const auto held = [&] { return QFile::exists(wine.filePath("held")); };
    const auto release = [&] { CHECK(QFile::remove(wine.filePath("hold"))); };
    enum { closeIdle, lostIdle, emulatorIdle, emulatorEarly, emulatorBusy, emulatorDisconnect, closeBusy, disconnectBusy,
           disconnectTwice, lost, lostReconnect };
    for (const int how : {closeIdle, lostIdle, emulatorIdle, emulatorEarly, emulatorBusy, emulatorDisconnect, closeBusy,
                          disconnectBusy, disconnectTwice, lost, lostReconnect}) {
        Setup setup(Mode::activeSync);
        setup.open();
        auto& window = *setup.window;
        auto* sync = button(window, "Sync notes");
        const auto status = [&] { return window.findChild<QLabel*>("oneNoteStatus")->text(); };
        window.findChild<QLineEdit*>("oneNotePrefix")->setText(wine.path());
        window.findChild<QPushButton*>("oneNoteLoad")->click();
        CHECK(until([&] { return window.findChild<QComboBox*>("oneNoteSection")->count() == 1; }) && !sync->isEnabled());
        const auto hint = [&](const QString& text) {
            for (auto* label : window.findChildren<QLabel*>()) if (label->text() == text) return true;
            return false;
        };
        CHECK(hint("Not connected. Connect it on the Devices page."));
        button(window, "Connect")->click();
        CHECK(hint("Waiting for the handheld to sync."));
        MobileSimulator mobile(19990);
        // The section is paired with this handheld.
        mobile.files["\\frondly-onenote-device.id"] = QByteArray(32, 'a');
        CHECK(until([&] { return QApplication::activeModalWidget(); }));
        auto* device = window.findChild<QComboBox*>("oneNoteDevice");
        const auto synced = [&] { return shows(window, "Windows Mobile connected. No CABs queued."); };
        const bool emulatorSync = how == emulatorBusy || how == emulatorDisconnect;
        if (how == emulatorEarly || emulatorSync) device->setCurrentText("Frond emulator");
        button(*QApplication::activeModalWidget(), "Connect as guest")->click();
        if (how == emulatorEarly) {
            // The page changed while the handheld was syncing.
            CHECK(until([&] { return button(window, "Connect")->isVisible(); }));
            CHECK(synced() && !shows(window, "disconnected") && setup.saved().lastSync > oldSync);
            device->setCurrentText("Connected handheld");
            CHECK(window.close());
            continue;
        }
        if (emulatorSync) {
            // The emulator sync starts before the handheld's link is kept.
            window.findChild<QLineEdit*>("oneNoteSocket")->setText(registry.fileName());
            hold();
            CHECK(sync->isEnabled());
            sync->click();
            setup.showPage(1);
            CHECK(until([&] { return held() && !shows(window, "Unavailable while"); }));
            setup.showPage(0);
            CHECK(button(window, "Disconnect")->isVisible());
            if (how == emulatorDisconnect) {
                button(window, "Disconnect")->click();
                CHECK(!button(window, "Connect")->isHidden() && !device->isEnabled());
            }
            release();
            CHECK(until([&] { return status().contains("OneNote could not hierarchy"); }));
            CHECK(until([&] { return !button(window, "Connect")->isHidden() && button(window, "Disconnect")->isHidden(); }));
            CHECK(until([&] { return mobile.rapi.state() == QAbstractSocket::UnconnectedState; }));
            CHECK(!shows(window, "The handheld disconnected."));
            device->setCurrentText("Connected handheld");
            CHECK(window.close());
            continue;
        }
        CHECK(until([&] { return sync->isEnabled(); }));
        CHECK(button(window, "Disconnect")->isVisible() && setup.saved().lastSync > oldSync);
        setup.showPage(1);
        CHECK(!shows(window, "Unavailable while"));
        setup.showPage(0);
        if (how == closeIdle) {
            CHECK(window.close() && !setup.question->isVisible());
            continue;
        }
        if (how == lostIdle || how == emulatorIdle) {
            CHECK(synced());
            setup.showPage(2);
            if (how == lostIdle) {
                mobile.rapi.abort();
                mobile.control.abort();
            } else {
                device->setCurrentText("Frond emulator");
            }
            CHECK(until([&] { return !button(window, "Connect")->isHidden() && button(window, "Disconnect")->isHidden(); }));
            CHECK(until([&] { return mobile.rapi.state() == QAbstractSocket::UnconnectedState; }));
            device->setCurrentText("Connected handheld");
            CHECK(!sync->isEnabled() && hint("Not connected. Connect it on the Devices page."));
            CHECK(shows(window, "Handheld: The handheld disconnected.") == (how == lostIdle));
            setup.showPage(0);
            CHECK(synced() && shows(window, "The handheld disconnected.") == (how == lostIdle));
            CHECK(window.close());
            continue;
        }
        if (how == lostReconnect) {
            // A new connection is made before the stopped sync has ended.
            hold();
            sync->click();
            CHECK(until(held));
            button(window, "Disconnect")->click();
            mobile.rapi.abort();
            mobile.control.abort();
            CHECK(until([&] { return !button(window, "Connect")->isHidden(); }));
            button(window, "Connect")->click();
            MobileSimulator again(19990);
            CHECK(!device->isEnabled());  // still syncing
            CHECK(until([&] { return status().contains("OneNote sync stopped."); }));
            CHECK(button(window, "Disconnect")->isVisible() && button(window, "Connect")->isHidden());
            release();
            // The new connection goes on to sync and keep its link.
            CHECK(until([&] { return QApplication::activeModalWidget(); }));
            button(*QApplication::activeModalWidget(), "Connect as guest")->click();
            CHECK(until([&] { return sync->isEnabled(); }));
            CHECK(window.close());
            continue;
        }
        sync->click();
        CHECK(until([&] { return !mobile.program.isEmpty(); }));
        const auto reply = mobile.program.chopped(4) + ".out";
        QElapsedTimer time;
        time.start();
        if (how == closeBusy) {
            CHECK(!window.close() && setup.question->isVisible());
            button(*setup.question, "Stop and close")->click();
        } else if (how == lost) {
            mobile.rapi.abort();
            mobile.control.abort();
        } else {
            button(window, "Disconnect")->click();
        }
        if (how == disconnectTwice) button(window, "Disconnect")->click();
        if (how == closeBusy || how == disconnectBusy) {
            // The link stays for the helper to finish.
            CHECK(!until([&] { return !button(window, "Disconnect")->isVisible(); }, 500));
            CHECK(how == closeBusy || shows(window, "Stopping the OneNote sync…"));
            mobile.files[reply] = "late";
        }
        CHECK(until([&] { return how == closeBusy ? !window.isVisible() : button(window, "Connect")->isVisible(); }));
        CHECK(until([&] { return status().contains(how == lost || how == disconnectTwice ? "The handheld disconnected." : "OneNote sync stopped."); }));
        CHECK(time.elapsed() < 4000);
        if (how == closeBusy || how == disconnectBusy) CHECK(mobile.files.keys() == QStringList{"\\frondly-onenote-device.id"});
        if (how != closeBusy) CHECK(!sync->isEnabled() && hint("Not connected. Connect it on the Devices page.") && window.close());
    }
#ifdef FRONDLY_POCKET_PC
    oneNoteOnCable(wine.path());
#endif
    QSettings().clear();
    qputenv("PATH", path);
}

// A CAB is only sent, and once. The row names the device that took it.
void appsQueue() {
    Setup setup(Mode::activeSync);
    std::string error;
    frondSync::InstallItem item, old;
    frondSync::Bytes cab(100);
    std::copy_n("MSCF", 4, cab.begin());
    // Sent before the device was noted.
    CHECK(setup.store.QueueInstall({}, "Old.cab", cab, old, error, "cab"));
    CHECK(setup.store.FinishInstall(old.id, true, "Sent to Windows Mobile installer"));
    CHECK(setup.store.QueueInstall({}, "New.cab", cab, item, error, "cab"));
    setup.open();
    auto& window = *setup.window;
    const auto rows = [&] {
        for (auto* tabs : window.findChildren<QTabBar*>())
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->isVisible() && tabs->tabText(i) == "Apps") tabs->setCurrentIndex(i);
        QStringList found;
        for (const auto* table : window.findChildren<QTableWidget*>("syncInstallQueue"))
            for (int row = 0; table->isVisible() && row < table->rowCount(); ++row)
                found += table->item(row, 0)->text() + '/' + table->item(row, 1)->text() + '/' + table->item(row, 2)->text();
        return found;
    };
    const QStringList before{"Old.cab/Not recorded/Sent", "New.cab/Next device to sync/Queued"};
    const QStringList after{"Old.cab/Not recorded/Sent", "New.cab/Handheld/Sent"};
    CHECK(rows() == before);
    for (int sync = 0; sync < 2; ++sync) {
        button(window, "Connect")->click();
        MobileSimulator mobile(19990);
        CHECK(until([&] { return QApplication::activeModalWidget(); }));
        button(*QApplication::activeModalWidget(), "Connect as guest")->click();
        CHECK(until([&] { return !button(window, "Connect")->isHidden(); }));
        CHECK(mobile.program == (sync ? "" : "\\Windows\\wceload.exe") && mobile.files.size() == !sync);
        CHECK(rows() == after);
    }
    CHECK(window.close());
}

}  // namespace

int main(int argc, char** argv) {
    // Away from the real settings.
    QTemporaryDir config;
    for (const auto* name : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR"}) qputenv(name, QFile::encodeName(config.path()));
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    partialSync();
    readWhileListening();
    closeWithoutSync();
#ifdef FRONDLY_PALM_USB
    usbCable();
    usbShutPort();
#endif
    closeDuringHotSync();
    partnershipFirst();
    filesFolder();
    lockedWindowsMobile();
#ifdef FRONDLY_POCKET_PC
    olderPocketPc();
    windowsMobileCable();
    passwordQuestion();
#endif
    closeDuringDesktopSync();
    sourceLimits();
    oneNoteOnLink();
    appsQueue();
    return 0;
}
