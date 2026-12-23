#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QInputDialog>
#include <QLabel>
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
    server.deny = false;
    start->click();
    CHECK(until([&] { return start->isEnabled(); }) && asked == 3);
    start->click();
    CHECK(until([&] { return start->isEnabled(); }) && asked == 3);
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
        CHECK(!button(page, "Use source")->isEnabled() && !page.findChild<QComboBox*>("pimProvider")->isEnabled());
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
    button(page, "Load collections")->click();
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
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    password();
    lockedProfile();
    profileSwitchedWhileBusy();
    largeDeletion();
    return 0;
}
