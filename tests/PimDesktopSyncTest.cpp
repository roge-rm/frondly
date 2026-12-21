#include <QCoreApplication>
#include <QMap>
#include <QTemporaryDir>

#include <algorithm>
#include <cstdlib>
#include <iostream>

#include "pim/PimDesktopSync.h"
#include "sync/SyncStore.h"

namespace {

using namespace frondly::pim;
using frondSync::PimKind;
using frondSync::PimRecord;

void check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void check(const Error& error) {
    if (error.status == Status::ok) return;
    std::cerr << error.message.toStdString() << '\n';
    std::exit(1);
}

PimRecord contact(const char* name, const char* value) {
    PimRecord record;
    record.kind = PimKind::contacts;
    record.fields = {{"firstName", name}, {"note", value}};
    return record;
}

class FakeProvider : public Provider {
 public:
    Error collections(QString& accountId, QList<Collection>& result) override {
        accountId = account;
        result = {book};
        return {};
    }

    Error snapshot(const Collection&, Snapshot& result) override {
        result.records = records.values();
        result.complete = complete;
        return {};
    }

    Error write(const Collection&, const WriteRequest& request, RemoteRecord& result) override {
        using Operation = WriteRequest::Operation;
        if (request.operation == Operation::create) {
            if (creates.contains(request.createKey)) {
                result = records.value(creates.value(request.createKey));
                return {};
            }
            if (request.createKey.isEmpty()) return {Status::failed, "Missing create key"};
            result = {"created-" + QString::number(++counter), "1", request.record};
            records.insert(result.id, result);
            creates.insert(request.createKey, result.id);
            ++writes;
            if (loseReply) {
                loseReply = false;
                return {Status::retryLater, "The reply was lost"};
            }
            return {};
        }
        if (!records.contains(request.id) || records.value(request.id).revision != request.expectedRevision)
            return {Status::conflict, "Wrong revision"};
        ++writes;
        if (request.operation == Operation::remove) {
            records.remove(request.id);
            result.id = request.id;
            return {};
        }
        result = {request.id, QString::number(request.expectedRevision.toInt() + 1), request.record};
        records.insert(result.id, result);
        return {};
    }

    QString account{"account-one"};
    Collection book{"book", "Test book", PimKind::contacts};
    QMap<QString, RemoteRecord> records;
    QMap<QString, QString> creates;
    int writes{};
    int counter{};
    bool complete{true};
    bool loseReply{};
};

Preview preview(const Profile& profile, const Source& source, FakeProvider& remote, bool deletions = false) {
    Preview result;
    check(previewSync(profile, source, remote, deletions, result));
    return result;
}

void apply(const Profile& profile, const Source& source, FakeProvider& remote, const Preview& shown,
           int count, bool deletions = false) {
    Outcome result;
    check(applySync(profile, source, remote, deletions, shown.ticket, result));
    check(result.completed == count, "Wrong completed change count");
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir root;
    check(root.isValid(), "Cannot start disposable PIM library");
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo info;
    std::string error;
    check(library.Open(root.path().toStdString(), error), "Open disposable library");
    check(library.CreateProfile("Test", info, error), "Create disposable profile");
    frondSync::SyncProfile local;
    check(local.Open(library.ProfilePath(info), error), "Open disposable profile");
    const Profile profile{root.path(), info.id};
    FakeProvider remote;
    const Source source{"test", remote.account, remote.book, {}};
    std::optional<Source> saved;
    check(readSource(profile, PimKind::contacts, saved));
    check(!saved, "Default must stay local-only");
    check(storeSource(profile, PimKind::contacts, source));
    check(readSource(profile, PimKind::contacts, saved));
    check(saved && saved->account == remote.account, "Source was not persisted");

    auto a = contact("Alice", "Identical");
    auto b = contact("Brigitte", "Frondly");
    check(local.SavePimRecord(a, error) && local.SavePimRecord(b, error), "Create Frondly contacts");
    remote.records.insert("a", {"a", "1", a});
    remote.records.insert("c", {"c", "1", contact("Cecilia", "Desktop")});
    auto first = preview(profile, source, remote);
    check(first.links == 1 && first.toFrondly == 1 && first.toDesktop == 1, "Wrong first preview");
    check(remote.writes == 0 && local.PimRecords(PimKind::contacts).size() == 2, "Preview made changes");
    remote.complete = false;
    Preview ignored;
    check(previewSync(profile, source, remote, false, ignored).status == Status::retryLater, "Partial list allowed");
    remote.complete = true;
    apply(profile, source, remote, first, 3);
    check(remote.writes == 1 && local.PimRecords(PimKind::contacts).size() == 3, "Wrong first sync data");
    check(!preview(profile, source, remote).hasChanges(), "Repeat sync duplicated a record");

    a.fields["note"] = "Edited locally";
    check(local.SavePimRecord(a, error), "Edit paired record");
    auto stale = preview(profile, source, remote);
    check(stale.toDesktop == 1, "Local edit not scheduled");
    remote.records["a"].record.fields["note"] = "Edited on desktop";
    remote.records["a"].revision = "2";
    Outcome result;
    check(applySync(profile, source, remote, false, stale.ticket, result).status == Status::conflict, "Stale preview applied");
    const auto both = preview(profile, source, remote);
    check(!both.hasChanges() && both.conflicts.size() == 1 && remote.writes == 1, "Two-sided edit overwritten");

    auto recover = contact("Quinn", "Lost reply");
    check(local.SavePimRecord(recover, error), "Create contact for lost reply");
    const auto beforeLost = preview(profile, source, remote);
    remote.loseReply = true;
    check(applySync(profile, source, remote, false, beforeLost.ticket, result).status == Status::retryLater,
          "Lost receipt not surfaced");
    const auto retry = preview(profile, source, remote);
    check(retry.toFrondly == 0 && retry.toDesktop == 1, "Retry tried to duplicate a pending record");
    apply(profile, source, remote, retry, 1);
    check(remote.writes == 2 && remote.records.size() == 4, "Retried creation was not idempotent");
    check(!preview(profile, source, remote).hasChanges(), "Recovered record did not settle");

    check(local.DeletePimRecord(b.id, b.revision, error), "Mark local contact deleted");
    check(preview(profile, source, remote).deletions == 0, "Unrequested deletion proposed");
    const auto deleting = preview(profile, source, remote, true);
    check(deleting.deletions == 1, "Opted-in deletion missing");
    apply(profile, source, remote, deleting, 1, true);
    check(remote.records.size() == 3, "Deletion did not reach the desktop");
    check(!preview(profile, source, remote, true).hasChanges(), "Deletion did not settle");

    remote.account = "other-account";
    check(previewSync(profile, source, remote, false, ignored).status == Status::conflict, "Wrong account accepted");
    remote.records.clear();
    const Source other{"test", remote.account, remote.book, {}};
    check(storeSource(profile, PimKind::contacts, other));
    check(!preview(profile, other, remote).hasChanges(), "Switching accounts exposed another account's contacts");

    frondSync::ProfileInfo handheldInfo;
    check(library.CreateProfile("Handheld range", handheldInfo, error), "Create disposable handheld range profile");
    const Profile unassigned{root.path(), handheldInfo.id};
    const Profile winmo{root.path(), handheldInfo.id, [](uint32_t) { return true; }};
    FakeProvider handheldRemote;
    const Source contacts{"test", handheldRemote.account, handheldRemote.book, {}};
    check(storeSource(unassigned, PimKind::contacts, contacts));
    auto longCategory = contact("Long category", "");
    longCategory.category = "More than fifteen characters";
    auto longNote = contact("Long note", "");
    longNote.fields["note"] = std::string(65536, 's');
    handheldRemote.records.insert("unicode", {"unicode", "1", contact("東京", "")});
    handheldRemote.records.insert("category", {"category", "1", longCategory});
    handheldRemote.records.insert("size", {"size", "1", longNote});
    const auto portable = preview(unassigned, contacts, handheldRemote);
    check(portable.palmSkipped == 3 && !portable.hasChanges(), "Unknown handheld profile admitted out-of-range records");
    check(preview(winmo, contacts, handheldRemote).toFrondly == 3, "Windows Mobile-only profile was restricted to Palm data");

    const std::string palmDevice = "palm:range-test";
    check(library.Assign(palmDevice, handheldInfo.id, error, "palm"), "Assign Palm profile");
    const auto mixed = preview(winmo, contacts, handheldRemote);
    check(mixed.palmSkipped == 3 && !mixed.hasChanges(), "Palm assignment did not override Windows Mobile config");
    frondSync::SyncProfile handheldLocal;
    check(handheldLocal.Open(library.ProfilePath(handheldInfo), error), "Open handheld range profile");
    frondSync::PalmDb palmBook;
    palmBook.name = "AddressDB";
    palmBook.appInfo.resize(276);
    for (int slot = 1; slot <= 15; ++slot) {
        const auto name = "Full " + std::to_string(slot);
        std::copy(name.begin(), name.end(), palmBook.appInfo.begin() + 2 + 16 * slot);
    }
    frondSync::Bytes backup;
    check(palmBook.Write(backup, &error) && handheldLocal.StoreBackup(palmDevice, palmBook, backup, error),
          "Store Palm book with 15 category names");
    auto newCategory = contact("New category", "");
    newCategory.category = "Overflow";
    handheldRemote.records.insert("full", {"full", "1", newCategory});
    newCategory.fields["firstName"] = "Room in existing category";
    newCategory.category = "Full 15";
    handheldRemote.records.insert("existing", {"existing", "1", newCategory});
    const auto categoryRoom = preview(winmo, contacts, handheldRemote);
    check(categoryRoom.palmSkipped == 4 && categoryRoom.toFrondly == 1, "Known Palm category capacity was ignored");
    apply(winmo, contacts, handheldRemote, categoryRoom, 1);
    check(handheldLocal.PimRecords(PimKind::contacts).size() == 1, "Unsupported Palm contacts were imported");

    handheldRemote.book.kind = PimKind::calendar;
    handheldRemote.records.clear();
    const Source calendar{"test", handheldRemote.account, handheldRemote.book, {}};
    check(storeSource(winmo, PimKind::calendar, calendar));
    PimRecord event;
    event.kind = PimKind::calendar;
    event.fields = {{"summary", "Future event"}, {"date", "2035-01-01"}};
    handheldRemote.records.insert("date", {"date", "1", event});
    const auto future = preview(winmo, calendar, handheldRemote);
    check(future.palmSkipped == 1 && !future.hasChanges(), "Date outside the Palm range was admitted");
    return 0;
}
