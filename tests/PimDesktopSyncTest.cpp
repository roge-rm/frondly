#include <QCoreApplication>
#include <QDirIterator>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMap>
#include <QTemporaryDir>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>

#include "pim/PimDesktopSync.h"
#if defined(FRONDLY_PIM_DAV) || defined(FRONDLY_PIM_EVOLUTION)
#include "ContactSlots.h"
#include "pim/PimICalendar.h"
#include "pim/PimRecordText.h"
#include "pim/PimVCard.h"
#endif
#include "sync/SyncStore.h"

#define EXPECT(condition) do { if (!(condition)) { std::cerr << "Line " << __LINE__ << ": " #condition "\n"; std::exit(1); } } while (false)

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

#if defined(FRONDLY_PIM_DAV) || defined(FRONDLY_PIM_EVOLUTION)
// Keeps one resource as text and goes through the same mapping as the DAV provider.
class TextProvider : public Provider {
 public:
    explicit TextProvider(PimKind kind) : book{"book", "Text book", kind} {}

    Error collections(QString& accountId, QList<Collection>& result) override {
        accountId = "text";
        result = {book};
        return {};
    }

    RemoteRecord read() const {
        RemoteRecord result{"item", QString::number(revision), {}, true};
        result.record.kind = book.kind;
        QString error;
        result.supported = book.kind == PimKind::contacts ? decodeVCard(text, result.record, error)
                                                          : decodeICalendar(text, book.kind, result.record, error);
        return result;
    }

    Error snapshot(const Collection&, Snapshot& result) override {
        if (!text.isEmpty()) result.records = {read()};
        return {};
    }

    Error write(const Collection&, const WriteRequest& request, RemoteRecord& result) override {
        ++writes;
        if (request.operation == WriteRequest::Operation::remove) {
            text.clear();
            result.id = request.id;
            return {};
        }
        QString error;
        const auto next = book.kind == PimKind::contacts ? encodeVCard(request.record, request.createKey, text, error)
                                                         : encodeICalendar(request.record, request.createKey, text, error);
        if (next.isEmpty()) return {Status::unsupported, error};
        text = next;
        ++revision;
        result = read();
        return {};
    }

    // Desktop edits. The lines here are short enough to never be folded.
    QStringList lines(const QStringList& names) const {
        QStringList result;
        for (const auto& line : QString::fromUtf8(text).split("\r\n", Qt::SkipEmptyParts))
            if (names.contains(line.section(':', 0, 0).section(';', 0, 0))) result << line;
        return result;
    }
    void replace(const QString& line, const QString& next) {
        auto current = QString::fromUtf8(text);
        check(line.isEmpty() || current.contains(line + "\r\n"), "Desktop line missing");
        if (!line.isEmpty()) current.replace(line + "\r\n", next.isEmpty() ? QString{} : next + "\r\n");
        else current.replace("END:VCARD", next + "\r\nEND:VCARD");
        text = current.toUtf8();
        ++revision;
    }

    Collection book;
    QByteArray text;
    int revision{1};
    int writes{};
};

SlotDesktop vCardDesktop(TextProvider& card) {
    const auto find = [&card](const QStringList& names, const QString& value) {
        for (const auto& line : card.lines(names))
            if (line.contains(':' + value) || line.contains(";;" + value)) return line;
        check(false, "Desktop entry missing");
        return QString{};
    };
    const auto change = [&card, find](const QStringList& names, const QString& value, const QString& next) {
        const auto line = find(names, value);
        card.replace(line, next.isEmpty() ? QString{} : QString(line).replace(value, next));
    };
    return {&card,
        [&card] {
            QStringList result;
            for (const auto& line : card.lines({"TEL", "EMAIL"}))
                result << (line.startsWith("EMAIL") ? QStringLiteral("email") : line.section("TYPE=", 1).section(':', 0, 0))
                          + ' ' + line.section(':', 1);
            return result;
        },
        [&card] {
            QStringList result;
            for (const auto& line : card.lines({"ADR"})) result << line.section(':', 1).section(';', 2, 2);
            return result;
        },
        [&card](const QString& note) {
            const auto old = card.lines({"NOTE"});
            card.replace(old.value(0), "NOTE:" + note);
        },
        [change](const QString& value, const QString& next) { change({"TEL", "EMAIL"}, value, next); },
        [&card](const QString& type, const QString& value) { card.replace({}, "TEL;TYPE=" + type + ':' + value); },
        [change](const QString& value, const QString& next) { change({"ADR"}, value, next); },
        [&card](const QString& street) { card.replace({}, "ADR;TYPE=work:;;" + street + ";;;;"); }};
}

// A desktop contact can hold more entries than the handheld has slots.
void testExtraEntries() {
    TextProvider card(PimKind::contacts);
    QByteArray text = "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:extra\r\nN:Extra;;;;\r\nFN:Extra\r\n";
    for (int i = 1; i <= 9; ++i) text += "TEL;TYPE=work:10" + QByteArray::number(i) + "\r\n";
    for (int i = 1; i <= 5; ++i) text += "ADR:;;" + QByteArray::number(i) + " Street;;;;\r\n";
    card.text = text + "END:VCARD\r\n";
    const auto desktop = vCardDesktop(card);
    SlotSync sync(card);
    sync.run(1, 0);
    check(slotsOf(sync.only()).size() == 10, "Extra entries reached the handheld");
    const auto all = desktop.phones() + desktop.streets();
    sync.edit({{"title", "Edited"}});
    sync.run(0, 1);
    check(desktop.phones() + desktop.streets() == all, "An unrelated edit changed the extra entries");
    sync.edit({{"phone2", {}}, {"phone3", "333"}, {"street2", {}}});
    sync.run(0, 1);
    check(desktop.phones() == QStringList({"work 101", "work 333", "work 104", "work 105", "work 106", "work 107",
                                           "work 108", "work 109"}), "A handheld edit lost extra phones");
    check(desktop.streets() == QStringList({"1 Street", "3 Street", "4 Street", "5 Street"}), "A handheld edit lost extra addresses");
    sync.edit({{"title", "Again"}});
    sync.run(0, 1);
    check(desktop.phones().size() == 8 && desktop.streets().size() == 4, "A later edit lost an extra entry");
    // There is no numbered place left for a new address, so the whole edit waits.
    sync.edit({{"street2", "New Street"}});
    const auto before = card.text;
    sync.run(0, 1, true);
    check(card.text == before, "A contact without room was changed");
    sync.edit({{"street2", {}}});
    // The entry that moved into view takes the free slot at the next desktop edit.
    desktop.note("Desktop edit");
    sync.run(1, 0);
    const auto filled = slotsOf(sync.only());
    check(filled.size() == 10 && filled.contains("2:0=108") && filled.contains("street2=4 Street "),
          "An extra entry did not take the free slot");
    check(desktop.phones().size() == 8 && desktop.streets().size() == 4, "An import changed the desktop");
}

void testRecordDetails() {
    QString error;
    PimRecord row;
    const QByteArray card = "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:c\r\nFN:Alex\r\nN:;Alex;;;\r\n"
        "PHOTO;ENCODING=b;TYPE=JPEG:SGVsbG8=\r\nX-CUSTOM:kept\r\nBDAY:1980-01-02\r\nEND:VCARD\r\n";
    check(decodeVCard(card, row, error), "Read contact");
    row.fields["title"] = "Carpenter";
    const auto changed = encodeVCard(row, {}, card, error);
    check(changed.contains("SGVsbG8=") && changed.contains("X-CUSTOM:kept") && decodeVCard(changed, row, error)
          && row.fields["birthday"] == "1980-01-02", "Contact detail lost");
    for (const bool event : {true, false}) {
        const auto kind = event ? PimKind::calendar : PimKind::tasks;
        const QByteArray component = event ? "VEVENT" : "VTODO";
        const QByteArray dates = event
            ? "DTSTART;TZID=America/Toronto:20260307T231500\r\nDTEND;TZID=America/Toronto:20260308T031500\r\nTRANSP:TRANSPARENT\r\n"
            : "DUE;TZID=America/Toronto:20260308T151500\r\nSTATUS:COMPLETED\r\nCOMPLETED:20260308T171523Z\r\n";
        const auto raw = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:" + component + "\r\nUID:a\r\nSUMMARY:One\r\n" +
            dates + "X-OTHER:kept\r\nEND:" + component + "\r\nEND:VCALENDAR\r\n";
        check(decodeICalendar(raw, kind, row, error), "Read timed record");
        check(event ? row.fields["endDate"] == "2026-03-08" && row.fields["endTime"] == "03:15"
                    : row.fields["dueTime"] == "15:15", "Missing time");
        row.fields["summary"] = "Two";
        auto output = encodeICalendar(row, {}, raw, error);
        PimRecord again;
        check(output.contains("X-OTHER:kept") && output.contains("America/Toronto") &&
              output.contains(event ? "TRANSP:TRANSPARENT" : "COMPLETED:20260308T171523Z") &&
              decodeICalendar(output, kind, again, error) && again.fields == row.fields, "Unrelated edit lost details");
        row.fields[event ? "endTime" : "dueTime"] = "16:15";
        output = encodeICalendar(row, {}, output, error);
        check(decodeICalendar(output, kind, again, error) && again.fields == row.fields, "Time edit lost details");
    }
}

void testGuests() {
    TextProvider calendar(PimKind::calendar);
    const QByteArray plain = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:VEVENT\r\nUID:guests\r\n"
        "DTSTAMP:20260301T120000Z\r\nDTSTART:20260302T091500\r\nDTEND:20260302T100000\r\nSUMMARY:Meeting\r\n"
        "END:VEVENT\r\nEND:VCALENDAR\r\n";
    calendar.text = plain;
    SlotSync sync(calendar);
    sync.run(1, 0);
    // Guests were never projected, so this is what a link saved by an earlier version looks like.
    calendar.text = QByteArray(plain).replace("END:VEVENT", "ORGANIZER:mailto:me@example.test\r\n"
        "ATTENDEE;PARTSTAT=ACCEPTED:mailto:guest@example.test\r\nEND:VEVENT");
    const auto guests = calendar.text;
    check(!sync.preview(true).hasChanges(), "An untouched meeting was scheduled");
    sync.edit({{"summary", "Handheld edit"}});
    auto shown = sync.preview(true);
    check(!shown.hasChanges() && shown.skipped == 1, "A meeting edit was scheduled");
    std::string error;
    const auto event = sync.only();
    check(sync.local.DeletePimRecord(event.id, event.revision, error), "Delete the local meeting");
    shown = sync.preview(true);
    check(!shown.hasChanges() && shown.skipped == 1, "A meeting deletion was scheduled");
    Outcome outcome;
    check(applySync(sync.profile, sync.source, calendar, true, shown.ticket, outcome));
    check(calendar.writes == 0 && calendar.text == guests, "The meeting changed on the desktop");

    QString message;
    PimRecord record = event;
    check(encodeICalendar(record, {}, guests, message).isEmpty(), "A meeting was rewritten");
    const QByteArray task = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VTODO\r\nUID:task\r\nSUMMARY:Shared\r\n"
        "ATTENDEE:mailto:guest@example.test\r\nEND:VTODO\r\nEND:VCALENDAR\r\n";
    check(!decodeICalendar(task, PimKind::tasks, record, message), "An assigned task was accepted");
}
// Keeps any number of records as vCard or iCalendar text, with writes that can fail for chosen records.
class StoreProvider : public Provider {
 public:
    struct Fault {
        Status status;
        bool stored;
    };

    explicit StoreProvider(PimKind kind) : book{"book", "Store", kind} {}

    Error collections(QString& accountId, QList<Collection>& result) override {
        accountId = account;
        result = {book};
        return {};
    }

    RemoteRecord read(const QString& id) const {
        RemoteRecord result{id, QString::number(revisions.value(id)), {}, true};
        result.record.kind = book.kind;
        result.supported = book.kind == PimKind::contacts ? decodeVCard(texts[id], result.record, result.problem)
                                                          : decodeICalendar(texts[id], book.kind, result.record, result.problem);
        return result;
    }

    Error snapshot(const Collection&, Snapshot& result) override {
        for (auto it = texts.cbegin(); it != texts.cend(); ++it) result.records.append(read(it.key()));
        return {};
    }

    Error write(const Collection&, const WriteRequest& request, RemoteRecord& result) override {
        const auto& fields = request.record.fields;
        const auto name = QString::fromStdString(fields.count("firstName") ? fields.at("firstName") : fields.at("summary"));
        attempts << name;
        if (writing) writing(request);
        const auto fault = faults.constFind(name);
        if (fault != faults.cend() && !fault->stored) return {fault->status, "Fault"};
        const bool create = request.operation == WriteRequest::Operation::create;
        const auto id = create ? "made-" + request.createKey : request.id;
        if (!create && (!texts.contains(id) || QString::number(revisions[id]) != request.expectedRevision))
            return {Status::conflict, "Wrong revision"};
        if (request.operation == WriteRequest::Operation::remove) {
            texts.remove(id);
            result.id = id;
        } else if (!create || !texts.contains(id)) {
            QString error;
            const auto next = encode(request.record, texts.value(id), error);
            if (next.isEmpty()) return {Status::unsupported, error};
            put(id, next);
            result = read(id);
        } else {
            result = read(id);
        }
        return fault == faults.cend() ? Error{} : Error{fault->status, "Fault"};
    }

    std::optional<PimRecord> projected(const Collection&, const PimRecord& record) const override {
        QString error;
        PimRecord result;
        const auto text = encode(record, {}, error);
        const bool valid = book.kind == PimKind::contacts ? decodeVCard(text, result, error)
                                                          : decodeICalendar(text, book.kind, result, error);
        return valid ? std::optional(result) : std::nullopt;
    }

    QStringList createdIds(const Collection&, const QString& key) const override {
        return knowsIds ? QStringList{"made-" + key} : QStringList{};
    }

    QByteArray encode(const PimRecord& record, const QByteArray& current, QString& error) const {
        return book.kind == PimKind::contacts ? encodeVCard(record, "uid", current, error)
                                              : encodeICalendar(record, "uid", current, error);
    }

    void put(const QString& id, const QByteArray& text) {
        texts[id] = text;
        ++revisions[id];
    }
    void card(const QString& id, const QByteArray& name, const QByteArray& lines = {}) {
        put(id, "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:" + id.toUtf8() + "\r\nN:;" + name + ";;;\r\nFN:" + name + "\r\n" + lines + "END:VCARD\r\n");
    }

    QString account{"store"};
    Collection book;
    QMap<QString, QByteArray> texts;
    QMap<QString, int> revisions;
    QHash<QString, Fault> faults;
    QStringList attempts;
    std::function<void(const WriteRequest&)> writing;
    bool knowsIds{true};
};

struct StoreSync : SlotSync {
    explicit StoreSync(StoreProvider& store) : SlotSync(store), store(store) {}

    PimRecord add(const std::map<std::string, std::string>& fields, const std::string& category = {}) {
        PimRecord record;
        record.kind = store.book.kind;
        record.fields = fields;
        record.category = category;
        std::string error;
        EXPECT(local.SavePimRecord(record, error));
        return record;
    }
    PimRecord find(const char* name) {
        for (const auto& record : local.PimRecords(store.book.kind))
            if ((record.fields.count("firstName") && record.fields.at("firstName") == name) ||
                (record.fields.count("summary") && record.fields.at("summary") == name)) return record;
        std::cerr << "Missing " << name << '\n';
        std::exit(1);
    }
    void change(const char* name, const std::string& key, const std::string& value) {
        auto record = find(name);
        record.fields[key] = value;
        std::string error;
        EXPECT(local.SavePimRecord(record, error));
    }
    void remove(const char* name) {
        const auto record = find(name);
        std::string error;
        EXPECT(local.DeletePimRecord(record.id, record.revision, error));
    }
    Outcome apply(const Choices& choices = {}, bool deletions = false, Status expected = Status::ok, bool allowLarge = true) {
        Outcome outcome;
        const auto error = applySync(profile, source, store, deletions, preview(deletions).ticket, outcome, choices, allowLarge);
        if (error.status != expected) std::cerr << error.message.toStdString() << '\n';
        EXPECT(error.status == expected);
        return outcome;
    }
    bool settled(bool deletions = false) {
        const auto shown = preview(deletions);
        return !shown.hasChanges() && shown.conflicts.isEmpty() && !shown.skipped;
    }
    int count() { return int(local.PimRecords(store.book.kind).size()); }

    StoreProvider& store;
};

QList<Choice> offered(const Item& item) {
    QList<Choice> result;
    for (const auto& option : item.options) result << option.choice;
    return result;
}

Item itemNamed(const Preview& shown, const QString& name) {
    for (const auto* list : {&shown.conflicts, &shown.items})
        for (const auto& item : *list) if (item.name == name) return item;
    std::cerr << "Not listed: " << name.toStdString() << '\n';
    std::exit(1);
}

void testFailedWrites() {
    for (const bool update : {false, true}) {
        StoreProvider store(PimKind::contacts);
        StoreSync sync(store);
        const auto edit = [&](const char* name, const char* note) {
            if (update) sync.change(name, "note", note);
            else sync.add({{"firstName", name}, {"note", note}});
        };
        if (update) {
            for (const char* name : {"Bad", "Good", "Lost"}) sync.add({{"firstName", name}});
            EXPECT(sync.apply().completed == 3);
        }
        // A refusal is reported, and is a plain change again in the next run.
        store.faults["Bad"] = {Status::rejected, false};
        edit("Bad", "1");
        edit("Good", "1");
        auto outcome = sync.apply();
        EXPECT(outcome.completed == 1 && outcome.skipped == QStringList{"Bad: Fault"});
        EXPECT(sync.preview().toDesktop == 1 && itemNamed(sync.preview(), "Bad").options.isEmpty());
        store.faults.clear();
        EXPECT(sync.apply().completed == 1 && sync.settled());

        // Nobody knows if this one arrived. The rest of the run and later imports carry on.
        store.faults["Lost"] = {Status::unconfirmed, false};
        edit("Lost", "1");
        sync.change("Good", "note", "2");
        store.card("other", "Unrelated");
        outcome = sync.apply();
        EXPECT(outcome.completed == 2 && outcome.skipped == QStringList{"Lost: Fault"});
        store.card("later", "Later");
        auto shown = sync.preview();
        EXPECT(shown.toFrondly == 1 && shown.toDesktop == 1 && offered(itemNamed(shown, "Lost")) == QList{Choice::discard});
        EXPECT(sync.apply().completed == 1);
        // It is tried last.
        sync.add({{"firstName", "Zoe"}});
        store.faults["Lost"] = {Status::retryLater, false};
        store.attempts.clear();
        EXPECT(sync.apply({}, false, Status::retryLater).completed == 1);
        EXPECT((store.attempts == QStringList{"Zoe", "Lost"}));
        store.faults.clear();
        const auto records = store.texts.size();
        EXPECT(sync.apply().completed == 1 && sync.settled() && store.texts.size() == records + !update);

        // The write arrived without its reply.
        const char* name = update ? "Lost" : "Arrived";
        store.faults[name] = {Status::retryLater, true};
        edit(name, "3");
        sync.apply({}, false, Status::retryLater);
        store.faults.clear();
        store.attempts.clear();
        shown = sync.preview();
        EXPECT(shown.links == 1 && !shown.toDesktop && !shown.toFrondly);
        EXPECT(sync.apply().completed == 1 && store.attempts.isEmpty() && sync.settled());
        EXPECT(sync.count() == store.texts.size());

        // These affect every record.
        for (const auto status : {Status::unauthorized, Status::unavailable}) {
            store.faults["Bad"] = {status, false};
            store.attempts.clear();
            sync.change("Bad", "note", status == Status::unauthorized ? "4" : "5");
            sync.change("Good", "note", status == Status::unauthorized ? "4" : "5");
            sync.apply({}, false, status);
            EXPECT(store.attempts == QStringList{"Bad"} && itemNamed(sync.preview(), "Bad").options.isEmpty());
            store.faults.clear();
            EXPECT(sync.apply().completed == 2 && sync.settled());
        }
    }

    // A server in trouble isn't asked about every record.
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    for (const char* name : {"A", "B", "C", "D"}) {
        sync.add({{"firstName", name}});
        store.faults[name] = {Status::unconfirmed, false};
    }
    sync.apply({}, false, Status::unconfirmed);
    EXPECT(store.attempts.size() == 3);
}

void testFailedDeletes() {
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    for (const char* name : {"One", "Two", "Three"}) sync.add({{"firstName", name}});
    sync.apply();
    store.faults["One"] = {Status::rejected, false};
    store.faults["Two"] = {Status::unconfirmed, false};
    for (const char* name : {"One", "Two", "Three"}) sync.remove(name);
    EXPECT(sync.apply({}, true).skipped.size() == 2 && store.texts.size() == 2);
    auto shown = sync.preview(true);
    EXPECT(shown.deletions == 2 && itemNamed(shown, "One").options.isEmpty());
    EXPECT(offered(itemNamed(shown, "Two")) == QList{Choice::discard});

    // Discarding deletes nothing, now or later.
    store.faults.clear();
    EXPECT(sync.apply({{itemNamed(shown, "Two").key, Choice::discard}}, true).completed == 2 && store.texts.size() == 1);
    shown = sync.preview(true);
    EXPECT(!shown.hasChanges() && shown.skipped == 1);
    EXPECT((offered(itemNamed(shown, "Two")) == QList{Choice::retry, Choice::keepDesktop}));
    EXPECT(sync.apply({{itemNamed(shown, "Two").key, Choice::keepDesktop}}, true).completed == 1);
    EXPECT(sync.count() == 1 && sync.settled(true));

    // The delete arrived without its reply.
    store.faults["Two"] = {Status::retryLater, true};
    sync.remove("Two");
    sync.apply({}, true, Status::retryLater);
    EXPECT(sync.preview().links == 1 && sync.apply().completed == 1 && sync.settled(true));
}

void testLargeDeletions() {
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    QStringList names;
    for (int i = 0; i < 100; ++i) {
        names << "Contact " + QString::number(i);
        sync.add({{"firstName", names.last().toStdString()}});
    }
    sync.apply();
    const auto idOf = [&](const QString& name) {
        for (auto it = store.texts.cbegin(); it != store.texts.cend(); ++it)
            if (it->contains("FN:" + name.toUtf8() + "\r\n")) return it.key();
        return QString{};
    };
    const auto all = store.texts;
    for (int i = 0; i < 19; ++i) store.texts.remove(idOf(names[i]));
    auto shown = sync.preview(true);
    EXPECT(shown.linked == 100 && shown.deletions == 19 && !largeDeletion(shown, {}));
    store.texts.remove(idOf(names[19]));
    shown = sync.preview(true);
    EXPECT(largeDeletion(shown, {}).local == 20 && !largeDeletion(shown, {}).desktop);

    // An empty list. Everything else in the sync still goes ahead.
    store.texts.clear();
    sync.change("Contact 5", "note", "Edited");
    sync.add({{"firstName", "New"}});
    shown = sync.preview(true);
    EXPECT(shown.sourceEmpty && shown.conflicts.size() == 1 && largeDeletion(shown, {}).local == 99);
    EXPECT(largeDeletion(shown, {{shown.conflicts[0].key, Choice::keepDesktop}}).local == 100);
    EXPECT(largeDeletion(shown, {{shown.conflicts[0].key, Choice::keepFrondly}}).local == 99);
    auto outcome = sync.apply({}, true, Status::ok, false);
    EXPECT(outcome.kept == 99 && outcome.completed == 1 && sync.count() == 101 && store.texts.size() == 1);
    outcome = sync.apply({{shown.conflicts[0].key, Choice::keepDesktop}}, true, Status::ok, false);
    EXPECT(outcome.kept == 100 && !outcome.completed && sync.count() == 101);
    // The list comes back and nothing is lost.
    for (const auto& [id, text] : all.asKeyValueRange()) store.texts[id] = text;
    EXPECT(!sync.preview(true).deletions && sync.apply({}, true).completed == 1 && sync.settled(true));

    // The same the other way round.
    for (int i = 0; i < 30; ++i) sync.remove(qPrintable(names[i]));
    EXPECT(largeDeletion(sync.preview(true), {}).desktop == 30);
    outcome = sync.apply({}, true, Status::ok, false);
    EXPECT(outcome.kept == 30 && !outcome.completed && store.texts.size() == 101);
    outcome = sync.apply({}, true);
    EXPECT(!outcome.kept && outcome.completed == 30 && store.texts.size() == 71 && sync.settled(true));

    // A few records. One of four isn't asked about, the only one left in an empty list is.
    StoreProvider small(PimKind::contacts);
    StoreSync few(small);
    for (const char* name : {"A", "B", "C", "D"}) few.add({{"firstName", name}});
    few.apply();
    small.texts.remove(small.texts.firstKey());
    EXPECT(!largeDeletion(few.preview(true), {}) && few.apply({}, true, Status::ok, false).completed == 1);
    small.texts.clear();
    EXPECT(largeDeletion(few.preview(true), {}).local == 3 && !largeDeletion(few.preview(), {}));
    EXPECT(few.apply({}, true, Status::ok, false).kept == 3 && few.count() == 3);
    EXPECT(few.apply({}, true).completed == 3 && few.count() == 0 && few.settled(true));
}

// The server gives a record a new revision and the details stay the same.
void testRevisionOnly() {
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    for (const char* name : {"A", "B", "C", "D", "E", "F"}) sync.add({{"firstName", name}});
    sync.apply();
    const auto idOf = [&](const QByteArray& name) {
        for (auto it = store.texts.cbegin(); it != store.texts.cend(); ++it) if (it->contains("FN:" + name + "\r\n")) return it.key();
        return QString{};
    };
    for (auto& revision : store.revisions) ++revision;
    EXPECT(sync.settled(true));
    sync.remove("A");
    EXPECT(!sync.preview().hasChanges());
    auto shown = sync.preview(true);
    EXPECT(shown.deletions == 1 && itemNamed(shown, "A").reason == "The desktop has a newer version with the same details.");
    EXPECT(sync.apply({}, true).completed == 1 && idOf("A").isEmpty() && sync.settled(true));

    // Changed again just before the delete arrives.
    sync.remove("B");
    store.writing = [&](const WriteRequest& request) { ++store.revisions[request.id]; };
    EXPECT(sync.apply({}, true).skipped.size() == 1 && !idOf("B").isEmpty());
    store.writing = {};
    EXPECT(sync.apply({}, true).completed == 1 && idOf("B").isEmpty());

    // A change to the details still needs a choice.
    sync.remove("C");
    store.card(idOf("C"), "C", "NOTE:Edited\r\n");
    shown = sync.preview(true);
    EXPECT(!shown.hasChanges() && shown.conflicts.size() == 1);

    // A delete that was discarded can be sent after the revision changed.
    sync.remove("D");
    store.faults["D"] = {Status::unconfirmed, false};
    sync.apply({}, true);
    store.faults.clear();
    sync.apply({{itemNamed(sync.preview(true), "D").key, Choice::discard}}, true);
    ++store.revisions[idOf("D")];
    EXPECT(sync.apply({{itemNamed(sync.preview(true), "D").key, Choice::retry}}, true).completed == 1 && idOf("D").isEmpty());
}

void copyFolder(const QString& from, const QString& to) {
    QDirIterator files(from, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto path = files.next();
        const auto copy = to + path.mid(from.size());
        EXPECT(QDir().mkpath(QFileInfo(copy).path()) && QFile::copy(path, copy));
    }
}

void testLedgerWrites() {
    const std::string owner = "frondly:desktop-pim", whole = "state-v1";
    const auto numbered = [](int index) { return "state-v1-change-" + std::to_string(index); };
    // Stopped dead at the third create, before it arrived, after it arrived or once it was refused.
    enum { missing, arrived, refused };
    for (const int state : {missing, arrived, refused}) {
        StoreProvider store(PimKind::contacts);
        StoreSync sync(store);
        for (const char* name : {"A", "B", "C", "D", "E"}) sync.add({{"firstName", name}});
        store.card("desktop", "Desktop");
        QTemporaryDir crash;
        QMap<QString, QByteArray> texts;
        QMap<QString, int> revisions;
        std::string base;
        int writes = 0;
        if (state == refused) store.faults["C"] = {Status::rejected, false};
        store.writing = [&](const WriteRequest& request) {
            ++writes;
            // Each request is on disk before it is sent, without writing the whole ledger again.
            const auto ledger = sync.local.DeviceValue(owner, whole);
            if (writes == 1) base = ledger;
            EXPECT(ledger == base);
            std::string last;
            for (int i = 0; !sync.local.DeviceValue(owner, numbered(i)).empty(); ++i) last = sync.local.DeviceValue(owner, numbered(i));
            const auto pending = QJsonDocument::fromJson(QByteArray::fromStdString(last)).object()
                .value("link").toObject().value("pending").toObject();
            EXPECT(pending.value("operation").toString() == "create" && pending.value("createKey").toString() == request.createKey);
            if (writes != (state == refused ? 4 : 3)) return;
            copyFolder(sync.root.path(), crash.path());
            texts = store.texts;
            revisions = store.revisions;
            if (state != arrived) return;
            QString error;
            texts["made-" + request.createKey] = store.encode(request.record, {}, error);
            revisions["made-" + request.createKey] = 1;
        };
        EXPECT(sync.apply().completed == (state == refused ? 5 : 6) && writes == 5);
        EXPECT(sync.local.DeviceValue(owner, numbered(0)).empty() && sync.local.DeviceValue(owner, whole) != base);
        store.writing = {};
        store.faults.clear();

        store.texts = texts;
        store.revisions = revisions;
        const Profile copy{crash.path(), sync.profile.id, {}};
        Preview shown;
        check(previewSync(copy, sync.source, store, false, shown));
        EXPECT(shown.conflicts.isEmpty() && !shown.skipped && shown.toFrondly == 1);
        EXPECT(shown.links == (state == arrived ? 1 : 0) && shown.toDesktop == (state == arrived ? 2 : 3));
        Outcome outcome;
        check(applySync(copy, sync.source, store, false, shown.ticket, outcome));
        EXPECT(store.texts.size() == 6);
        check(previewSync(copy, sync.source, store, false, shown));
        EXPECT(!shown.hasChanges() && !shown.skipped && store.texts.size() == 6);
    }

    // 0.5.0 saves the whole ledger without the name, so changes from before that don't count.
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    sync.add({{"firstName", "A"}});
    sync.apply();
    std::string error;
    auto ledger = QJsonDocument::fromJson(QByteArray::fromStdString(sync.local.DeviceValue(owner, whole))).object();
    EXPECT(ledger.value("version").toInt() == 1 && ledger.value("links").toObject().size() == 1);
    const auto change = [&](const QString& name) {
        return QJsonDocument(QJsonObject{{"journal", name}, {"record", "1"}, {"link", QJsonObject{}}}).toJson().toStdString();
    };
    const auto journal = ledger.take("journal").toString();
    EXPECT(!journal.isEmpty() && sync.local.SetDeviceValue(owner, numbered(0), change(journal), &error));
    EXPECT(sync.preview().links == 1);
    EXPECT(sync.local.SetDeviceValue(owner, whole, QJsonDocument(ledger).toJson().toStdString(), &error) && sync.settled());
    sync.change("A", "note", "Edited");
    EXPECT(sync.apply().completed == 1 && sync.settled() && sync.local.DeviceValue(owner, numbered(0)).empty());
    EXPECT(sync.local.SetDeviceValue(owner, numbered(0), "{", &error));
    Preview shown;
    EXPECT(previewSync(sync.profile, sync.source, store, false, shown).status == Status::failed);
}

void testDisplayNames() {
    const auto edited = [](const QByteArray& names, const QByteArray& shown, const char* first, const char* last,
                           const QByteArray& property = "FN") {
        const auto text = "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:one\r\nN:" + names + "\r\n" +
            (property == "FN" ? QByteArray{} : QByteArray("FN:Custom\r\n")) + property + ':' + shown + "\r\nEND:VCARD\r\n";
        PimRecord record;
        QString error;
        EXPECT(decodeVCard(text, record, error));
        record.fields["firstName"] = first;
        record.fields["lastName"] = last;
        const auto next = QString::fromUtf8(encodeVCard(record, {}, text, error));
        return next.section("\r\n" + property + ':', 1).section("\r\n", 0, 0);
    };
    EXPECT(edited("Smith;John;Quinn;;", "John Quinn Smith", "Jon", "Smith") == "Jon Quinn Smith");
    EXPECT(edited("Smith;John;Quinn;;", "John Smith", "John", "Jones") == "John Jones");
    EXPECT(edited("Smith;John;Quinn,Lee;Dr.;Jr.", "Dr. John Quinn Lee Smith\\, Jr.", "John", "Jones") == "Dr. John Quinn Lee Jones\\, Jr.");
    EXPECT(edited("Smith;John;Quinn;;", "Smith\\, John Quinn", "Jon", "Jones") == "Jones\\, Jon Quinn");
    EXPECT(edited("Smith;John;Quinn;;", "Smith\\, John", "Jon", "Smith", "X-EVOLUTION-FILE-AS") == "Smith\\, Jon");
    // A name the user made up stays.
    EXPECT(edited("Smith;John;Quinn;;", "Smitty", "Jon", "Smith") == "Smitty");
}

void testMemoTitles() {
    const auto edited = [](const QByteArray& summary, const char* text) {
        const auto current = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VJOURNAL\r\nUID:memo\r\n" + summary +
            "DESCRIPTION:Shopping\\nMilk\r\nEND:VJOURNAL\r\nEND:VCALENDAR\r\n";
        PimRecord record;
        QString error;
        EXPECT(decodeICalendar(current, PimKind::memos, record, error) && record.fields.at("text") == "Shopping\nMilk");
        record.fields["text"] = text;
        const auto next = QString::fromUtf8(encodeICalendar(record, {}, current, error));
        return next.contains("SUMMARY:") ? next.section("SUMMARY:", 1).section("\r\n", 0, 0) : QString{};
    };
    EXPECT(edited("SUMMARY:Shopping\r\n", "Groceries\nMilk") == "Groceries");
    EXPECT(edited("SUMMARY:Shopping\r\n", "Shopping\nEggs") == "Shopping");
    EXPECT(edited("SUMMARY:My title\r\n", "Groceries\nMilk") == "My title");
    EXPECT(edited({}, "Groceries\nMilk") == "Groceries");
}

void testDiscard() {
    for (const bool knowsIds : {true, false}) {
        StoreProvider store(PimKind::contacts);
        store.knowsIds = knowsIds;
        StoreSync sync(store);
        sync.add({{"firstName", "Maybe"}, {"note", "Mine"}});
        store.faults["Maybe"] = {Status::unconfirmed, false};
        sync.apply();
        store.faults.clear();
        // An unrelated record is imported beside it, and one with the same name waits.
        store.card("same", "Maybe");
        store.card("other", "Other");
        auto shown = sync.preview();
        EXPECT(shown.toFrondly == 1 && shown.toDesktop == 1 && shown.skipped == 1);
        store.texts.remove("same");
        shown = sync.preview();
        EXPECT(sync.apply({{itemNamed(shown, "Maybe").key, Choice::discard}}).completed == 2);
        EXPECT(sync.count() == 2 && store.texts.size() == 1);
        // It isn't sent again by itself.
        shown = sync.preview();
        EXPECT(!shown.hasChanges() && offered(itemNamed(shown, "Maybe")) == QList{Choice::retry});
        const auto pending = shown;
        // The write turns up late. It links instead of being imported as a second contact.
        const auto key = sync.apply().completed;
        EXPECT(key == 0);
        store.card("late", "Maybe", "NOTE:Mine\r\n");
        shown = sync.preview();
        EXPECT(shown.links == 1 && !shown.toFrondly && !shown.toDesktop);
        store.card("late", "Maybe", "NOTE:Edited there\r\n");
        shown = sync.preview();
        EXPECT(!shown.hasChanges() && shown.conflicts.size() == 1);
        EXPECT(sync.apply({{shown.conflicts[0].key, Choice::keepDesktop}}).completed == 1);
        EXPECT(sync.find("Maybe").fields.at("note") == "Edited there" && sync.count() == 2 && sync.settled());
        // Send again after a discard.
        store.faults["Again"] = {Status::unconfirmed, true};
        sync.add({{"firstName", "Again"}});
        sync.apply();
        store.faults.clear();
        if (!knowsIds) {
            EXPECT(sync.preview().toDesktop == 1 && !sync.preview().toFrondly);
            EXPECT(sync.apply({{itemNamed(sync.preview(), "Again").key, Choice::discard}}).completed == 1);
            EXPECT(sync.preview().links == 1 && !sync.preview().toFrondly);
        }
        sync.apply();
        EXPECT(sync.settled() && store.texts.size() == 3 && sync.count() == 3);
        store.faults["Resend"] = {Status::unconfirmed, false};
        sync.add({{"firstName", "Resend"}});
        sync.apply();
        store.faults.clear();
        sync.apply({{itemNamed(sync.preview(), "Resend").key, Choice::discard}});
        EXPECT(sync.apply({{itemNamed(sync.preview(), "Resend").key, Choice::retry}}).completed == 1);
        EXPECT(sync.settled() && store.texts.size() == 4);

        // A discarded edit stays here until it is edited again or the user picks a side.
        store.faults["Other"] = {Status::unconfirmed, false};
        sync.change("Other", "note", "Local");
        sync.apply();
        store.faults.clear();
        sync.apply({{itemNamed(sync.preview(), "Other").key, Choice::discard}});
        shown = sync.preview();
        EXPECT(!shown.hasChanges() && (offered(itemNamed(shown, "Other")) == QList{Choice::retry, Choice::keepDesktop}));
        EXPECT(sync.find("Other").fields.at("note") == "Local");
        sync.change("Other", "note", "Local again");
        EXPECT(sync.apply().completed == 1 && sync.settled() && store.texts["other"].contains("Local again"));
        store.faults["Other"] = {Status::unconfirmed, false};
        sync.change("Other", "note", "Third");
        sync.apply();
        store.faults.clear();
        sync.apply({{itemNamed(sync.preview(), "Other").key, Choice::discard}});
        store.card("other", "Other", "NOTE:Desktop\r\n");
        shown = sync.preview();
        EXPECT(!shown.hasChanges() && shown.conflicts.size() == 1);
    }

    // The record is edited or deleted before the retry.
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    store.faults["First"] = {Status::retryLater, true};
    sync.add({{"firstName", "First"}, {"note", "Sent"}});
    sync.apply({}, false, Status::retryLater);
    store.faults.clear();
    sync.change("First", "note", "Newer");
    EXPECT(sync.apply().completed == 1 && sync.preview().toDesktop == 1);
    EXPECT(sync.apply().completed == 1 && sync.settled() && store.texts.size() == 1 && store.texts.first().contains("Newer"));
    store.faults["Second"] = {Status::unconfirmed, false};
    sync.add({{"firstName", "Second"}});
    sync.apply();
    sync.remove("Second");
    auto shown = sync.preview(true);
    EXPECT(!shown.hasChanges() && offered(itemNamed(shown, "Second")) == QList{Choice::discard});
    sync.apply({{itemNamed(shown, "Second").key, Choice::discard}}, true);
    EXPECT(sync.settled(true) && store.texts.size() == 1);
}

// Sending a discarded create again is a new create of the current record.
void testDiscardedCreate() {
    for (const auto choice : {Choice::retry, Choice::keepBoth}) {
        StoreProvider store(PimKind::contacts);
        StoreSync sync(store);
        QList<WriteRequest> sent;
        store.writing = [&](const WriteRequest& request) {
            sent << request;
            // A crash during the write can't lose the key.
            auto saved = sync.local.DeviceValue("frondly:desktop-pim", "state-v1");
            for (int i = 0;; ++i) {
                const auto change = sync.local.DeviceValue("frondly:desktop-pim", "state-v1-change-" + std::to_string(i));
                if (change.empty()) break;
                saved += change;
            }
            EXPECT(QString::fromStdString(saved).contains(request.createKey));
        };
        const auto note = [&](qsizetype index) { return sent.at(index).record.fields.at("note"); };
        store.faults["Maybe"] = {Status::unconfirmed, false};
        sync.add({{"firstName", "Maybe"}, {"note", "First"}});
        sync.apply();
        sync.change("Maybe", "note", "Second");
        sync.apply();
        EXPECT(sent.size() == 2 && sent[1].createKey == sent[0].createKey && note(1) == "First" && sent[1].retry);

        sync.apply({{itemNamed(sync.preview(), "Maybe").key, Choice::discard}});
        if (choice == Choice::keepBoth) store.card("other", "Maybe", "NOTE:Desktop\r\n");
        const auto choose = [&](Choice next) {
            const auto item = itemNamed(sync.preview(), "Maybe");
            EXPECT(offered(item).contains(next) && item.local.contains("Second"));
            return Choices{{item.key, next}};
        };
        // A refusal leaves it discarded. Keep both has imported the other record by then.
        store.faults["Maybe"] = {Status::rejected, false};
        sync.apply(choose(choice));
        EXPECT(sent.size() == 3 && sent[2].createKey != sent[0].createKey && note(2) == "Second" && !sent[2].retry);
        EXPECT(!sync.preview().toDesktop);
        store.faults["Maybe"] = {Status::unconfirmed, false};
        sync.apply(choose(Choice::retry));
        EXPECT(sent.size() == 4 && note(3) == "Second" && sync.preview().toDesktop == 1);
        // The new create is repeated with its own key.
        store.faults.clear();
        sync.apply();
        EXPECT(sent.size() == 5 && sent[4].createKey == sent[3].createKey && note(4) == "Second" && sent[4].retry);
        const int records = choice == Choice::keepBoth ? 2 : 1;
        EXPECT(sync.settled() && store.texts.size() == records && sync.count() == records);
        EXPECT(store.texts["made-" + sent[4].createKey].contains("Second"));
    }
}

void testReadErrors() {
    for (const auto status : {Status::failed, Status::unconfirmed}) {
        EXPECT(beforeWrite({status, {}}, false).status == Status::rejected);
        EXPECT(beforeWrite({status, {}}, true).status == Status::unconfirmed);
    }
    for (const bool retry : {false, true}) {
        EXPECT(beforeWrite({Status::retryLater, {}}, retry).status == Status::unavailable);
        EXPECT(beforeWrite({Status::conflict, {}}, retry).status == Status::conflict);
    }
}

void testLinkedConflicts() {
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    const std::map<std::string, std::string> fields{{"firstName", "Pat"}, {"phone1", "111"}, {"phone4", "444"},
        {"phoneLabel1", "0"}, {"phoneLabel2", "1"}, {"phoneLabel4", "7"}, {"displayPhone", "3"}, {"custom1", "Palm"}};
    sync.add(fields);
    sync.apply();
    const auto id = store.texts.firstKey();
    const auto both = [&](const char* note, const QByteArray& phone) {
        sync.change("Pat", "note", note);
        store.card(id, "Pat", "TEL;TYPE=work:" + phone + "\r\nTEL;TYPE=cell:444\r\nTITLE:Desktop\r\n");
        const auto shown = sync.preview();
        EXPECT(!shown.hasChanges() && shown.conflicts.size() == 1);
        EXPECT((offered(shown.conflicts[0]) == QList{Choice::keepFrondly, Choice::keepDesktop}));
        return shown.conflicts[0].key;
    };
    // Each side replaces everything the other had, and the Palm-only parts stay.
    auto key = both("Handheld", "999");
    EXPECT(sync.apply().completed == 0 && store.attempts.size() == 1);
    EXPECT(sync.apply({{key, Choice::keepFrondly}}).completed == 1 && sync.settled());
    EXPECT(store.texts[id].contains("TEL;TYPE=work:111\r\n") && store.texts[id].contains("NOTE:Handheld") &&
           !store.texts[id].contains("TITLE") && !store.texts[id].contains(":999"));
    key = both("Handheld again", "888");
    sync.change("Pat", "company", "Added here");
    EXPECT(sync.apply({{key, Choice::keepDesktop}}).completed == 1 && sync.settled());
    const auto pat = sync.find("Pat").fields;
    EXPECT(pat.at("phone1") == "888" && pat.at("phone4") == "444" && pat.at("custom1") == "Palm" && pat.at("title") == "Desktop");
    EXPECT(!pat.count("note") && !pat.count("company"));

    // A lost reply to the chosen write, with and without the write.
    key = both("Third", "777");
    store.faults["Pat"] = {Status::unconfirmed, false};
    sync.apply({{key, Choice::keepFrondly}});
    EXPECT(sync.preview().conflicts.size() == 1 && !sync.preview().hasChanges());
    store.faults["Pat"] = {Status::unconfirmed, true};
    sync.apply({{key, Choice::keepFrondly}});
    store.faults.clear();
    EXPECT(sync.preview().links == 1 && sync.apply().completed == 1 && sync.settled());

    // A choice is only good for the records that were shown.
    key = both("Fourth", "666");
    auto shown = sync.preview();
    const auto choose = [&](Choice choice) {
        Outcome outcome;
        return applySync(sync.profile, sync.source, store, false, shown.ticket, outcome, {{key, choice}}).status;
    };
    EXPECT(choose(Choice::link) == Status::conflict && choose(Choice::keepBoth) == Status::conflict);
    const auto text = store.texts[id];
    const auto attempts = store.attempts.size();
    store.put(id, text);
    EXPECT(choose(Choice::keepFrondly) == Status::conflict && choose(Choice::keepDesktop) == Status::conflict);
    shown = sync.preview();
    sync.change("Pat", "note", "Fifth");
    EXPECT(choose(Choice::keepFrondly) == Status::conflict && choose(Choice::keepDesktop) == Status::conflict);
    EXPECT(store.attempts.size() == attempts && store.texts[id] == text && sync.find("Pat").fields.at("note") == "Fifth");

    // Only what a read-only collection allows.
    store.book.writable = store.book.deletable = false;
    EXPECT(offered(sync.preview().conflicts[0]) == QList{Choice::keepDesktop});
    sync.apply({{key, Choice::keepDesktop}});
    EXPECT(store.attempts.size() == attempts && sync.settled());
}

void testDeleteConflicts() {
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    for (const char* name : {"A", "B", "C", "D"}) sync.add({{"firstName", name}});
    sync.apply();
    const auto idOf = [&](const QByteArray& name) {
        for (auto it = store.texts.cbegin(); it != store.texts.cend(); ++it) if (it->contains("FN:" + name + "\r\n")) return it.key();
        return QString{};
    };
    // A and B are deleted here and edited there, C and D the other way round.
    for (const char* name : {"A", "B"}) {
        sync.remove(name);
        store.card(idOf(name), name, "NOTE:Edited\r\n");
    }
    for (const char* name : {"C", "D"}) {
        store.texts.remove(idOf(name));
        sync.change(name, "note", "Edited");
    }
    auto shown = sync.preview();
    EXPECT(!shown.hasChanges() && shown.conflicts.size() == 4);
    for (const auto& item : std::as_const(shown.conflicts)) {
        EXPECT(item.options.size() == 1 && !item.options[0].deletes && item.reason.contains("Include deletions is off."));
    }
    shown = sync.preview(true);
    const auto a = itemNamed(shown, "A"), b = itemNamed(shown, "B"), c = itemNamed(shown, "C"), d = itemNamed(shown, "D");
    EXPECT(a.options[0].choice == Choice::keepFrondly && a.options[0].deletes && a.options[0].label == "Keep Frondly, delete on desktop");
    EXPECT(b.options[1].choice == Choice::keepDesktop && !b.options[1].deletes && b.options[1].label == "Keep desktop, restore in Frondly");
    EXPECT(c.options[0].choice == Choice::keepFrondly && !c.options[0].deletes && c.options[0].label == "Keep Frondly, add to desktop again");
    EXPECT(d.options[1].choice == Choice::keepDesktop && d.options[1].deletes && d.options[1].label == "Keep desktop, delete in Frondly");
    // A delete can't be chosen with deletions off.
    Outcome outcome;
    EXPECT(applySync(sync.profile, sync.source, store, false, sync.preview().ticket, outcome, {{a.key, Choice::keepFrondly}}).status ==
           Status::conflict && store.texts.size() == 2);
    EXPECT(sync.apply({{a.key, Choice::keepFrondly}, {b.key, Choice::keepDesktop}, {c.key, Choice::keepFrondly},
                       {d.key, Choice::keepDesktop}}, true).completed == 4);
    EXPECT(idOf("A").isEmpty() && !idOf("B").isEmpty() && !idOf("C").isEmpty() && idOf("D").isEmpty());
    EXPECT(sync.count() == 2 && sync.find("B").fields.at("note") == "Edited" && sync.settled(true));

    // A collection that doesn't take deletions, and a refused return to the desktop.
    sync.remove("B");
    store.card(idOf("B"), "B", "NOTE:Edited again\r\n");
    store.texts.remove(idOf("C"));
    sync.change("C", "note", "Edited again");
    store.book.deletable = false;
    shown = sync.preview(true);
    EXPECT(offered(itemNamed(shown, "B")) == QList{Choice::keepDesktop});
    store.faults["C"] = {Status::rejected, false};
    EXPECT(sync.apply({{itemNamed(shown, "C").key, Choice::keepFrondly}}, true).skipped.size() == 1);
    EXPECT(itemNamed(sync.preview(true), "C").action == Item::Action::conflict && sync.count() == 1);
}

QByteArray calendarText(const QByteArray& lines, const QByteArray& component = "VEVENT") {
    return "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:" + component + "\r\nUID:uid\r\nDTSTAMP:20260301T120000Z\r\n" +
        lines + "END:" + component + "\r\nEND:VCALENDAR\r\n";
}

// The lines of a stored item without the folding.
QStringList storedLines(QByteArray text, const QString& name) {
    text.replace("\r\n ", "");
    QStringList result;
    for (const auto& line : QString::fromUtf8(text).split("\r\n"))
        if (line.startsWith(name)) result << line;
    return result;
}

void testCompletedSeconds() {
    StoreProvider store(PimKind::tasks);
    StoreSync sync(store);
    const auto text = calendarText("SUMMARY:Done\r\nSTATUS:COMPLETED\r\nPERCENT-COMPLETE:100\r\nCOMPLETED:20260302T031547Z\r\n", "VTODO");
    store.put("done", text);
    EXPECT(sync.preview().toFrondly == 1 && sync.apply().completed == 1);
    // 22:15:47 the evening before in Toronto.
    EXPECT(sync.find("Done").fields.at("completionDate") == "2026-03-01" && sync.find("Done").fields.at("complete") == "1");
    EXPECT(sync.settled(true) && sync.settled() && store.attempts.isEmpty() && store.texts["done"] == text);
    // Only a new completion date replaces the time.
    sync.change("Done", "note", "From the handheld");
    EXPECT(sync.apply().completed == 1 && sync.settled());
    EXPECT(storedLines(store.texts["done"], "COMPLETED") == QStringList{"COMPLETED:20260302T031547Z"});
    sync.change("Done", "completionDate", "2026-03-04");
    EXPECT(sync.apply().completed == 1 && sync.settled() && sync.find("Done").fields.at("completionDate") == "2026-03-04");
    EXPECT(storedLines(store.texts["done"], "COMPLETED") == QStringList{"COMPLETED:20260304T050000Z"});
    // Seconds still can't be stored where they change the time.
    PimRecord record;
    QString error;
    EXPECT(!decodeICalendar(calendarText("DTSTART:20260302T090030\r\nDTEND:20260302T100000\r\n"), PimKind::calendar, record, error));
}

void testUntil() {
    const QByteArray zoned = "DTSTART;TZID=America/Toronto:", utc = "DTSTART:", allDay = "DTSTART;VALUE=DATE:";
    const struct {
        QByteArray start;
        QByteArray rule;
        const char* last;  // Empty when the event has to be skipped.
    } cases[]{
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260330T131500Z", "2026-03-30"},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260330T131459Z", "2026-03-23"},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260331T035959Z", "2026-03-30"},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260330T235959", "2026-03-30"},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260403", "2026-03-30"},
        {zoned + "20260302T091500", "WEEKLY;BYDAY=MO,WE;INTERVAL=2;UNTIL=20260331T035959Z", "2026-03-30"},
        {utc + "20260302T091500", "WEEKLY;UNTIL=20260405T235959", "2026-03-30"},
        {utc + "20260302T091500", "WEEKLY;UNTIL=20260331T035959Z", "2026-03-30"},
        // The evening of the 30th in Toronto is the 31st in UTC.
        {zoned + "20260302T213000", "WEEKLY;UNTIL=20260331T013000Z", "2026-03-30"},
        {zoned + "20260302T213000", "WEEKLY;UNTIL=20260331T012959Z", "2026-03-23"},
        // Over the start and the end of daylight saving time.
        {zoned + "20260307T235900", "DAILY;INTERVAL=2;UNTIL=20260312T035959Z", "2026-03-11"},
        {zoned + "20260307T235900", "DAILY;INTERVAL=2;UNTIL=20260312T035859Z", "2026-03-09"},
        {zoned + "20261030T013000", "DAILY;UNTIL=20261101T053000Z", "2026-11-01"},
        {zoned + "20261030T013000", "DAILY;UNTIL=20261101T052959Z", "2026-10-31"},
        {zoned + "20260131T100000", "MONTHLY;UNTIL=20260501T035959Z", "2026-03-31"},
        {zoned + "20260310T100000", "MONTHLY;BYDAY=2TU;UNTIL=20260515T035959Z", "2026-05-12"},
        {zoned + "20260130T100000", "MONTHLY;BYDAY=-1FR;UNTIL=20260424T035959Z", "2026-03-27"},
        {zoned + "20240229T100000", "YEARLY;UNTIL=20280301T045959Z", "2028-02-29"},
        {zoned + "20240229T100000", "YEARLY;UNTIL=20280228T235959Z", "2024-02-29"},
        {allDay + "20260302", "WEEKLY;UNTIL=20260330", "2026-03-30"},
        {allDay + "20260302", "WEEKLY;UNTIL=20260403", "2026-03-30"},
        {allDay + "20260302", "DAILY;INTERVAL=3;UNTIL=20260310", "2026-03-08"},
        {allDay + "20260601", "YEARLY;UNTIL=20320101", "2031-06-01"},
        // A date without a time can't be compared with a time in an unknown zone.
        {allDay + "20260302", "WEEKLY;UNTIL=20260330T235959Z", ""},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260302T141459Z", ""},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=99991231T235959Z", ""},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260332T035959Z", ""},
        {zoned + "20260302T091500", "WEEKLY;UNTIL=20260331T035959Z;COUNT=3", ""},
    };
    for (const auto& item : cases) {
        PimRecord record;
        QString error;
        const auto text = calendarText(item.start + "\r\nSUMMARY:Series\r\nRRULE:FREQ=" + item.rule + "\r\n");
        const bool read = decodeICalendar(text, PimKind::calendar, record, error);
        const auto last = read ? record.fields["repeatUntil"] : std::string{};
        if (last != item.last || (!read && error.isEmpty()))
            std::cerr << item.start.toStdString() << ' ' << item.rule.toStdString() << ": " << last << ' ' << error.toStdString() << '\n';
        EXPECT(last == item.last && (read || !error.isEmpty()));
        if (!read) continue;
        // An edit to something else leaves the rule as it is.
        const auto rule = storedLines(encodeICalendar(record, {}, text, error), "RRULE");
        EXPECT(rule.size() == 1);
        record.fields["summary"] = "Edited";
        const auto edited = encodeICalendar(record, {}, text, error);
        EXPECT(storedLines(edited, "RRULE") == rule && storedLines(edited, "SUMMARY") == QStringList{"SUMMARY:Edited"});
        const auto until = QString::fromLatin1(item.rule).section("UNTIL=", 1).section(';', 0, 0);
        EXPECT((rule[0] + ';').contains("UNTIL=" + until + ';'));
        // What the handheld shows can be written as a new event.
        const auto copy = encodeICalendar(record, "copy", {}, error);
        PimRecord again;
        EXPECT(decodeICalendar(copy, PimKind::calendar, again, error) && again.fields["repeatUntil"] == item.last);
    }
}

void testRepeatEnds() {
    const QByteArray start = "DTSTART;TZID=America/Toronto:20260302T091500\r\nDTEND;TZID=America/Toronto:20260302T100000\r\nSUMMARY:Class\r\n";
    const struct {
        QByteArray end;
        QString expected;
    } ends[]{{"COUNT=5", "COUNT=5"}, {"UNTIL=20260402T035959Z", "UNTIL=20260402T035959Z"}, {"UNTIL=20260330T131500Z", "UNTIL=20260330T131500Z"}};
    for (const auto& end : ends) {
        StoreProvider store(PimKind::calendar);
        StoreSync sync(store);
        const auto rule = [&] {
            const auto lines = storedLines(store.texts["class"], "RRULE:");
            EXPECT(lines.size() == 1);
            return lines[0] + ';';
        };
        const auto edit = [&](const std::map<std::string, std::string>& values) {
            sync.edit(values);
            EXPECT(sync.apply().completed == 1 && sync.settled());
        };
        store.put("class", calendarText(start + "RRULE:FREQ=WEEKLY;" + end.end + "\r\nEXDATE;TZID=America/Toronto:20260330T091500\r\n"));
        EXPECT(sync.apply().completed == 1 && sync.settled());
        EXPECT(sync.only().fields.at("repeatUntil") == "2026-03-30" && sync.only().fields.at("exceptions") == "2026-03-30");
        // Edits that leave the end alone.
        edit({{"note", "Bring a pen"}});
        EXPECT(rule().contains(end.expected + ';'));
        edit({{"exceptions", "2026-03-16,2026-03-30"}});
        EXPECT(rule().contains(end.expected + ';') && storedLines(store.texts["class"], "EXDATE").size() == 2);
        edit({{"startTime", "09:00"}, {"endTime", "09:45"}});
        EXPECT(rule().contains(end.expected + ';'));
        EXPECT((storedLines(store.texts["class"], "EXDATE") == QStringList{"EXDATE;TZID=America/Toronto:20260316T090000",
                                                                         "EXDATE;TZID=America/Toronto:20260330T090000"}));
        // Windows Mobile sends the rule again without the count and with its own first weekday.
        edit({{"repeatOccurrences", {}}, {"repeatWeekStart", "0"}, {"location", "Room 2"}});
        EXPECT(rule().contains(end.expected + ';'));
        if (end.end == "COUNT=5") edit({{"repeatOccurrences", "5"}});

        // Palm keeps the old count beside a new end date.
        edit({{"repeatUntil", "2026-04-15"}});
        EXPECT(!rule().contains("COUNT") && rule().contains("UNTIL=20260415T130000Z;"));
        edit({{"note", "Bring two pens"}});
        EXPECT(!rule().contains("COUNT") && rule().contains("UNTIL=20260415T130000Z;"));
        edit({{"repeatUntil", {}}});
        EXPECT(!rule().contains("COUNT") && !rule().contains("UNTIL"));
        edit({{"note", {}}});
        EXPECT(!rule().contains("COUNT") && !rule().contains("UNTIL"));
        // An event with an old count can still be added to another source.
        EXPECT(store.projected(store.book, sync.only()));
    }
    // 0.5.0 saved an end date between two occurrences as it was.
    {
        StoreProvider store(PimKind::calendar);
        StoreSync sync(store);
        store.put("class", calendarText("DTSTART;VALUE=DATE:20260302\r\nSUMMARY:Class\r\nRRULE:FREQ=WEEKLY;UNTIL=20260403\r\n"));
        sync.apply();
        sync.edit({{"repeatUntil", "2026-04-03"}});
        auto saved = QString::fromStdString(sync.local.DeviceValue("frondly:desktop-pim", "state-v1"));
        EXPECT(saved.count("2026-03-30") == 2);
        std::string failure;
        EXPECT(sync.local.SetDeviceValue("frondly:desktop-pim", "state-v1", saved.replace("2026-03-30", "2026-04-03").toStdString(), &failure));
        EXPECT(sync.settled());
        sync.edit({{"note", "Edited"}});
        EXPECT(sync.apply().completed == 1 && sync.settled() && store.texts["class"].contains("Edited"));
        EXPECT(storedLines(store.texts["class"], "RRULE:")[0].contains("UNTIL=20260403"));
    }
    // A daily rule with the same count would end on another day.
    PimRecord record;
    QString error;
    const auto text = calendarText(start + "RRULE:FREQ=WEEKLY;COUNT=5\r\n");
    EXPECT(decodeICalendar(text, PimKind::calendar, record, error));
    record.fields["repeatType"] = "1";
    record.fields["repeatOn"] = "0";
    const auto daily = storedLines(encodeICalendar(record, {}, text, error), "RRULE:");
    EXPECT(daily.size() == 1 && daily[0].contains("UNTIL=20260330T131500Z") && !daily[0].contains("COUNT"));
}

void testZonePrefixes() {
    for (const QByteArray prefix : {"/freeassociation.sourceforge.net/", "/freeassociation.sourceforge.net/Tzfile/",
                                    "/softwarestudio.org/Olson_20011030_5/", "/citadel.org/20070227_1/"}) {
        const auto zone = ";TZID=" + prefix + "America/Toronto:";
        const auto text = calendarText("DTSTART" + zone + "20260302T091500\r\nDTEND" + zone + "20260302T100000\r\n"
            "RRULE:FREQ=WEEKLY;UNTIL=20260331T035959Z\r\nEXDATE" + zone + "20260316T091500\r\nSUMMARY:Class\r\n");
        PimRecord record;
        QString error;
        if (!decodeICalendar(text, PimKind::calendar, record, error)) std::cerr << prefix.toStdString() << error.toStdString() << '\n';
        EXPECT(decodeICalendar(text, PimKind::calendar, record, error));
        EXPECT(record.fields["startTime"] == "09:15" && record.fields["exceptions"] == "2026-03-16" && record.fields["repeatUntil"] == "2026-03-30");
        // A write keeps the name that the calendar has a definition for.
        record.fields["startTime"] = "09:30";
        record.fields["exceptions"] = "2026-03-16,2026-03-23";
        const auto edited = encodeICalendar(record, {}, text, error);
        const auto name = QString::fromLatin1(zone);
        EXPECT(storedLines(edited, "DTSTART") == QStringList{"DTSTART" + name + "20260302T093000"});
        EXPECT(storedLines(edited, "DTEND") == QStringList{"DTEND" + name + "20260302T100000"});
        EXPECT((storedLines(edited, "EXDATE") == QStringList{"EXDATE" + name + "20260316T093000", "EXDATE" + name + "20260323T093000"}));
    }
    for (const QByteArray other : {"/example.test/America/Toronto", "/freeassociation.sourceforge.net/Not/AZone", "/softwarestudio.org/America/Toronto"}) {
        PimRecord record;
        QString error;
        const auto text = calendarText("DTSTART;TZID=" + other + ":20260302T091500\r\nDTEND;TZID=" + other + ":20260302T100000\r\n");
        EXPECT(!decodeICalendar(text, PimKind::calendar, record, error) && !error.isEmpty());
    }
}

// Two sources used in turn with one profile.
void testOtherSource() {
    StoreProvider first(PimKind::contacts), second(PimKind::contacts);
    second.account = "second";
    StoreSync sync(first);
    const auto ledger = [&] { return sync.local.DeviceValue("frondly:desktop-pim", "state-v1"); };
    const auto use = [&](StoreProvider& store) {
        auto source = sync.source;
        source.account = store.account;
        check(storeSource(sync.profile, PimKind::contacts, source));
        return source;
    };
    const auto look = [&](StoreProvider& store, bool deletions = false) {
        const auto source = use(store);
        const auto before = ledger();
        Preview shown;
        check(previewSync(sync.profile, source, store, deletions, shown));
        EXPECT(ledger() == before);
        return shown;
    };
    const auto run = [&](StoreProvider& store, const Choices& choices = {}, bool deletions = false) {
        const auto shown = look(store, deletions);
        Outcome outcome;
        check(applySync(sync.profile, use(store), store, deletions, shown.ticket, outcome, choices));
        // The checks 0.5.0 makes when it opens the ledger.
        const auto state = QJsonDocument::fromJson(QByteArray::fromStdString(ledger())).object();
        EXPECT(state["version"].toInt() == 1);
        for (const auto& value : state["links"].toObject()) {
            const auto row = value.toObject();
            EXPECT(row["scope"].toString().size() == 64 && row["remote"].isString() && row["localBase"].isObject() &&
                   row["remoteBase"].isObject() && row["revision"].isString());
            EXPECT(!row["remote"].toString().isEmpty() || row["pending"].toObject()["operation"].toString() == "create");
        }
        return outcome;
    };

    for (const char* name : {"Same", "Edited", "Only", "Renamed", "Gone"}) sync.add({{"firstName", name}, {"note", name}});
    EXPECT(run(first).completed == 5 && first.texts.size() == 5 && !look(first).otherSource);
    // These never get a reply.
    first.faults["Only"] = {Status::unconfirmed, false};
    sync.change("Only", "note", "Unconfirmed edit");
    sync.add({{"firstName", "Lost"}});
    first.faults["Lost"] = {Status::unconfirmed, false};
    EXPECT(run(first).skipped.size() == 2);
    const auto oldTexts = first.texts;

    // The new address has some of the same records.
    second.card("same", "Same", "NOTE:Same\r\n");
    second.card("edited", "Edited", "NOTE:Desktop\r\n");
    second.card("renamed", "Renamed", "NOTE:Renamed\r\n");
    second.card("gone", "Gone", "NOTE:Gone\r\n");
    second.card("new", "New");
    auto shown = look(second);
    EXPECT(shown.otherSource == 6 && shown.relinked == 3 && shown.links == 3);
    EXPECT(shown.toFrondly == 1 && !shown.toDesktop && !shown.deletions && shown.conflicts.size() == 1);
    EXPECT(itemNamed(shown, "Same").action == Item::Action::link && !itemNamed(shown, "Same").reason.isEmpty());
    EXPECT(itemNamed(shown, "Only").action == Item::Action::skip && itemNamed(shown, "Only").reason.contains("unconfirmed"));
    EXPECT(offered(itemNamed(shown, "Lost")) == QList{Choice::keepFrondly});
    // Going back without a sync changes nothing.
    shown = look(first);
    EXPECT(!shown.otherSource && !shown.toFrondly && !shown.deletions && shown.toDesktop == 2);

    second.attempts.clear();
    EXPECT(run(second, {{itemNamed(look(second), "Edited").key, Choice::keepDesktop}}).completed == 5);
    EXPECT(second.attempts.isEmpty() && second.texts.size() == 5 && sync.count() == 7);
    shown = look(second, true);
    EXPECT(!shown.hasChanges() && shown.conflicts.isEmpty() && shown.otherSource == 2 && !shown.relinked);
    // A record moves over when that is chosen, and a refusal leaves its old link.
    second.faults["Lost"] = {Status::rejected, false};
    EXPECT(run(second, {{itemNamed(look(second), "Lost").key, Choice::keepFrondly}}).completed == 0);
    second.faults.clear();
    EXPECT(itemNamed(look(second), "Lost").reason.contains("unconfirmed"));
    EXPECT(run(second, {{itemNamed(look(second), "Lost").key, Choice::keepFrondly}}).completed == 1 && second.texts.size() == 6);
    EXPECT(first.texts == oldTexts);

    // Changes made while the second source is in use.
    sync.change("Renamed", "firstName", "Another name");
    second.texts.remove("gone");
    EXPECT(run(second, {}, true).completed == 2 && sync.count() == 6);
    shown = look(first, true);
    EXPECT(!shown.deletions && !shown.toFrondly && shown.conflicts.size() == 3);
    for (const char* name : {"Gone", "Another name", "Edited"})
        EXPECT(itemNamed(shown, name).action == Item::Action::conflict &&
               (offered(itemNamed(shown, name)) == QList{Choice::keepFrondly, Choice::keepDesktop}));
    EXPECT(itemNamed(shown, "Lost").action == Item::Action::addDesktop && itemNamed(shown, "Only").action == Item::Action::changeDesktop);
    EXPECT(itemNamed(shown, "Same").action == Item::Action::link && itemNamed(shown, "New").action == Item::Action::skip);
    // The unconfirmed create goes out again under its own key.
    first.faults.clear();
    QStringList keys;
    first.writing = [&](const WriteRequest& request) { if (request.retry) keys << request.createKey; };
    EXPECT(run(first, {{itemNamed(shown, "Gone").key, Choice::keepDesktop},
                       {itemNamed(shown, "Another name").key, Choice::keepFrondly},
                       {itemNamed(shown, "Edited").key, Choice::keepFrondly}}).skipped.isEmpty());
    EXPECT(keys.size() == 2 && first.texts.size() == 6 && sync.count() == 7);
    shown = look(first, true);
    EXPECT(!shown.hasChanges() && shown.conflicts.isEmpty() && shown.otherSource == 1);
    // Back in use, a deletion counts again.
    sync.remove("Same");
    EXPECT(look(first, true).deletions == 1 && run(first, {}, true).completed == 1 && first.texts.size() == 5);
    shown = look(second, true);
    EXPECT(!shown.deletions && !shown.toFrondly && itemNamed(shown, "Same").action == Item::Action::conflict);

    // 0.5.0 linked a record of the first source again, because it doesn't see the older link.
    const auto id = sync.add({{"firstName", "Twin"}}).id;
    auto state = QJsonDocument::fromJson(QByteArray::fromStdString(ledger())).object();
    auto links = state["links"].toObject();
    for (const auto& key : links.keys()) {
        const auto row = links[key].toObject();
        auto other = row["others"].toObject().begin().value().toObject();
        if (row["others"].toObject().isEmpty() || other["remote"].toString().isEmpty()) continue;
        other.remove("away");
        links[QString::number(id)] = other;
        break;
    }
    state["links"] = links;
    std::string error;
    EXPECT(links.contains(QString::number(id)) &&
           sync.local.SetDeviceValue("frondly:desktop-pim", "state-v1", QJsonDocument(state).toJson().toStdString(), &error));
    look(first);
    look(second);
}

// An edit made while another source was in use only goes to this one when that is chosen.
void testOtherSourceEdits() {
    StoreProvider first(PimKind::contacts), second(PimKind::contacts);
    second.account = "second";
    StoreSync sync(first);
    const auto use = [&](StoreProvider& store) {
        auto source = sync.source;
        source.account = store.account;
        check(storeSource(sync.profile, PimKind::contacts, source));
        return source;
    };
    const auto look = [&](StoreProvider& store) {
        Preview shown;
        check(previewSync(sync.profile, use(store), store, true, shown));
        return shown;
    };
    const auto run = [&](StoreProvider& store, const Choices& choices = {}) {
        Outcome outcome;
        const auto ticket = look(store).ticket;
        store.attempts.clear();
        check(applySync(sync.profile, use(store), store, true, ticket, outcome, choices));
        return outcome;
    };
    const auto noteOf = [&](const char* name) { return sync.find(name).fields.at("note"); };
    const auto edit = [](StoreProvider& store, const QByteArray& name, const QByteArray& note) {
        for (const auto& id : store.texts.keys())
            if (store.texts[id].contains("FN:" + name + "\r\n")) return store.card(id, name, "NOTE:" + note + "\r\n");
        EXPECT(false);
    };

    const QList<const char*> linked{"There", "Here", "Alike", "Desktop", "Waiting", "Landed", "Lost"};
    for (const char* name : linked) sync.add({{"firstName", name}, {"note", "Old"}});
    EXPECT(run(first).completed == linked.size());
    // Writes to the first source that never get a reply. Some of them arrive.
    for (const char* name : {"Waiting", "Landed", "Lost"}) sync.change(name, "note", "Sent");
    for (const char* name : {"New waiting", "New landed", "New lost"}) sync.add({{"firstName", name}, {"note", "Sent"}});
    for (const char* name : {"Waiting", "Lost", "New waiting", "New lost"}) first.faults[name] = {Status::unconfirmed, false};
    for (const char* name : {"Landed", "New landed"}) first.faults[name] = {Status::unconfirmed, true};
    // Each run stops at the third one.
    for (int i = 0; i < 2; ++i) {
        const auto ticket = look(first).ticket;
        Outcome outcome;
        EXPECT(applySync(sync.profile, use(first), first, true, ticket, outcome).status == Status::unconfirmed);
    }
    first.faults.clear();

    int number = 0;
    for (const auto& record : sync.local.PimRecords(PimKind::contacts))
        second.card("card-" + QString::number(++number), record.fields.at("firstName").c_str(),
                    "NOTE:" + QByteArray::fromStdString(record.fields.at("note")) + "\r\n");
    EXPECT(look(second).relinked == 10 && run(second).completed == 10 && second.attempts.isEmpty());
    for (const char* name : {"There", "Alike", "Landed", "Lost", "New landed", "New lost"}) edit(second, name, "Second");
    EXPECT(run(second).completed == 6 && noteOf("There") == "Second");
    sync.change("Here", "note", "Frondly");
    EXPECT(run(second).completed == 1);
    edit(first, "Alike", "Second");
    edit(first, "Desktop", "First");

    // Nothing from the second source is written, however often the choice is left.
    const auto reached = [&](const QByteArray& text) {
        int count = 0;
        for (const auto& card : first.texts) count += card.contains(text);
        return count;
    };
    EXPECT(reached("Second") == 1);
    for (int i = 0; i < 4; ++i) {
        const auto shown = look(first);
        for (const char* name : {"There", "Here", "Lost"}) {
            const auto item = itemNamed(shown, name);
            EXPECT(item.action == Item::Action::conflict && item.reason == "Changed while another source was in use." && !item.otherSource);
            EXPECT((offered(item) == QList{Choice::keepFrondly, Choice::keepDesktop}));
        }
        EXPECT(addOtherSource(shown).isEmpty());
        if (!i) {
            EXPECT(itemNamed(shown, "Alike").action == Item::Action::link && itemNamed(shown, "Desktop").action == Item::Action::changeLocal);
            // The writes from before the switch are still finished.
            EXPECT(itemNamed(shown, "Waiting").action == Item::Action::changeDesktop);
            EXPECT(itemNamed(shown, "New waiting").action == Item::Action::addDesktop);
        }
        EXPECT(run(first).skipped.isEmpty() && (i == 0 || first.attempts.isEmpty()));
        EXPECT(reached("Second") == 1 && !reached("Frondly") && noteOf("There") == "Second" && noteOf("Lost") == "Second");
    }
    EXPECT(noteOf("Desktop") == "First" && first.texts.size() == 10 && reached("Sent") == 5);
    auto shown = look(first);
    EXPECT(!shown.hasChanges() && shown.conflicts.size() == 6);
    for (const char* name : {"Landed", "New landed", "New lost"})
        EXPECT(itemNamed(shown, name).reason == "Changed while another source was in use.");

    // A chosen write is sent until it is confirmed, and a refused one asks again.
    first.faults["There"] = {Status::rejected, false};
    first.faults["Here"] = {Status::unconfirmed, false};
    EXPECT(run(first, {{itemNamed(shown, "There").key, Choice::keepFrondly}, {itemNamed(shown, "Here").key, Choice::keepFrondly}}).skipped.size() == 2);
    first.faults.clear();
    shown = look(first);
    EXPECT(itemNamed(shown, "There").action == Item::Action::conflict && itemNamed(shown, "Here").action == Item::Action::changeDesktop);
    Choices choices;
    for (const char* name : {"There", "Landed", "Lost"}) choices.insert(itemNamed(shown, name).key, Choice::keepFrondly);
    for (const char* name : {"New landed", "New lost"}) choices.insert(itemNamed(shown, name).key, Choice::keepDesktop);
    EXPECT(run(first, choices).completed == 6);
    EXPECT(reached("Second") == 4 && reached("Frondly") == 1 && noteOf("New lost") == "Sent" && noteOf("New landed") == "Sent");
    EXPECT(!look(first).hasChanges() && look(first).conflicts.isEmpty());
    // Back in use, an edit goes out by itself.
    sync.change("There", "note", "Again");
    EXPECT(look(first).toDesktop == 1 && run(first).completed == 1 && reached("Again") == 1);

    // A read-only source can still replace the edit.
    run(second);
    sync.change("Alike", "note", "Frondly");
    run(second);
    first.book.writable = false;
    EXPECT(offered(itemNamed(look(first), "Alike")) == QList{Choice::keepDesktop});
}

// One choice for every record that only waits because another source has it.
void testAddOtherSource() {
    StoreProvider first(PimKind::contacts), second(PimKind::contacts), third(PimKind::contacts);
    second.account = "second";
    third.account = "third";
    StoreSync sync(first);
    const auto use = [&](StoreProvider& store) {
        auto source = sync.source;
        source.account = store.account;
        check(storeSource(sync.profile, PimKind::contacts, source));
        return source;
    };
    const auto look = [&](StoreProvider& store, bool deletions = false) {
        Preview shown;
        check(previewSync(sync.profile, use(store), store, deletions, shown));
        return shown;
    };
    const auto run = [&](StoreProvider& store, const Choices& choices, bool deletions = false) {
        Outcome outcome;
        check(applySync(sync.profile, use(store), store, deletions, look(store, deletions).ticket, outcome, choices));
        return outcome;
    };
    for (const char* name : {"One", "Two", "Three", "Similar", "Pending", "Dropped", "Removed"})
        sync.add({{"firstName", name}, {"note", name}});
    run(first, {});
    // Two changes that never get a reply. One of them is discarded.
    for (const char* name : {"Pending", "Dropped"}) {
        first.faults[name] = {Status::unconfirmed, false};
        sync.change(name, "note", "Edited");
    }
    run(first, {});
    run(first, {{itemNamed(look(first), "Dropped").key, Choice::discard}});
    first.faults.clear();
    sync.remove("Removed");
    sync.add({{"firstName", "Fresh"}});
    second.card("similar", "Similar", "NOTE:Desktop\r\n");
    second.card("new", "New");

    for (const bool deletions : {false, true}) {
        const auto shown = look(second, deletions);
        const auto all = addOtherSource(shown);
        EXPECT(all.size() == 3);
        for (const char* name : {"One", "Two", "Three"}) EXPECT(all.value(itemNamed(shown, name).key, Choice::discard) == Choice::keepFrondly);
        for (const char* name : {"Similar", "Pending", "Dropped", "Fresh", "New"}) EXPECT(!all.contains(itemNamed(shown, name).key));
        for (const auto& item : shown.conflicts + shown.items)
            for (const auto& option : item.options) EXPECT(!all.contains(item.key) || !option.deletes);
        // They can still be added one by one.
        for (const char* name : {"Pending", "Dropped"}) EXPECT(offered(itemNamed(shown, name)) == QList{Choice::keepFrondly});
    }
    EXPECT(second.attempts.isEmpty());

    // One is changed back afterwards.
    auto choices = addOtherSource(look(second));
    choices.remove(itemNamed(look(second), "Two").key);
    run(second, choices);
    EXPECT((QSet<QString>(second.attempts.begin(), second.attempts.end()) == QSet<QString>{"One", "Three", "Fresh"}));
    auto shown = look(second);
    EXPECT(addOtherSource(shown).size() == 1 && addOtherSource(shown).contains(itemNamed(shown, "Two").key));

    // The unconfirmed change is still at the first source when the record moves on to a third one.
    run(second, {{itemNamed(shown, "Pending").key, Choice::keepFrondly}, {itemNamed(shown, "Dropped").key, Choice::keepFrondly}});
    shown = look(third);
    EXPECT(itemNamed(shown, "Pending").reason.contains("unconfirmed") && itemNamed(shown, "Dropped").reason.contains("discarded"));
    const auto all = addOtherSource(shown);
    EXPECT(all.contains(itemNamed(shown, "One").key) && !all.contains(itemNamed(shown, "Pending").key) &&
           !all.contains(itemNamed(shown, "Dropped").key));

    // A read-only source takes none.
    third.book.writable = false;
    EXPECT(addOtherSource(look(third)).isEmpty());
}

// A discarded change stays discarded at its own source and doesn't reach the other one.
void testOtherSourceDiscard() {
    StoreProvider first(PimKind::contacts), second(PimKind::contacts);
    second.account = "second";
    StoreSync here(first);
    auto other = here.source;
    other.account = second.account;
    here.add({{"firstName", "Ann"}, {"note", "Old"}});
    here.apply();
    here.change("Ann", "note", "Edited");
    first.faults["Ann"] = {Status::unconfirmed, false};
    here.apply();
    EXPECT(here.apply({{here.preview().items[0].key, Choice::discard}}).completed == 1);
    first.faults.clear();
    second.card("ann", "Ann", "NOTE:Edited\r\n");
    check(storeSource(here.profile, PimKind::contacts, other));
    Preview shown;
    Outcome outcome;
    check(previewSync(here.profile, other, second, false, shown));
    EXPECT(shown.links == 1 && shown.relinked == 1 && !shown.toDesktop);
    check(applySync(here.profile, other, second, false, shown.ticket, outcome));
    check(storeSource(here.profile, PimKind::contacts, here.source));
    const auto attempts = first.attempts.size();
    shown = here.preview();
    EXPECT(!shown.hasChanges() && shown.items.size() == 1 && shown.items[0].reason.contains("discarded"));
    here.apply();
    EXPECT(first.attempts.size() == attempts && second.attempts.isEmpty());
}

void testPairs() {
    // Only differences the desktop can't hold.
    {
        StoreProvider store(PimKind::contacts);
        StoreSync sync(store);
        const auto added = sync.add({{"firstName", "Ann"}, {"phone1", "111"}, {"phone4", "444"}, {"phoneLabel1", "0"}, {"phoneLabel2", "1"},
                                     {"phoneLabel3", "2"}, {"phoneLabel4", "7"}, {"displayPhone", "3"}, {"company", ""}, {"custom2", "Palm"}});
        sync.add({{"company", "Only a company"}});
        sync.add({{"firstName", "Bea"}, {"phone1", "222"}, {"phoneLabel1", "0"}});
        sync.add({{"firstName", "Cat"}}, "Friends");
        store.card("ann", "Ann", "TEL;TYPE=CELL:444\r\nTEL;TYPE=WORK:111\r\n");
        store.card("company", "Only a company", "ORG:Only a company\r\n");
        store.card("bea", "Bea", "TEL;TYPE=home:222\r\n");
        store.card("cat", "Cat");
        const auto shown = sync.preview();
        EXPECT(shown.links == 2 && !shown.toFrondly && !shown.toDesktop && shown.conflicts.size() == 2);
        EXPECT(itemNamed(shown, "Bea").action == Item::Action::conflict && itemNamed(shown, "Cat").action == Item::Action::conflict);
        EXPECT(sync.apply().completed == 2 && store.attempts.isEmpty() && sync.find("Ann").fields == added.fields);
        // The gaps still line up after linking.
        store.card("ann", "Ann", "TEL;TYPE=CELL:4444\r\nTEL;TYPE=WORK:111\r\n");
        EXPECT(sync.apply().completed == 1 && sync.find("Ann").fields.at("phone4") == "4444" && sync.find("Ann").fields.at("phone1") == "111");
    }
    {
        StoreProvider store(PimKind::calendar);
        StoreSync sync(store);
        const auto event = [](const QByteArray& uid, const QByteArray& lines) {
            return "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Test//EN\r\nBEGIN:VEVENT\r\nUID:" + uid +
                "\r\nDTSTAMP:20260301T120000Z\r\n" + lines + "END:VEVENT\r\nEND:VCALENDAR\r\n";
        };
        sync.add({{"summary", "Holiday"}, {"date", "2026-03-02"}, {"startTime", ""}, {"endTime", ""}});
        sync.add({{"summary", "Class"}, {"date", "2026-03-02"}, {"startTime", "09:00"}, {"endTime", "10:00"}, {"repeatType", "2"},
                  {"repeatInterval", "1"}, {"repeatOn", "2"}, {"repeatWeekStart", "0"}, {"repeatUntil", "2026-03-16"}});
        sync.add({{"summary", "Meeting"}, {"date", "2026-03-02"}, {"startTime", "11:00"}, {"endTime", "12:00"}});
        store.put("holiday", event("holiday", "DTSTART;VALUE=DATE:20260302\r\nDTEND;VALUE=DATE:20260303\r\nSUMMARY:Holiday\r\n"));
        store.put("class", event("class", "DTSTART:20260302T090000\r\nDTEND:20260302T100000\r\nRRULE:FREQ=WEEKLY;COUNT=3\r\nSUMMARY:Class\r\n"));
        const auto guests = event("meeting", "DTSTART:20260302T110000\r\nDTEND:20260302T120000\r\nSUMMARY:Meeting\r\n"
                                             "ATTENDEE:mailto:guest@example.test\r\n");
        store.put("meeting", guests);
        store.put("party", event("party", "DTSTART:20260302T110000\r\nDTEND:20260302T120000\r\nSUMMARY:Party\r\n"
                                          "ATTENDEE:mailto:guest@example.test\r\n"));
        const auto shown = sync.preview();
        EXPECT(shown.links == 2 && !shown.toDesktop && !shown.toFrondly && shown.conflicts.size() == 1);
        // A meeting with guests can be kept beside the handheld's event, and is never written.
        EXPECT(offered(shown.conflicts[0]) == QList{Choice::keepBoth});
        EXPECT(itemNamed(shown, "Party, 2026-03-02").reason.contains("guests"));
        EXPECT(sync.apply({{shown.conflicts[0].key, Choice::keepBoth}}).completed == 3);
        EXPECT(store.texts["meeting"] == guests && store.texts.size() == 5 && sync.count() == 3);
        EXPECT(!sync.preview().hasChanges() && sync.preview().conflicts.isEmpty());
    }

    // Each choice for records with the same name.
    for (const auto choice : {Choice::keepFrondly, Choice::keepDesktop, Choice::keepBoth}) {
        StoreProvider store(PimKind::contacts);
        StoreSync sync(store);
        sync.add({{"firstName", "Sam"}, {"note", "Handheld"}, {"phone2", "222"}, {"phoneLabel2", "1"}, {"custom1", "Palm"}});
        store.card("sam", "Sam", "NOTE:Desktop\r\nTEL;TYPE=work:111\r\n");
        const auto shown = sync.preview();
        EXPECT(!shown.hasChanges() && shown.conflicts.size() == 1);
        EXPECT((offered(shown.conflicts[0]) == QList{Choice::keepFrondly, Choice::keepDesktop, Choice::keepBoth}));
        if (choice == Choice::keepFrondly) {
            // Neither side is touched while the chosen write is refused or unconfirmed.
            const auto text = store.texts["sam"];
            store.faults["Sam"] = {Status::rejected, false};
            sync.apply({{shown.conflicts[0].key, choice}});
            EXPECT((offered(sync.preview().conflicts[0]) == offered(shown.conflicts[0])));
            store.faults["Sam"] = {Status::unconfirmed, false};
            sync.apply({{shown.conflicts[0].key, choice}});
            store.faults.clear();
            EXPECT(store.texts["sam"] == text && sync.preview().toDesktop == 1 && sync.apply().completed == 1);
        } else {
            EXPECT(sync.apply({{shown.conflicts[0].key, choice}}).completed == (choice == Choice::keepBoth ? 2 : 1));
        }
        const int records = choice == Choice::keepBoth ? 2 : 1;
        EXPECT(sync.settled() && store.texts.size() == records && sync.count() == records);
        const auto text = store.texts["sam"];
        if (choice == Choice::keepFrondly)
            EXPECT(text.contains("Handheld") && text.contains("222") && !text.contains("111"));
        if (choice == Choice::keepDesktop)
            EXPECT(sync.only().fields.at("note") == "Desktop" && sync.only().fields.at("custom1") == "Palm" &&
                   slotsOf(sync.only()).size() == 1);
    }

    // More than one of each. Uneven copies are linked by hand.
    StoreProvider store(PimKind::contacts);
    StoreSync sync(store);
    for (const char* note : {"1", "1", "2"}) sync.add({{"firstName", "Lee"}, {"note", note}});
    store.card("one", "Lee", "NOTE:1\r\n");
    store.card("two", "Lee", "NOTE:2\r\n");
    auto shown = sync.preview();
    EXPECT(shown.links == 1 && shown.conflicts.size() == 2 && !shown.toDesktop);
    EXPECT((offered(shown.conflicts[0]) == QList{Choice::link, Choice::keepBoth}));
    EXPECT(sync.apply({{shown.conflicts[0].key, Choice::link}, {shown.conflicts[1].key, Choice::link}}, false, Status::conflict).completed == 0);
    EXPECT(sync.apply({{shown.conflicts[0].key, Choice::link}, {shown.conflicts[1].key, Choice::keepBoth}}).completed == 3);
    EXPECT(sync.settled() && store.texts.size() == 3 && sync.count() == 3);

    // Read-only: nothing is sent, and a separate desktop record can still be imported.
    StoreProvider fixed(PimKind::contacts);
    fixed.book.writable = fixed.book.deletable = false;
    StoreSync reader(fixed);
    reader.add({{"firstName", "Kim"}, {"note", "Mine"}});
    fixed.card("kim", "Kim", "NOTE:Theirs\r\n");
    shown = reader.preview();
    EXPECT((offered(shown.conflicts[0]) == QList{Choice::keepDesktop, Choice::keepBoth}));
    EXPECT(reader.apply({{shown.conflicts[0].key, Choice::keepBoth}}).completed == 1 && reader.count() == 2 && fixed.attempts.isEmpty());
    EXPECT(!reader.preview().hasChanges() && reader.preview().conflicts.isEmpty());
}

#endif

}  // namespace

// A ledger saved by 0.5.0, with an edit and a create that lost their replies.
const char oldLedger[] =
    R"({"links":{"1":{"localBase":{"archived":false,"category":"","deleted":false,"extras":{},"fields":{"firstName":")"
    R"(Edited","phone3":"333","phoneLabel3":"7"},"secret":false},"pending":{"createKey":"","operation":"update","reco)"
    R"(rd":{"archived":false,"category":"","deleted":false,"extras":{},"fields":{"firstName":"Edited","phone3":"333",)"
    R"("phoneLabel3":"7","title":"Boss"},"secret":false}},"remote":"created-1","remoteBase":{"archived":false,"catego)"
    R"(ry":"","deleted":false,"extras":{},"fields":{"firstName":"Edited","phone3":"333","phoneLabel3":"7"},"secret":f)"
    R"(alse},"revision":"1","scope":"46c002966a07fe4d87c315c6d66c2e54672d98c0598f72814ebf477b9cbc57e4"},"2":{"localBa)"
    R"(se":{"archived":false,"category":"","deleted":false,"extras":{},"fields":{"firstName":"Done"},"secret":false},)"
    R"("remote":"created-2","remoteBase":{"archived":false,"category":"","deleted":false,"extras":{},"fields":{"first)"
    R"(Name":"Done"},"secret":false},"revision":"1","scope":"46c002966a07fe4d87c315c6d66c2e54672d98c0598f72814ebf477b)"
    R"(9cbc57e4"},"3":{"localBase":{"archived":false,"category":"","deleted":false,"extras":{},"fields":{"firstName":)"
    R"("New"},"secret":false},"pending":{"createKey":"175dcc0e-0cfd-42fa-92ef-113dcb0b60c1","operation":"create","rec)"
    R"(ord":{"archived":false,"category":"","deleted":false,"extras":{},"fields":{"firstName":"New"},"secret":false}})"
    R"(,"remote":"","remoteBase":{},"revision":"","scope":"46c002966a07fe4d87c315c6d66c2e54672d98c0598f72814ebf477b9c)"
    R"(bc57e4"}},"sources":{"contacts":{"account":"account-one","collection":"book","delete":true,"kind":"contacts",")"
    R"(label":"Test book","provider":"test","settings":{},"write":true}},"version":1})";

void testOldLedger() {
    QTemporaryDir root;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo info;
    frondSync::SyncProfile local;
    std::string error;
    EXPECT(root.isValid() && library.Open(root.path().toStdString(), error) && library.CreateProfile("Old", info, error));
    EXPECT(local.Open(library.ProfilePath(info), error));
    PimRecord edited, done, added;
    edited.kind = done.kind = added.kind = PimKind::contacts;
    edited.fields = {{"firstName", "Edited"}, {"phone3", "333"}, {"phoneLabel3", "7"}};
    done.fields = {{"firstName", "Done"}};
    added.fields = {{"firstName", "New"}};
    FakeProvider remote;
    remote.records.insert("created-1", {"created-1", "1", edited});
    remote.records.insert("created-2", {"created-2", "1", done});
    remote.counter = 2;
    edited.fields["title"] = "Boss";
    for (auto* record : {&edited, &done, &added}) EXPECT(local.SavePimRecord(*record, error));
    EXPECT(edited.id == 1 && done.id == 2 && added.id == 3);
    EXPECT(local.SetDeviceValue("frondly:desktop-pim", "state-v1", oldLedger, &error));

    const Profile profile{root.path(), info.id};
    std::optional<Source> source;
    check(readSource(profile, PimKind::contacts, source));
    EXPECT(source && source->account == remote.account);
    const auto shown = preview(profile, *source, remote);
    EXPECT(shown.toDesktop == 2 && !shown.toFrondly && !shown.skipped && shown.conflicts.isEmpty());
    for (const auto& item : shown.items) EXPECT(item.options.size() == 1 && item.options[0].choice == Choice::discard);
    apply(profile, *source, remote, shown, 2);
    EXPECT(remote.writes == 2 && remote.creates.keys() == QStringList{"175dcc0e-0cfd-42fa-92ef-113dcb0b60c1"});
    EXPECT(remote.records["created-1"].record.fields.at("title") == "Boss" && remote.records.size() == 3);
    const auto after = preview(profile, *source, remote);
    EXPECT(!after.hasChanges() && after.conflicts.isEmpty() && !after.skipped);
}

void testRecordText() {
    QLocale::setDefault(QLocale::c());
    PimRecord record;
    record.kind = PimKind::contacts;
    record.category = "Work";
    record.fields = {{"firstName", "Ann"}, {"phone1", "555"}, {"phoneLabel1", "7"}, {"phoneLabel2", "1"}, {"phone3", "556"},
                     {"phoneLabel3", "9"}, {"street2", "1 Main"}, {"displayPhone", "1"},
                     {"birthdayOptions", "3"}, {"birthdayReminder", "5"}, {"company", ""}, {"mystery", "x"}};
    EXPECT(recordText(record) == "Category: Work\nFirst name: Ann\nPhone or email 1: 555 (Mobile)\n"
                                 "Phone or email 3: 556 (Custom 9)\nStreet (2): 1 Main\nmystery: x");

    PimRecord task;
    task.kind = PimKind::tasks;
    task.fields = {{"summary", "Call"}, {"complete", "0"}};
    auto done = task;
    done.fields["complete"] = "1";
    EXPECT(recordText(task) == "Summary: Call" && recordText(task, &task) == "Summary: Call");
    EXPECT(recordText(task, &done) == "Summary: Call\nCompleted: No" && recordText(done, &task) == "Summary: Call\nCompleted: Yes");

    PimRecord event;
    event.kind = PimKind::calendar;
    event.fields = {{"summary", "Class"}, {"alarmAdvance", "2"}, {"alarmUnit", "1"}, {"repeatType", "2"},
                    {"repeatInterval", "1"}, {"repeatOn", "10"}, {"repeatWeekStart", "1"}};
    EXPECT(recordText(event) == "Summary: Class\nReminder: 2 h before\nRepeats: Weekly\nRepeats on: Monday, Wednesday");
    auto other = event;
    other.fields["repeatInterval"] = "2";
    EXPECT(recordText(event, &other).contains("Repeat interval: 1") && recordText(other, &event).contains("Week starts on: Monday"));
    event.fields["repeatType"] = "3";
    event.fields["repeatOn"] = "29";
    EXPECT(recordText(event).endsWith("Repeats: Monthly by day\nRepeats on: Last Monday"));
    event.fields = {{"summary", "Class"}, {"alarmUnit", "1"}};
    EXPECT(recordText(event) == "Summary: Class");
}

int main(int argc, char** argv) {
    qputenv("TZ", "America/Toronto");
    QCoreApplication app(argc, argv);
    testRecordText();
    testOldLedger();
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
    check(portable.toFrondly == 3, "Palm limits blocked a profile import");
    check(preview(winmo, contacts, handheldRemote).toFrondly == 3, "Windows Mobile-only profile was restricted to Palm data");

    const std::string palmDevice = "palm:range-test";
    check(library.Assign(palmDevice, handheldInfo.id, error, "palm"), "Assign Palm profile");
    const auto mixed = preview(winmo, contacts, handheldRemote);
    check(mixed.toFrondly == 3, "Palm limits blocked a profile import");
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
    check(categoryRoom.toFrondly == 5, "Palm limits blocked a profile import");
    apply(winmo, contacts, handheldRemote, categoryRoom, 5);
    check(handheldLocal.PimRecords(PimKind::contacts).size() == 5, "Rich profile contacts missing");

    handheldRemote.book.kind = PimKind::calendar;
    handheldRemote.records.clear();
    const Source calendar{"test", handheldRemote.account, handheldRemote.book, {}};
    check(storeSource(winmo, PimKind::calendar, calendar));
    PimRecord event;
    event.kind = PimKind::calendar;
    event.fields = {{"summary", "Future event"}, {"date", "2035-01-01"}};
    handheldRemote.records.insert("date", {"date", "1", event});
    const auto future = preview(winmo, calendar, handheldRemote);
    check(future.toFrondly == 1, "Palm limits blocked a profile import");
#if defined(FRONDLY_PIM_DAV) || defined(FRONDLY_PIM_EVOLUTION)
    TextProvider card(PimKind::contacts);
    testContactSlots(vCardDesktop(card));
    testExtraEntries();
    testRecordDetails();
    testGuests();
    testFailedWrites();
    testFailedDeletes();
    testLargeDeletions();
    testRevisionOnly();
    testLedgerWrites();
    testDisplayNames();
    testMemoTitles();
    testDiscard();
    testDiscardedCreate();
    testReadErrors();
    testLinkedConflicts();
    testDeleteConflicts();
    testPairs();
    testCompletedSeconds();
    testUntil();
    testRepeatEnds();
    testZonePrefixes();
    testOtherSource();
    testOtherSourceEdits();
    testAddOtherSource();
    testOtherSourceDiscard();
#endif
    return 0;
}
