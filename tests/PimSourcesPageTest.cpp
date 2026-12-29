#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QTableWidget>
#include <QRadioButton>
#include "pim/FieldComparison.h"
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QInputDialog>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>

#include "DavServer.h"
#include "pim/PimSourcesPage.h"
#include "pim/dav/DavProvider.h"
#include "sync/SyncStore.h"

using namespace frondly::pim;
using frondSync::PimKind;

namespace {

bool until(const std::function<bool()>& done) {
    QElapsedTimer time;
    time.start();
    while (!done() && time.elapsed() < 10000) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return done();
}

QPushButton* button(QWidget& parent, const QString& text) {
    for (auto* found : parent.findChildren<QPushButton*>())
        if (found->text() == text) return found;
    CHECK(!"button");
    return nullptr;
}

bool shows(QWidget& page, const QString& text) {
    for (auto* label : page.findChildren<QLabel*>())
        if (label->text().contains(text)) return true;
    return false;
}

struct Setup {
    Setup() {
        std::string error;
        CHECK(root.isValid() && library.Open(root.path().toStdString(), error) && library.CreateProfile("Home", info, error));
        CHECK(local.Open(library.ProfilePath(info), error));
        profile = {root.path(), info.id, {}};
    }

    // Links every card on the server.
    void link(Server& server, const QString& username) {
        const auto dav = makeDavProvider(server.url(), username, "right");
        QList<Collection> books;
        CHECK(dav->collections(source.account, books).status == Status::ok && books.size() == 1);
        source.provider = "dav";
        source.collection = books[0];
        source.settings = {{"endpoint", server.url().toString()}, {"username", username}};
        CHECK(storeSource(profile, PimKind::contacts, source).status == Status::ok);
        Preview shown;
        Outcome outcome;
        CHECK(previewSync(profile, source, *dav, false, shown).status == Status::ok);
        CHECK(applySync(profile, source, *dav, false, shown.ticket, outcome).status == Status::ok);
    }
    size_t count() { return local.PimRecords(PimKind::contacts).size(); }

    QTemporaryDir root;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo info;
    frondSync::SyncProfile local;
    Profile profile;
    Source source;
};

// Every try asks for the password again until the server takes it.
void password() {
    Server server;
    Setup setup;
    server.put("/book/a.vcf", card("a", "One"));
    setup.link(server, "dan");
    SourcesPage page;
    page.setProfile(setup.profile, "Home");
    int asked = 0;
    QTimer answer;
    QObject::connect(&answer, &QTimer::timeout, &page, [&] {
        if (auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
            ++asked;
            dialog->setTextValue("wrong");
            dialog->accept();
        }
    });
    answer.start(10);
    auto* start = button(page, "Preview desktop sync…");
    server.deny = true;
    for (int tries = 1; tries <= 2; ++tries) {
        start->click();
        CHECK(until([&] { return start->isEnabled(); }) && asked == tries && shows(page, "denied access"));
    }
    auto* accounts = page.findChild<QTableWidget*>("pimAccounts");
    CHECK(accounts->item(0, 4)->text() == "Sign in again");
    server.deny = false;
    start->click();
    CHECK(until([&] { return start->isEnabled(); }) && asked == 3);
    start->click();
    CHECK(until([&] { return start->isEnabled(); }) && asked == 3);
    auto* reconnect = button(page, "Reconnect saved source…");
    server.down = true;
    reconnect->click();
    CHECK(until([&] { return reconnect->isEnabled(); }) && asked == 4);
    CHECK(setup.count() == 1 && server.writes.isEmpty());
    server.down = false;
    reconnect->click();
    CHECK(until([&] { return reconnect->isEnabled(); }) && asked == 5);
    CHECK(shows(page, "To Frondly 0") && shows(page, "Link 0") && server.writes.isEmpty());
    auto dav = makeDavProvider(server.url(), "dan", "right");
    Preview shown;
    CHECK(previewSync(setup.profile, setup.source, *dav, false, shown).status == Status::ok);
    CHECK(shown.linked == 1 && !shown.hasChanges() && shown.conflicts.isEmpty());
}

void chooseCollection() {
    Setup setup;
    Server server;
    const auto book = [](QByteArray name, QByteArray permissions) {
        return "<d:response><d:href>/book/" + name + "/</d:href><d:propstat><d:prop>"
            "<d:displayname>Family</d:displayname><d:resourcetype><d:collection/><a:addressbook/></d:resourcetype>"
            "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>" + permissions + "</d:response>";
    };
    server.listings["/book/"] = "<d:multistatus xmlns:d=\"DAV:\" xmlns:a=\"urn:ietf:params:xml:ns:carddav\">" +
        book("mine", {}) + book("shared", "<d:propstat><d:prop><d:current-user-privilege-set/></d:prop>"
            "<d:status>HTTP/1.1 403 Forbidden</d:status></d:propstat>") + "</d:multistatus>";
    SourcesPage page;
    page.setProfile(setup.profile, "Home");
    auto* providers = page.findChild<QComboBox*>("pimProvider");
    providers->setCurrentIndex(providers->findData("dav"));
    page.findChild<QLineEdit*>("pimEndpoint")->setText(server.url().toString());
    button(page, "Test and load collections")->click();
    auto* books = page.findChild<QComboBox*>("pimCollection");
    CHECK(until([&] { return books->isEnabled(); }) && books->count() == 2);
    CHECK(books->itemText(0).contains("/mine/") && books->itemText(1).contains("/shared/"));
    books->setCurrentIndex(1);
    button(page, "Save source")->click();
    std::optional<Source> selected;
    CHECK(readSource(setup.profile, PimKind::contacts, selected).status == Status::ok);
    auto* rows = page.findChild<QTableWidget*>("pimAccounts");
    CHECK(rows && rows->rowCount() == 4 && rows->item(0, 4)->text() == "Read-only");
    rows->setCurrentCell(2, 0);
    CHECK(page.findChild<QComboBox*>("pimKind")->currentText() == "Tasks");
    auto* compare = fieldComparison(&page, "Local", "DAV", "Name: Ann\nCity: Ottawa", "Name: Ann\nCity: Regina");
    CHECK(compare->rowCount() == 2 && compare->item(1, 2)->text() == "Regina");
    CHECK(compare->item(1, 1)->font().bold() && !compare->item(0, 1)->font().bold());
    compareFields(compare, "Memo: Trip\nA: one\nB: two", "Memo: Trip\nB: two\nA: one");
    CHECK(compare->item(1,1)->text()=="A: one" && compare->item(1,2)->text()=="B: two");
    CHECK(selected && selected->collection.id.endsWith("/shared/") && !selected->collection.writable &&
          !selected->collection.deletable);
}

void lockedProfile() {
    Server server;
    Setup setup;
    setup.link(server, {});
    SourcesPage page;
    {
        std::string error;
        frondSync::ProfileSyncLock lock;
        CHECK(lock.Acquire(setup.library.Root(), setup.info.id, error));
        page.setProfile(setup.profile, "Home");
        CHECK(!shows(page, "Frondly local profile") && shows(page, "Unavailable"));
        CHECK(!button(page, "Save source")->isEnabled() && !page.findChild<QComboBox*>("pimProvider")->isEnabled());
    }
    page.setProfile(setup.profile, "Home");
    CHECK(shows(page, "CardDAV and CalDAV / ") && !shows(page, "Unavailable"));
    CHECK(button(page, "Preview desktop sync…")->isEnabled());
    SourcesPage empty;
    empty.setProfile({setup.root.path(), 0, {}}, {});
    CHECK(shows(empty, "Choose a sync profile in Personal data."));
}

// Leaving the profile and coming back while records are read must not leave the page unavailable.
void profileSwitchedWhileBusy() {
    Server server;
    Setup setup;
    setup.link(server, {});
    SourcesPage page;
    page.setProfile(setup.profile, "Home");
    button(page, "Test and load collections")->click();
    CHECK(page.busy());
    page.setProfile({setup.root.path(), 0, {}}, {});
    page.setProfile(setup.profile, "Home");
    CHECK(shows(page, "Unavailable"));
    CHECK(until([&] { return !page.busy(); }));
    CHECK(!shows(page, "Unavailable") && button(page, "Preview desktop sync…")->isEnabled());
}

void largeDeletion() {
    Server server;
    for (const QByteArray name : {"One", "Two", "Three"}) server.put("/book/" + name + ".vcf", card(name, name));
    Setup setup;
    setup.link(server, {});
    CHECK(setup.count() == 3);
    server.stored.clear();
    SourcesPage page;
    page.setProfile(setup.profile, "Home");
    QString choice;
    int questions = 0;
    QTimer answer;
    QObject::connect(&answer, &QTimer::timeout, &page, [&] {
        auto* top = QApplication::activeModalWidget();
        if (auto* question = qobject_cast<QMessageBox*>(top)) {
            ++questions;
            CHECK(question->text() == "The desktop list is empty. Delete 3 of 3 linked records in Frondly?");
            CHECK(question->defaultButton() && question->defaultButton()->text() == "Sync without deleting");
            if (!choice.isEmpty()) return button(*question, choice)->click();
            question->reject();
            // Cancel goes back to the preview.
            QTimer::singleShot(0, &page, [] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                CHECK(dialog && dialog->windowTitle() == "Preview desktop sync");
                dialog->reject();
            });
        } else if (top) {
            for (auto* radio : top->findChildren<QRadioButton*>())
                if (radio->text() == "Conflicts") radio->click();
            CHECK(button(*top, "Sync all desktop changes"));
            for (auto* radio : top->findChildren<QRadioButton*>())
                if (radio->text() == "All") radio->click();
            // Queued, as the timer can't fire again while its slot waits in the next dialog.
            QMetaObject::invokeMethod(button(*top, "Sync desktop changes"), &QPushButton::click, Qt::QueuedConnection);
        }
    });
    answer.start(10);
    auto* start = button(page, "Preview desktop sync…");
    const auto run = [&](const QString& next) {
        choice = next;
        questions = 0;
        page.findChild<QCheckBox*>()->setChecked(true);
        start->click();
        CHECK(shows(page, "Reading desktop records…"));
        CHECK(until([&] { return questions && start->isEnabled() && !QApplication::activeModalWidget(); }) && questions == 1);
    };
    run({});
    CHECK(setup.count() == 3);
    run("Sync without deleting");
    CHECK(setup.count() == 3 && shows(page, "Records kept instead of deleted: 3."));
    run("Delete records");
    CHECK(setup.count() == 0 && shows(page, "Completed 3 changes."));
    CHECK(page.findChild<QTableWidget*>("pimAccounts")->item(0, 3)->text() != "—");
}

}  // namespace

int main(int argc, char** argv) {
    QTemporaryDir config;
    CHECK(config.isValid());
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(config.path()));
    QApplication app(argc, argv);
    chooseCollection();
    password();
    lockedProfile();
    profileSwitchedWhileBusy();
    largeDeletion();
    return 0;
}
