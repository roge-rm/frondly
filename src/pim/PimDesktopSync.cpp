#include "PimDesktopSync.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <QThread>
#include <QUuid>

#include <algorithm>

#include "PimContactSlots.h"
#include "PimMatch.h"
#include "PimRecordText.h"
#include "sync/SyncStore.h"

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;

constexpr char ledgerOwner[] = "frondly:desktop-pim";
constexpr char ledgerKey[] = "state-v1";
constexpr char changeKey[] = "state-v1-change-";  // Followed by a number from 0 up.
constexpr qint64 minimumFold = 1 << 20;           // bytes
constexpr char otherLinks[] = "others";
constexpr char away[] = "away";  // Another source was synced since the link was last used.

QString tr(const char* message) {
    return QCoreApplication::translate("PimDesktopSync", message);
}

Error fail(const QString& message, Status status = Status::failed) {
    return {status, message};
}

Error fail(const std::string& message) {
    return fail(QString::fromStdString(message));
}

bool stopped() {
    return QThread::currentThread()->isInterruptionRequested();
}

bool palmAssignment(const frondSync::Assignment& assignment, const Profile& profile) {
    return assignment.profileId == profile.id && assignment.kind == "palm";
}

QString kindKey(PimKind kind) {
    return QString::fromLatin1(frondSync::PimKindName(kind));
}

QString sid(qint64 id) {
    return QString::number(id);
}

QString hash(const QJsonObject& value) {
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(value).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha256).toHex());
}

QJsonObject encodeSource(const Source& source) {
    return {{"provider", source.provider}, {"account", source.account}, {"collection", source.collection.id},
            {"label", source.collection.label}, {"kind", kindKey(source.collection.kind)}, {"settings", source.settings},
            {"write", source.collection.writable}, {"delete", source.collection.deletable}};
}

bool decodeSource(const QJsonObject& value, Source& source) {
    source.provider = value.value("provider").toString();
    source.account = value.value("account").toString();
    source.collection.id = value.value("collection").toString();
    source.collection.label = value.value("label").toString();
    source.collection.writable = value.value("write").toBool();
    source.collection.deletable = value.value("delete").toBool();
    source.settings = value.value("settings").toObject();
    return !source.provider.isEmpty() && !source.account.isEmpty() && !source.collection.id.isEmpty() &&
           frondSync::ParsePimKind(value.value("kind").toString().toStdString(), source.collection.kind);
}

QString sourceKey(const Source& source) {
    return hash({{"provider", source.provider}, {"account", source.account}, {"collection", source.collection.id},
                 {"kind", kindKey(source.collection.kind)}});
}

QJsonObject dataOf(const PimRecord& record) {
    QJsonObject fields;
    QJsonObject extras;
    for (const auto& [key, value] : record.fields)
        fields.insert(QString::fromStdString(key), QString::fromStdString(value));
    for (const auto& [key, value] : record.extras) {
        const auto* data = reinterpret_cast<const char*>(value.data());
        extras.insert(QString::fromStdString(key), QString::fromLatin1(QByteArray(data, qsizetype(value.size())).toBase64()));
    }
    return {{"fields", fields}, {"extras", extras}, {"category", QString::fromStdString(record.category)},
            {"secret", record.secret}, {"archived", record.archived}, {"deleted", record.deleted}};
}

PimRecord recordOf(PimKind kind, const QJsonObject& value) {
    PimRecord record;
    record.kind = kind;
    record.category = value.value("category").toString().toStdString();
    record.secret = value.value("secret").toBool();
    record.archived = value.value("archived").toBool();
    record.deleted = value.value("deleted").toBool();
    const auto fields = value.value("fields").toObject();
    for (auto it = fields.begin(); it != fields.end(); ++it)
        record.fields.emplace(it.key().toStdString(), it.value().toString().toStdString());
    const auto extras = value.value("extras").toObject();
    for (auto it = extras.begin(); it != extras.end(); ++it) {
        const auto decoded = QByteArray::fromBase64(it.value().toString().toLatin1());
        record.extras.emplace(it.key().toStdString(), frondSync::Bytes(decoded.begin(), decoded.end()));
    }
    return record;
}

bool excluded(const PimRecord& record) {
    return record.secret || record.archived;
}

QString field(const PimRecord& record, const char* key) {
    const auto it = record.fields.find(key);
    return it == record.fields.end() ? QString{} : QString::fromStdString(it->second);
}

QString identity(const PimRecord& record) {
    QString value;
    switch (record.kind) {
        case PimKind::contacts:
            value = (field(record, "firstName") + " " + field(record, "lastName")).simplified();
            if (value.isEmpty()) value = field(record, "company");
            if (value.isEmpty()) value = field(record, "phone1");
            break;
        case PimKind::calendar:
            value = field(record, "summary");
            if (!value.isEmpty()) value += "\n" + field(record, "date") + "\n" + field(record, "startTime");
            break;
        case PimKind::tasks: value = field(record, "summary"); break;
        case PimKind::memos: value = field(record, "text").section('\n', 0, 0); break;
    }
    return value.trimmed().normalized(QString::NormalizationForm_C).toCaseFolded();
}

QString title(const PimRecord& record) {
    if (excluded(record)) return record.secret ? tr("Private record") : tr("Archived record");
    QString value;
    switch (record.kind) {
        case PimKind::contacts:
            value = (field(record, "firstName") + ' ' + field(record, "lastName")).simplified();
            for (const auto* key : {"company", "phone1", "phone2", "phone3", "phone4", "phone5"})
                if (value.isEmpty()) value = field(record, key);
            break;
        case PimKind::calendar:
            value = field(record, "summary");
            if (!value.isEmpty() && !field(record, "date").isEmpty())
                value = QStringLiteral("%1, %2").arg(value, field(record, "date"));
            break;
        case PimKind::tasks: value = field(record, "summary"); break;
        case PimKind::memos: value = field(record, "text").trimmed().section('\n', 0, 0); break;
    }
    value = value.simplified();
    return value.isEmpty() ? tr("Unnamed record") : value.left(200);
}

QString describe(const PimRecord& record, const PimRecord* other) {
    if (record.deleted) return tr("Deleted");
    if (excluded(record)) return title(record);
    const auto text = recordText(record, other);
    return text.isEmpty() ? tr("Empty record") : text;
}

class Ledger {
 public:
    Error open(const Profile& profile) {
        if (profile.id <= 0) return fail(tr("Choose a sync profile."));
        std::string error;
        if (!library.Open(profile.root.toStdString(), error)) return fail(error);
        if (!lock.Acquire(library.Root(), profile.id, error)) return fail(QString::fromStdString(error), Status::unavailable);
        const auto info = library.FindProfile(profile.id);
        if (!info) return fail(tr("The sync profile was removed."));
        if (!store.Open(library.ProfilePath(*info), error)) return fail(error);
        const auto saved = store.DeviceValue(ledgerOwner, ledgerKey);
        if (saved.empty()) return {};
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(QByteArray::fromStdString(saved), &parse);
        const auto object = document.object();
        if (parse.error != QJsonParseError::NoError || object.value("version").toInt() != 1 ||
            !object.value("sources").isObject() || !object.value("links").isObject())
            return fail(tr("The desktop sync history could not be read."));
        sources = object.value("sources").toObject();
        links = object.value("links").toObject();
        journal = object.value("journal").toString();
        ledgerBytes = qint64(saved.size());
        if (const auto error = replay(); error.status != Status::ok) return error;
        const auto valid = [](const QJsonObject& row) {
            return row.value("scope").toString().size() == 64 && row.value("remote").isString() &&
                   row.value("localBase").isObject() && row.value("remoteBase").isObject() && row.value("revision").isString() &&
                   (!row.value("remote").toString().isEmpty() ||
                    row.value("pending").toObject().value("operation").toString() == "create");
        };
        for (auto it = links.constBegin(); it != links.constEnd(); ++it) {
            bool numeric = false;
            const auto localId = it.key().toLongLong(&numeric);
            const auto row = it.value().toObject();
            bool usable = numeric && localId > 0 && valid(row);
            const auto others = row.value(otherLinks).toObject();
            for (auto other = others.constBegin(); other != others.constEnd(); ++other)
                usable = usable && valid(other->toObject()) && other->toObject().value("scope").toString() == other.key();
            if (!usable) return fail(tr("The desktop sync history contains an invalid record link."));
        }
        dropRepeatedLinks();
        return {};
    }

    // The record's link to the source with this scope, or an empty object.
    QJsonObject link(const QString& key, const QString& scope) const {
        auto row = links.value(key).toObject();
        if (row.value("scope").toString() != scope) return row.value(otherLinks).toObject().value(scope).toObject();
        row.remove(otherLinks);
        return row;
    }

    // The record's unconfirmed and discarded writes at any source.
    QList<QJsonObject> unsent(const QString& key) const {
        QList<QJsonObject> found;
        const auto add = [&](const QJsonObject& row) {
            if (const auto pending = row.value("pending").toObject(); !pending.isEmpty()) found.append(pending);
        };
        const auto row = links.value(key).toObject();
        add(row);
        for (const auto& other : row.value(otherLinks).toObject()) add(other.toObject());
        return found;
    }

    // Keeps the record's links to other sources, with their unconfirmed writes. An empty link removes this source's.
    void setLink(const QString& key, const QString& scope, QJsonObject next) {
        auto row = links.value(key).toObject();
        auto others = row.take(otherLinks).toObject();
        const auto last = row.value("scope").toString();
        if (!last.isEmpty() && last != scope) {
            row.insert(away, true);
            others.insert(last, row);
        }
        others.remove(scope);
        // A ledger row always has a link of its own.
        if (next.isEmpty() && !others.isEmpty()) next = others.take(others.constBegin().key()).toObject();
        if (next.isEmpty()) return links.remove(key);
        if (!others.isEmpty()) next.insert(otherLinks, others);
        links.insert(key, next);
    }

    // Writes the whole ledger and clears the changes saved after it, in one transaction.
    Error save() {
        std::string error;
        if (!store.BeginPimChange(error)) return fail(error);
        const auto next = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QJsonObject object{{"version", 1}, {"sources", sources}, {"links", links}, {"journal", next}};
        const auto data = QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString();
        bool saved = store.SetDeviceValue(ledgerOwner, ledgerKey, data, &error);
        for (int i = 0; i < changes && saved; ++i) saved = store.SetDeviceValue(ledgerOwner, numbered(i), "", &error);
        if (!saved || !store.CommitPimChange(error)) {
            store.RollBackPimChange();
            return fail(error);
        }
        journal = next;
        changes = 0;
        changeBytes = 0;
        ledgerBytes = qint64(data.size());
        return {};
    }

    // Saves only this record's links, after the last whole ledger. Needs a call to prepare() first.
    Error saveLink(const QString& key) {
        std::string error;
        const QJsonObject change{{"journal", journal}, {"record", key}, {"link", links.value(key).toObject()}};
        const auto data = QJsonDocument(change).toJson(QJsonDocument::Compact).toStdString();
        if (!store.SetDeviceValue(ledgerOwner, numbered(changes), data, &error)) return fail(error);
        ++changes;
        changeBytes += qint64(data.size());
        return {};
    }

    // Folds the saved changes into the ledger once they are as large as it is. Can't run inside a transaction.
    Error prepare() {
        return journal.isEmpty() || changeBytes > std::max(ledgerBytes, minimumFold) ? save() : Error{};
    }

    void restore(const QString& key, const QJsonObject& row) {
        if (row.isEmpty()) links.remove(key);
        else links.insert(key, row);
    }

    frondSync::SyncLibrary library;
    frondSync::ProfileSyncLock lock;
    frondSync::SyncProfile store;
    QJsonObject sources;
    QJsonObject links;
    int changes{};  // Saved after the last whole ledger.

 private:
    static std::string numbered(int index) { return changeKey + std::to_string(index); }

    // Changes only count for the ledger they were saved after. 0.5.0 writes a ledger without the journal's name.
    Error replay() {
        for (;; ++changes) {
            const auto saved = store.DeviceValue(ledgerOwner, numbered(changes));
            if (saved.empty()) return {};
            changeBytes += qint64(saved.size());
            const auto change = QJsonDocument::fromJson(QByteArray::fromStdString(saved)).object();
            const auto key = change.value("record").toString();
            if (key.isEmpty() || !change.value("link").isObject())
                return fail(tr("The desktop sync history could not be read."));
            if (!journal.isEmpty() && change.value("journal").toString() == journal)
                restore(key, change.value("link").toObject());
        }
    }

    QString journal;
    qint64 changeBytes{};
    qint64 ledgerBytes{};

    // 0.5.0 doesn't look at the other links, so it can link the same desktop record again.
    void dropRepeatedLinks() {
        QSet<std::pair<QString, QString>> used;
        for (const auto& value : std::as_const(links)) {
            const auto row = value.toObject();
            used.insert({row.value("scope").toString(), row.value("remote").toString()});
        }
        for (const auto& key : links.keys()) {
            auto row = links.value(key).toObject();
            auto others = row.value(otherLinks).toObject();
            if (others.isEmpty()) continue;
            for (const auto& scope : others.keys()) {
                const auto remote = others.value(scope).toObject().value("remote").toString();
                if (!remote.isEmpty() && used.contains({scope, remote})) others.remove(scope);
            }
            if (others.isEmpty()) row.remove(otherLinks);
            else row.insert(otherLinks, others);
            links.insert(key, row);
        }
    }
};

struct Change {
    enum class Action { import, exportRecord, removeLocal, removeRemote, checkpoint, park };
    Action action;
    qint64 local{};
    QString remote;
    bool retry{};  // Sends an unconfirmed write again.
    bool whole{};  // Replaces the other side instead of adding the edits since the last sync.
    bool again{};  // Adds a record back that was deleted on the desktop.
    bool sent{};   // The desktop has the pending write, so that is the version both sides agree on.
};

// Changes that would do something to one record, together with how the preview shows it.
struct Entry {
    Item item;
    std::optional<Change> change;
    QHash<int, Change> choices;
    bool overPalmLimits{};
};

// Two unlinked records that may be the same one.
struct Pair {
    QString key;
    qint64 local{};
    QString remote;
};

PimRecord mergeRemote(PimRecord local, const QJsonObject& previous, const PimRecord& remote);

using CategoryNames = QSet<QString>;

QStringList palmDatabases(PimKind kind) {
    switch (kind) {
        case PimKind::contacts: return {"AddressDB", "ContactsDB-PAdd"};
        case PimKind::calendar: return {"DatebookDB", "CalendarDB-PDat"};
        case PimKind::tasks: return {"ToDoDB", "TasksDB-PTod"};
        case PimKind::memos: return {"MemoDB", "MemosDB-PMem"};
    }
    return {};
}

std::optional<CategoryNames> backupCategories(Ledger& ledger, const std::string& device, const std::string& name) {
    frondSync::Bytes file;
    frondSync::PalmDb database;
    std::string error;
    if (!ledger.store.LoadBackup(device, name, file) || !frondSync::PalmDb::Read(file, database, error) ||
        database.appInfo.size() < 276) return std::nullopt;
    CategoryNames result;
    // Palm category slot zero is uncategorized. The remaining labels are 16 bytes each.
    for (size_t slot = 1; slot < 16; ++slot) {
        const auto begin = database.appInfo.begin() + 2 + slot * 16;
        const auto end = std::find(begin, begin + 16, 0);
        if (begin != end) result.insert(QString::fromStdString(frondSync::PalmPimText(frondSync::Bytes(begin, end))));
    }
    return result;
}

bool fitsPalm(const PimRecord& record) {
    frondSync::Bytes bytes;
    std::string error;
    if (!frondSync::EncodePalmPimText(record.category, bytes) || bytes.size() > 15) return false;
    for (const auto format : {frondSync::PalmPimFormat::classic, frondSync::PalmPimFormat::garnet})
        if (!frondSync::EncodePalmPim(record, format, bytes, error) || bytes.size() > 0xffff - 8) return false;
    return true;
}

// Keeps imports within what a Palm can store. Does nothing for a profile with only Windows Mobile handhelds.
class PalmLimits {
 public:
    void open(const Profile& profile, Ledger& ledger, PimKind kind, const QMap<qint64, PimRecord>& local) {
        const auto assignments = ledger.library.Assignments();
        const auto assignedPalm = [&](const frondSync::Assignment& assignment) {
            return palmAssignment(assignment, profile);
        };
        if (profile.hasOnlyWindowsMobile && profile.hasOnlyWindowsMobile(ledger.store.PcId()) &&
            std::none_of(assignments.begin(), assignments.end(), assignedPalm)) return;
        active = true;
        CategoryNames localNames;
        for (const auto& record : local)
            if (!record.deleted && !record.archived && !record.category.empty())
                localNames.insert(QString::fromStdString(record.category));
        known = {localNames};
        for (const auto& assignment : assignments) {
            if (!assignedPalm(assignment)) continue;
            for (const auto& name : palmDatabases(kind)) {
                const auto stored = backupCategories(ledger, assignment.deviceKey, name.toStdString());
                if (stored) known.append(localNames | *stored);
            }
        }
    }

    bool fits(const PimRecord& record) const {
        if (!active) return true;
        const auto category = QString::fromStdString(record.category);
        return (category.isEmpty() || std::all_of(known.cbegin(), known.cend(), [&](const auto& names) {
                    return names.size() < 15 || names.contains(category);
                })) && fitsPalm(record);
    }

    bool take(const PimRecord& record) {
        if (!fits(record)) return false;
        if (!record.category.empty()) for (auto& names : known) names.insert(QString::fromStdString(record.category));
        return true;
    }

 private:
    bool active{};
    QList<CategoryNames> known;
};

struct Plan {
    Preview preview;
    QMap<qint64, PimRecord> local;
    QMap<QString, RemoteRecord> remote;
    QList<Entry> entries;
    QList<Pair> pairs;
    PalmLimits limits;
    Collection collection;
    QString scope;
};

Error load(Provider& provider, const Source& source, Ledger& ledger, Plan& plan) {
    if (stopped()) return fail(tr("Desktop sync stopped."));
    const auto binding = ledger.sources.value(kindKey(source.collection.kind)).toObject();
    if (binding != encodeSource(source))
        return fail(tr("The selected source changed. Choose it again."), Status::conflict);
    QString account;
    QList<Collection> collections;
    if (const auto error = provider.collections(account, collections); error.status != Status::ok) return error;
    if (account != source.account) return fail(tr("The signed-in account changed."), Status::conflict);
    const auto match = std::find_if(collections.cbegin(), collections.cend(), [&](const Collection& collection) {
        return collection.id == source.collection.id && collection.kind == source.collection.kind;
    });
    if (match == collections.cend()) return fail(tr("The selected collection is no longer available."), Status::conflict);
    plan.collection = *match;
    Snapshot snapshot;
    if (const auto error = provider.snapshot(plan.collection, snapshot); error.status != Status::ok) return error;
    if (!snapshot.complete) return fail(tr("The desktop source returned an incomplete list. No changes were made."), Status::retryLater);
    for (auto& item : snapshot.records) {
        if (item.id.isEmpty() || plan.remote.contains(item.id) ||
            (item.supported && (item.record.kind != plan.collection.kind || item.record.deleted)))
            return fail(tr("The desktop source returned an invalid record list."));
        const auto id = item.id;
        plan.remote.insert(id, std::move(item));
    }
    std::vector<PimRecord> records;
    std::string error;
    if (!ledger.store.ReadPimRecords(plan.collection.kind, true, records, error)) return fail(error);
    for (auto& item : records) plan.local.insert(item.id, std::move(item));
    return {};
}

// The version of a desktop record that would be saved in Frondly.
PimRecord imported(const Provider& provider, const Collection& collection, const QJsonObject& link,
                   const PimRecord& local, const PimRecord& remote, bool whole) {
    if (!local.id) return remote;
    auto previous = link.value("remoteBase").toObject();
    if (whole) {
        auto replaced = desktopFields(local);
        // Not every source has categories.
        const auto stored = provider.projected(collection, local);
        replaced.category = stored ? stored->category : previous.value("category").toString().toStdString();
        previous = dataOf(replaced);
    }
    auto result = mergeRemote(local, previous, remote);
    result.deleted = false;
    return result;
}

class Planner {
 public:
    Planner(Plan& plan, Ledger& ledger, const Provider& provider, const QString& scope, bool includeDeletions)
        : plan(plan), ledger(ledger), provider(provider), scope(scope), includeDeletions(includeDeletions) {}

    Error run() {
        plan.preview.sourceEmpty = plan.remote.isEmpty();
        for (const auto& key : ledger.links.keys()) {
            const auto link = ledger.link(key, scope);
            const auto id = link.value("remote").toString();
            if (id.isEmpty()) continue;
            plan.preview.linked += !link.value("remoteBase").toObject().isEmpty();
            if (paired.contains(id)) return fail(tr("The desktop sync history links a record twice."));
            paired.insert(id);
        }
        for (auto it = plan.local.cbegin(); it != plan.local.cend(); ++it) {
            const auto link = ledger.link(sid(it.key()), scope);
            if (link.value(away).toBool() && !it->deleted) ++plan.preview.otherSource;
            if (link.isEmpty()) {
                if (it->deleted) continue;
                if (ledger.links.contains(sid(it.key()))) {
                    foreign.insert(it.key());
                    ++plan.preview.otherSource;
                }
                if (excluded(*it)) {
                    skip(&*it, nullptr, exclusion(*it));
                    if (!identity(*it).isEmpty()) reservedNames.insert(identity(*it));
                } else {
                    unlinked.append(it.key());
                }
            } else if (link.value("remote").toString().isEmpty()) {
                planCreate(*it, link);
            } else {
                const auto item = plan.remote.constFind(link.value("remote").toString());
                planLinked(*it, item == plan.remote.cend() ? nullptr : &*item, link);
            }
        }
        planUnlinked();
        return {};
    }

 private:
    using Action = Change::Action;

    static QString exclusion(const PimRecord& record) {
        return record.secret ? tr("Private records aren't synced.") : tr("Archived records aren't synced.");
    }

    static QString obstacle(const RemoteRecord& item) {
        if (!item.supported) return item.problem.isEmpty() ? tr("The handheld can't store this desktop record.") : item.problem;
        return exclusion(item.record);
    }

    static bool usable(const RemoteRecord& item) { return item.supported && !excluded(item.record); }

    bool same(const PimRecord& local, const PimRecord& remote) const {
        return sameOnDesktop(provider, plan.collection, local, remote);
    }

    bool canUpdate(const RemoteRecord& item) const {
        return plan.collection.writable && usable(item) && !item.revision.isEmpty();
    }

    Entry& add(Item::Action action, const PimRecord* local, const RemoteRecord* item, const QString& reason = {}) {
        Entry entry;
        entry.item.action = action;
        entry.item.key = (local ? sid(local->id) : QString{}) + (local ? QString{} : '|' + item->id);
        entry.item.name = title(local ? *local : item->record);
        entry.item.local = local ? describe(*local, item ? &item->record : nullptr) : tr("No matching record");
        entry.item.external = item ? describe(item->record, local) : tr("No matching record");
        entry.item.reason = reason;
        plan.entries.append(std::move(entry));
        return plan.entries.last();
    }

    Entry& skip(const PimRecord* local, const RemoteRecord* item, const QString& reason) {
        return add(Item::Action::skip, local, item, reason);
    }

    // 0.5.0 saved the end date of a repeat as written, which doesn't have to be an occurrence.
    static bool sameButUntil(const QJsonObject& remote, QJsonObject old) {
        auto fields = old.value("fields").toObject();
        const auto until = remote.value("fields").toObject().value("repeatUntil");
        if (until.toString().isEmpty() || fields.value("repeatUntil").toString() < until.toString()) return false;
        fields.insert("repeatUntil", until);
        old.insert("fields", fields);
        return remote == old;
    }

    void relink(const PimRecord& local, const RemoteRecord& item) {
        add(Item::Action::link, &local, &item, tr("It was linked to another source.")).change = {Action::checkpoint, local.id, item.id};
        ++plan.preview.relinked;
    }

    static void offer(Entry& entry, Choice choice, const QString& label, Change change, bool deletes = false) {
        entry.item.options.append({choice, label, deletes});
        entry.choices.insert(static_cast<int>(choice), std::move(change));
    }

    static void offerDiscard(Entry& entry, const PimRecord& record) {
        offer(entry, Choice::discard, tr("Discard"), {Action::park, record.id, {}});
    }

    // Offers what is possible with a linked record that needs a decision.
    void decide(const PimRecord& record, const RemoteRecord* item, QString reason) {
        const QString id = item ? item->id : QString{};
        const bool deletable = record.deleted ? item && plan.collection.deletable && !item->revision.isEmpty() : !item;
        if (deletable && !includeDeletions) reason += ' ' + tr("Include deletions is off.");
        auto& entry = add(Item::Action::conflict, &record, item, reason);
        if (record.deleted && item) {
            if (deletable && includeDeletions)
                offer(entry, Choice::keepFrondly, tr("Keep Frondly, delete on desktop"), {Action::removeRemote, record.id, id}, true);
            offer(entry, Choice::keepDesktop, tr("Keep desktop, restore in Frondly"),
                  {Action::import, record.id, id, false, true});
        } else if (item) {
            if (canUpdate(*item))
                offer(entry, Choice::keepFrondly, tr("Keep Frondly"), {Action::exportRecord, record.id, id, false, true});
            offer(entry, Choice::keepDesktop, tr("Keep desktop"), {Action::import, record.id, id, false, true});
        } else {
            if (plan.collection.writable)
                offer(entry, Choice::keepFrondly, tr("Keep Frondly, add to desktop again"),
                      {Action::exportRecord, record.id, {}, false, false, true});
            if (includeDeletions)
                offer(entry, Choice::keepDesktop, tr("Keep desktop, delete in Frondly"),
                      {Action::removeLocal, record.id, ledger.link(sid(record.id), scope).value("remote").toString()}, true);
        }
    }

    // A create that was sent without a confirmed reply, or that the user discarded after that.
    void planCreate(const PimRecord& record, const QJsonObject& link) {
        const auto pending = link.value("pending").toObject();
        const auto outbound = recordOf(record.kind, pending.value("record").toObject());
        const bool discarded = pending.value("discarded").toBool();
        QStringList found;
        for (const auto& id : provider.createdIds(plan.collection, pending.value("createKey").toString()))
            if (plan.remote.contains(id) && !paired.contains(id)) found.append(id);
        if (found.size() == 1) {
            const auto& item = plan.remote[found.first()];
            paired.insert(item.id);
            if (excluded(record)) skip(&record, &item, exclusion(record));
            else if (!usable(item)) skip(&record, &item, obstacle(item));
            else if (same(outbound, item.record))
                add(Item::Action::link, &record, &item).change = {Action::checkpoint, record.id, item.id, false, false, false, true};
            else decide(record, &item, tr("The desktop record changed before Frondly could confirm it was added."));
            return;
        }
        if (!discarded || excluded(record) || record.deleted) {
            if (!discarded) unconfirmed.append(outbound);
            held.append(found);
        }
        if (excluded(record)) {
            skip(&record, nullptr, exclusion(record));
        } else if (record.deleted) {
            if (!discarded) offerDiscard(skip(&record, nullptr, tr("Deleted in Frondly before the desktop confirmed it.")), record);
        } else if (discarded) {
            unlinked.append(record.id);
        } else if (plan.collection.writable) {
            auto& entry = add(Item::Action::addDesktop, &record, nullptr, tr("The last attempt wasn't confirmed."));
            entry.change = {Action::exportRecord, record.id, {}, true};
            offerDiscard(entry, record);
        } else {
            offerDiscard(skip(&record, nullptr, tr("The collection is read-only.")), record);
        }
    }

    void planLinked(const PimRecord& record, const RemoteRecord* item, const QJsonObject& link) {
        const QString id = link.value("remote").toString();
        const auto local = dataOf(record);
        const auto remote = item ? dataOf(item->record) : QJsonObject{};
        const auto oldRemote = link.value("remoteBase").toObject();
        const bool localChanged = local != link.value("localBase").toObject();
        const bool remoteRevisionChanged = item && item->revision != link.value("revision").toString();
        const bool remoteChanged = remote != oldRemote && (!item || remoteRevisionChanged || !sameButUntil(remote, oldRemote));
        if (excluded(record)) return void(skip(&record, item, exclusion(record)));
        if (item && !usable(*item)) return void(skip(&record, item, obstacle(*item)));

        const auto pending = link.value("pending").toObject();
        bool retry = false;
        if (!pending.isEmpty()) {
            const auto outbound = pending.value("record").toObject();
            const bool removing = pending.value("operation").toString() == "remove";
            if (removing ? !item : item && same(recordOf(record.kind, outbound), item->record)) {
                add(Item::Action::link, &record, item).change = {Action::checkpoint, record.id, id, false, false, false, true};
                return;
            }
            // An edit made after the discard counts as a new change.
            if (local == outbound && pending.value("discarded").toBool() && item && !remoteChanged) {
                auto& entry = skip(&record, item, tr("You discarded this change."));
                if (!removing && canUpdate(*item))
                    offer(entry, Choice::retry, tr("Send again"), {Action::exportRecord, record.id, id});
                if (removing && includeDeletions && plan.collection.deletable && !item->revision.isEmpty())
                    offer(entry, Choice::retry, tr("Delete on desktop"), {Action::removeRemote, record.id, id}, true);
                offer(entry, Choice::keepDesktop, removing ? tr("Keep desktop, restore in Frondly") : tr("Keep desktop"),
                      {Action::import, record.id, id, false, true});
                return;
            }
            retry = local == outbound;
        }

        const bool wasAway = link.value(away).toBool();
        if (wasAway && item && !record.deleted && ((!localChanged && !remoteChanged) || (localChanged && same(record, item->record))))
            return relink(record, *item);
        if (!localChanged && !remoteChanged) return;
        if (record.deleted && !item) {
            add(Item::Action::link, &record, item).change = {Action::checkpoint, record.id, id};
            return;
        }
        // While another source was in use, a record can be deleted for reasons that don't count here.
        // An edit can come from that source, so it isn't sent to this one without a choice.
        if (wasAway) {
            if (record.deleted) return decide(record, item, tr("Deleted in Frondly while another source was in use."));
            if (!item) return decide(record, item, tr("Deleted on the desktop while another source was in use."));
            // A write that was already on its way here is still finished.
            if (localChanged && !remoteChanged && !retry)
                return decide(record, item, tr("Changed while another source was in use."));
        }
        if (oldRemote.isEmpty()) return decide(record, item, tr("A deleted record came back."));
        if (localChanged && remoteChanged) {
            if (item && !record.deleted && same(record, item->record))
                add(Item::Action::link, &record, item).change = {Action::checkpoint, record.id, id};
            else decide(record, item, record.deleted ? tr("Deleted in Frondly and changed on the desktop.")
                                      : item ? tr("Changed in both places.")
                                             : tr("Changed in Frondly and deleted on the desktop."));
            return;
        }
        if (!item) {
            if (includeDeletions) add(Item::Action::deleteLocal, &record, item).change = {Action::removeLocal, record.id, id};
            else skip(&record, item, tr("Deleted on the desktop. Include deletions is off."));
            return;
        }
        if (!localChanged) {
            if (record.deleted) decide(record, item, tr("Deleted in Frondly and changed on the desktop."));
            else add(Item::Action::changeLocal, &record, item).change = {Action::import, record.id, id};
            return;
        }
        Entry* entry = nullptr;
        if (record.deleted) {
            if (!plan.collection.deletable || item->revision.isEmpty())
                return void(skip(&record, item, tr("Deleted in Frondly. This collection doesn't take deletions.")));
            if (!includeDeletions) return void(skip(&record, item, tr("Deleted in Frondly. Include deletions is off.")));
            // The delete still fails if the desktop record changes after this list was read.
            entry = &add(Item::Action::deleteDesktop, &record, item,
                         remoteRevisionChanged ? tr("The desktop has a newer version with the same details.") : QString{});
            entry->change = {Action::removeRemote, record.id, id};
        } else {
            if (!canUpdate(*item)) return void(skip(&record, item, tr("The collection is read-only.")));
            entry = &add(Item::Action::changeDesktop, &record, item);
            entry->change = {Action::exportRecord, record.id, id};
        }
        if (!retry) return;
        entry->change->retry = true;
        entry->item.reason = tr("The last attempt wasn't confirmed.");
        offerDiscard(*entry, record);
    }

    void planUnlinked() {
        QMap<QString, QStringList> remoteNames;
        QSet<QString> waiting;
        QSet<QString> sentNames;
        QSet<QString> waitingNames;
        QList<PimRecord> sent;
        for (const auto& record : std::as_const(unconfirmed)) {
            sentNames.insert(identity(record));
            sent.append(provider.projected(plan.collection, record).value_or(record));
        }
        for (const auto& [id, item] : plan.remote.asKeyValueRange()) {
            if (paired.contains(id) || item.otherKind) continue;
            bool mayBeSent = held.contains(id) || sentNames.contains(identity(item.record));
            for (const auto& record : std::as_const(sent)) mayBeSent = mayBeSent || (usable(item) && sameRecord(record, item.record));
            if (mayBeSent) {
                waiting.insert(id);
                waitingNames.insert(identity(item.record));
            } else remoteNames[identity(item.record)].append(id);
        }

        QMap<qint64, QStringList> candidates;
        QMap<QString, QList<qint64>> equals;
        QMap<qint64, QStringList> equalTo;
        for (const auto localId : std::as_const(unlinked)) {
            const auto& local = plan.local[localId];
            const auto stored = provider.projected(plan.collection, local);
            auto possible = remoteNames.value(identity(local));
            // A record without a name gets one on the desktop.
            if (stored && identity(*stored) != identity(local)) possible += remoteNames.value(identity(*stored));
            possible.sort();
            candidates.insert(localId, possible);
            if (!stored || desktopFields(local).fields.empty()) continue;
            for (const auto& id : std::as_const(possible)) {
                if (!usable(plan.remote[id]) || !sameRecord(*stored, plan.remote[id].record)) continue;
                equals[id].append(localId);
                equalTo[localId].append(id);
            }
        }
        QMap<qint64, QString> matched;
        for (auto it = equalTo.cbegin(); it != equalTo.cend(); ++it) {
            // Identical copies only pair up by themselves when both sides have as many.
            const auto& copies = equals[it->first()];
            if (copies.size() == it->size() && copies.contains(it.key())) matched.insert(it.key(), it->at(copies.indexOf(it.key())));
        }
        const auto taken = matched.values();
        QSet<QString> contested;
        for (const auto localId : std::as_const(unlinked)) {
            const auto& local = plan.local[localId];
            if (matched.contains(localId)) {
                const auto& item = plan.remote[matched[localId]];
                if (foreign.contains(localId)) relink(local, item);
                else add(Item::Action::link, &local, &item).change = {Action::checkpoint, localId, item.id};
                continue;
            }
            QStringList possible;
            for (const auto& id : std::as_const(candidates[localId])) if (!taken.contains(id)) possible.append(id);
            for (const auto& id : std::as_const(possible)) {
                contested.insert(id);
                offerPair(local, plan.remote[id], equalTo.value(localId).contains(id));
            }
            if (!possible.isEmpty()) continue;
            const auto link = ledger.link(sid(localId), scope);
            if (!link.isEmpty()) {
                auto& entry = skip(&local, nullptr, tr("You discarded this change. Check that it isn't on the desktop."));
                if (plan.collection.writable)
                    offer(entry, Choice::retry, tr("Send again"), {Action::exportRecord, localId, {}});
            } else if (waitingNames.contains(identity(local))) {
                skip(&local, nullptr, tr("Waiting for an unconfirmed record with the same name."));
            } else if (foreign.contains(localId)) {
                // Records from one account only go to another when the user says so.
                const auto unsent = ledger.unsent(sid(localId));
                const bool waits = std::any_of(unsent.begin(), unsent.end(), [](const QJsonObject& pending) {
                    return !pending.value("discarded").toBool();
                });
                auto& entry = skip(&local, nullptr, unsent.isEmpty() ? tr("Linked to another source.")
                    : waits ? tr("Linked to another source, with an unconfirmed change there.")
                            : tr("Linked to another source, with a discarded change there."));
                if (!plan.collection.writable) continue;
                offer(entry, Choice::keepFrondly, tr("Add to this source"), {Action::exportRecord, localId, {}});
                // One with a change that didn't reach the other source is chosen by itself.
                entry.item.otherSource = unsent.isEmpty();
            } else if (plan.collection.writable) {
                add(Item::Action::addDesktop, &local, nullptr).change = {Action::exportRecord, localId, {}};
            } else {
                skip(&local, nullptr, tr("The collection is read-only."));
            }
        }
        for (const auto& [id, item] : plan.remote.asKeyValueRange()) {
            if (paired.contains(id) || item.otherKind || contested.contains(id) || taken.contains(id)) continue;
            if (!usable(item)) skip(nullptr, &item, obstacle(item));
            else if (waiting.contains(id)) skip(nullptr, &item, tr("May be a record Frondly is still waiting to confirm."));
            else if (reservedNames.contains(identity(item.record)))
                skip(nullptr, &item, tr("Frondly has a private or archived record with this name."));
            else add(Item::Action::addLocal, nullptr, &item).change = {Action::import, 0, id};
        }
    }

    void offerPair(const PimRecord& local, const RemoteRecord& item, bool equal) {
        auto& entry = add(Item::Action::conflict, &local, &item,
                          !usable(item) ? tr("The desktop has a similar record. %1").arg(obstacle(item))
                          : equal ? tr("Both sides have the same record more than once.")
                                  : tr("The desktop has a similar record."));
        entry.item.key += '|' + item.id;
        plan.pairs.append({entry.item.key, local.id, item.id});
        if (usable(item)) {
            if (equal) {
                offer(entry, Choice::link, tr("Link them"), {Action::checkpoint, local.id, item.id});
            } else {
                if (canUpdate(item))
                    offer(entry, Choice::keepFrondly, tr("Same record, keep Frondly"),
                          {Action::exportRecord, local.id, item.id, false, true});
                offer(entry, Choice::keepDesktop, tr("Same record, keep desktop"), {Action::import, local.id, item.id, false, true});
            }
        }
        if (usable(item) || plan.collection.writable)
            offer(entry, Choice::keepBoth, tr("Keep both"), {Action::exportRecord, local.id, {}});
    }

    Plan& plan;
    Ledger& ledger;
    const Provider& provider;
    const QString scope;
    const bool includeDeletions;
    QSet<QString> paired;
    QSet<QString> reservedNames;
    QList<qint64> unlinked;
    QSet<qint64> foreign;  // Unlinked records that another source has a link for.
    QList<PimRecord> unconfirmed;
    QStringList held;
};

PimRecord imported(const Provider& provider, const Plan& plan, const Ledger& ledger, const Change& change) {
    return imported(provider, plan.collection, ledger.link(sid(change.local), plan.scope),
                    plan.local.value(change.local), plan.remote.value(change.remote).record, change.whole);
}

void applyPalmLimits(const Provider& provider, const Ledger& ledger, Plan& plan) {
    for (auto& entry : plan.entries) {
        if (!entry.change || entry.change->action != Change::Action::import ||
            plan.limits.take(imported(provider, plan, ledger, *entry.change))) continue;
        entry.change.reset();
        entry.item.action = Item::Action::skip;
        entry.item.reason = tr("Exceeds Palm limits.");
        entry.overPalmLimits = true;
    }
    for (auto& entry : plan.entries) {
        const auto choice = static_cast<int>(Choice::keepDesktop);
        const auto found = entry.choices.constFind(choice);
        if (found == entry.choices.cend() || found->action != Change::Action::import ||
            plan.limits.fits(imported(provider, plan, ledger, *found))) continue;
        entry.choices.remove(choice);
        entry.item.options.removeIf([](const Option& option) { return option.choice == Choice::keepDesktop; });
        entry.item.reason += ' ' + tr("The desktop version exceeds Palm limits.");
    }
}

void count(Plan& plan) {
    using Shown = Item::Action;
    auto& preview = plan.preview;
    for (const auto& entry : std::as_const(plan.entries)) {
        switch (entry.item.action) {
            case Shown::addLocal:
            case Shown::changeLocal: ++preview.toFrondly; break;
            case Shown::addDesktop:
            case Shown::changeDesktop: ++preview.toDesktop; break;
            case Shown::deleteLocal:
            case Shown::deleteDesktop: ++preview.deletions; break;
            case Shown::link: ++preview.links; break;
            case Shown::skip:
                ++preview.skipped;
                preview.palmSkipped += entry.overPalmLimits;
                break;
            case Shown::conflict: break;
        }
        (entry.item.action == Shown::conflict ? preview.conflicts : preview.items).append(entry.item);
    }
}

Error planSync(const Profile& profile, Provider& provider, const Source& source, Ledger& ledger,
               bool includeDeletions, Plan& plan) {
    if (const auto error = load(provider, source, ledger, plan); error.status != Status::ok) return error;
    plan.scope = sourceKey(source);
    plan.limits.open(profile, ledger, plan.collection.kind, plan.local);
    if (const auto error = Planner(plan, ledger, provider, plan.scope, includeDeletions).run(); error.status != Status::ok)
        return error;
    applyPalmLimits(provider, ledger, plan);
    count(plan);

    QJsonArray locals, remotes, planned;
    for (const auto& [id, record] : plan.local.asKeyValueRange())
        locals.append(QJsonObject{{"id", sid(id)}, {"revision", sid(record.revision)}, {"data", dataOf(record)}});
    for (const auto& [id, item] : plan.remote.asKeyValueRange())
        remotes.append(QJsonObject{{"id", id}, {"revision", item.revision}, {"supported", item.supported},
                                   {"data", dataOf(item.record)}});
    for (const auto& entry : std::as_const(plan.entries)) {
        QJsonArray options;
        for (const auto& option : entry.item.options) options.append(static_cast<int>(option.choice));
        planned.append(QJsonObject{{"action", static_cast<int>(entry.item.action)}, {"key", entry.item.key}, {"options", options}});
    }
    plan.preview.ticket = hash({{"source", encodeSource(source)}, {"links", ledger.links}, {"local", locals},
                                {"remote", remotes}, {"planned", planned}, {"deletions", includeDeletions},
                                {"write", plan.collection.writable}, {"delete", plan.collection.deletable}});
    return {};
}

// Turns the plan and the choices into the changes to make. Nothing has been written yet.
Error resolve(const Provider& provider, const Ledger& ledger, Plan& plan, const Choices& choices, QList<Change>& changes,
              QStringList& skipped) {
    // The preview checked each choice alone. Together they can still need too many Palm categories.
    const auto append = [&](const Change& change) {
        if (change.action != Change::Action::import || plan.limits.take(imported(provider, plan, ledger, change)))
            changes.append(change);
        else skipped.append(tr("%1: %2").arg(title(plan.remote.value(change.remote).record), tr("Exceeds Palm limits.")));
    };
    QSet<QString> unused(choices.keyBegin(), choices.keyEnd());
    QSet<qint64> joinedLocal;
    QSet<QString> joinedRemote;
    QMap<QString, Pair> pairs;
    for (const auto& pair : std::as_const(plan.pairs)) pairs.insert(pair.key, pair);
    for (const auto& entry : std::as_const(plan.entries)) {
        const auto chosen = choices.constFind(entry.item.key);
        if (chosen == choices.cend()) {
            if (entry.change) changes.append(*entry.change);
            continue;
        }
        const auto change = entry.choices.constFind(static_cast<int>(*chosen));
        if (change == entry.choices.cend()) break;
        unused.remove(entry.item.key);
        if (*chosen == Choice::keepBoth) continue;
        if (pairs.contains(entry.item.key)) {
            if (joinedLocal.contains(change->local) || joinedRemote.contains(change->remote))
                return fail(tr("Two of the choices use the same record. Preview the records again."), Status::conflict);
            joinedLocal.insert(change->local);
            joinedRemote.insert(change->remote);
        }
        append(*change);
    }
    if (!unused.isEmpty())
        return fail(tr("A choice no longer fits its record. Preview the records again."), Status::conflict);

    // A record is separate once each similar record is either another one or taken.
    QMap<qint64, bool> separateLocal;
    QMap<QString, bool> separateRemote;
    for (const auto& pair : std::as_const(plan.pairs)) {
        const bool chosen = choices.contains(pair.key) && choices.value(pair.key) == Choice::keepBoth;
        const bool localDone = chosen || joinedRemote.contains(pair.remote);
        const bool remoteDone = chosen || joinedLocal.contains(pair.local);
        separateLocal[pair.local] = separateLocal.value(pair.local, true) && localDone;
        separateRemote[pair.remote] = separateRemote.value(pair.remote, true) && remoteDone;
    }
    for (const auto& pair : std::as_const(plan.pairs)) {
        if (!choices.contains(pair.key) || choices.value(pair.key) != Choice::keepBoth) continue;
        if (separateLocal.take(pair.local) && !joinedLocal.contains(pair.local) && plan.collection.writable)
            changes.append({Change::Action::exportRecord, pair.local, {}});
        const auto& item = plan.remote[pair.remote];
        if (separateRemote.take(pair.remote) && !joinedRemote.contains(pair.remote) && item.supported && !excluded(item.record))
            append({Change::Action::import, 0, pair.remote});
    }
    // A write that keeps failing can't hold up the others.
    std::stable_partition(changes.begin(), changes.end(), [](const Change& change) { return !change.retry; });
    return {};
}

QJsonObject checkpoint(const QString& scope, const PimRecord& local, const QString& remoteId, const RemoteRecord* remote) {
    return {{"scope", scope}, {"remote", remoteId}, {"localBase", dataOf(local)},
            {"remoteBase", remote ? dataOf(remote->record) : QJsonObject{}},
            {"revision", remote ? remote->revision : QString{}}};
}

// The link after an older write is confirmed. A newer edit still counts as made while another source was in use.
QJsonObject confirmed(const QJsonObject& link, QJsonObject next, const PimRecord& current, const PimRecord& sent) {
    if (link.value(away).toBool() && dataOf(current) != dataOf(sent)) next.insert(away, true);
    return next;
}

PimRecord mergeRemote(PimRecord local, const QJsonObject& previous, const PimRecord& remote) {
    const auto before = recordOf(remote.kind, previous);
    const bool contact = remote.kind == PimKind::contacts;
    if (contact) importContactSlots(local, before, remote);
    for (const auto& [key, value] : before.fields)
        if (!contact || !isContactSlot(key)) local.fields.erase(key);
    for (const auto& [key, value] : remote.fields)
        if (!contact || !isContactSlot(key)) local.fields[key] = value;
    for (const auto& [key, value] : before.extras) local.extras.erase(key);
    for (const auto& [key, value] : remote.extras) local.extras[key] = value;
    if (local.category == before.category || !remote.category.empty()) local.category = remote.category;
    return local;
}

Error changedLocally() {
    return fail(tr("The Frondly record changed after the preview."), Status::conflict);
}

Error changeLocal(Provider& provider, const Plan& plan, Ledger& ledger, const QString& scope, const Change& change,
                  PimRecord local, const RemoteRecord* remote) {
    std::string error;
    if (!ledger.store.BeginPimChange(error)) return fail(error);
    const auto rollBack = [&](const Error& failure) {
        ledger.store.RollBackPimChange();
        return failure;
    };
    if (change.local) {
        const auto fresh = ledger.store.FindPimRecord(change.local);
        if (!fresh || fresh->revision != local.revision) return rollBack(changedLocally());
    }
    auto key = sid(local.id);
    auto link = ledger.link(key, scope);
    if (change.action == Change::Action::park) {
        auto pending = link.value("pending").toObject();
        pending.insert("discarded", true);
        link.insert("pending", pending);
    } else {
        const auto current = local;
        if (change.action == Change::Action::import) {
            local = imported(provider, plan, ledger, change);
            local.id = change.local;
            if (!ledger.store.SavePimRecord(local, error)) return rollBack(fail(error));
        } else if (change.action == Change::Action::removeLocal) {
            if (!ledger.store.DeletePimRecord(local.id, local.revision, error)) return rollBack(fail(error));
            local.deleted = true;
        } else if (change.sent) {
            local = recordOf(local.kind, link.value("pending").toObject().value("record").toObject());
        }
        const auto next = checkpoint(scope, local, change.remote, remote);
        link = change.sent ? confirmed(link, next, current, local) : next;
        if (!change.local) key = sid(local.id);
    }
    const auto row = ledger.links.value(key).toObject();
    const int saved = ledger.changes;
    ledger.setLink(key, scope, link);
    auto failure = ledger.saveLink(key);
    if (failure.status == Status::ok && !ledger.store.CommitPimChange(error)) failure = fail(error);
    if (failure.status == Status::ok) return {};
    ledger.restore(key, row);
    ledger.changes = saved;
    return rollBack(failure);
}

// True if the desktop can't have the write from this attempt or an earlier one.
bool notWritten(Status status, bool create, bool retry) {
    switch (status) {
        case Status::rejected: return true;
        case Status::unsupported:
        case Status::unauthorized:
        case Status::unavailable: return !create || !retry;
        case Status::conflict: return !create;
        default: return false;
    }
}

Error changeRemote(Provider& provider, const Collection& collection, Ledger& ledger, const QString& scope,
                   const Change& change, const PimRecord& local, const RemoteRecord* remote, QSet<QString>& known) {
    const auto fresh = ledger.store.FindPimRecord(local.id);
    if (!fresh || fresh->revision != local.revision) return changedLocally();
    const auto key = sid(local.id);
    const auto row = ledger.links.value(key).toObject();
    const auto original = ledger.link(key, scope);
    const auto last = original.value("pending").toObject();
    // Adding a record again after a discard is a new create, with a new key and the current record.
    const bool discardedCreate = change.remote.isEmpty() && last.value("discarded").toBool();
    const bool renew = original.isEmpty() || change.again || discardedCreate ||
                       original.value("remote").toString() != change.remote;
    const auto prior = renew ? QJsonObject{} : last;
    const bool whole = change.whole || prior.value("whole").toBool();
    WriteRequest request;
    request.id = change.remote;
    request.expectedRevision = remote ? remote->revision : QString{};
    request.retry = !prior.isEmpty();
    if (change.action == Change::Action::removeRemote) request.operation = WriteRequest::Operation::remove;
    else if (!request.id.isEmpty()) request.operation = WriteRequest::Operation::update;
    else request.createKey = prior.value("createKey").toString(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const bool create = request.operation == WriteRequest::Operation::create;
    // A repeated create has to match the first one. Later edits follow once it is confirmed.
    const auto sent = create && request.retry ? recordOf(local.kind, prior.value("record").toObject()) : local;
    request.record = sent;
    if (request.operation == WriteRequest::Operation::update && remote && local.kind == PimKind::contacts &&
        !exportContactSlots(request.record, whole ? remote->record : recordOf(local.kind, original.value("localBase").toObject()),
                            remote->record))
        return {Status::unsupported, tr("This desktop contact has no room for another phone, email or address. Edit it on the desktop.")};
    const QString operation = request.operation == WriteRequest::Operation::remove ? QStringLiteral("remove")
                              : create ? QStringLiteral("create") : QStringLiteral("update");
    auto link = original;
    if (renew) {
        link = checkpoint(scope, sent, change.remote, remote);
        // The two sides still differ until the write is confirmed.
        if (!create) link.insert("localBase", QJsonObject{});
    }
    QJsonObject pending{{"operation", operation}, {"record", dataOf(sent)}, {"createKey", request.createKey}};
    if (whole) pending.insert("whole", true);
    link.insert("pending", pending);
    ledger.setLink(key, scope, link);
    // The write has to be saved before it is sent, and its result before the record can be sent again.
    if (const auto failure = ledger.saveLink(key); failure.status != Status::ok) {
        ledger.restore(key, row);
        return failure;
    }
    RemoteRecord result;
    const auto written = provider.write(collection, request, result);
    if (written.status != Status::ok) {
        if (!notWritten(written.status, create, request.retry)) return written;
        if (original.isEmpty()) {
            ledger.restore(key, row);
        } else if (create && !renew) {
            ledger.setLink(key, scope, {});
        } else {
            link = original;
            if (!renew) link.remove("pending");
            ledger.setLink(key, scope, link);
        }
        if (const auto failure = ledger.saveLink(key); failure.status != Status::ok) return failure;
        return written;
    }
    if (result.id.isEmpty() || (!request.id.isEmpty() && result.id != request.id) ||
        (request.id.isEmpty() && known.contains(result.id)))
        return fail(tr("The desktop source returned a conflicting record ID."), Status::unconfirmed);
    if (request.operation == WriteRequest::Operation::remove) {
        ledger.setLink(key, scope, checkpoint(scope, sent, result.id, nullptr));
    } else {
        if (result.record.kind != collection.kind || result.record.deleted || !result.supported)
            return fail(tr("The desktop source could not confirm the saved record."), Status::unconfirmed);
        ledger.setLink(key, scope, confirmed(original, checkpoint(scope, sent, result.id, &result), local, sent));
        known.insert(result.id);
    }
    return ledger.saveLink(key);
}

bool isLarge(int deletions, int linked) {
    return deletions && (deletions >= linked || deletions >= 20 || (deletions >= 3 && deletions * 4 >= linked));
}

Error applyChanges(Provider& provider, const Plan& plan, Ledger& ledger, const QString& scope,
                   const QList<Change>& changes, Outcome& result) {
    QSet<QString> known;
    for (const auto& key : ledger.links.keys())
        if (const auto link = ledger.link(key, scope); !link.isEmpty()) known.insert(link.value("remote").toString());
    int unconfirmed = 0;
    for (const auto& change : changes) {
        if (stopped()) return fail(tr("Desktop sync stopped."));
        if (const auto error = ledger.prepare(); error.status != Status::ok) return error;
        const auto remote = plan.remote.constFind(change.remote);
        const RemoteRecord* item = remote != plan.remote.cend() ? &remote.value() : nullptr;
        const auto local = plan.local.value(change.local);
        const bool outbound = change.action == Change::Action::exportRecord || change.action == Change::Action::removeRemote;
        const auto error = outbound ? changeRemote(provider, plan.collection, ledger, scope, change, local, item, known)
                                    : changeLocal(provider, plan, ledger, scope, change, local, item);
        switch (error.status) {
            case Status::ok: ++result.completed; break;
            case Status::unconfirmed:
                // The server is likely in trouble when several records in a run end up like this.
                if (++unconfirmed == 3) return error;
                [[fallthrough]];
            case Status::unsupported:
            case Status::rejected:
            case Status::conflict:
                result.skipped.append(tr("%1: %2").arg(title(change.local || !item ? local : item->record), error.message));
                break;
            default: return error;
        }
    }
    return {};
}

}  // namespace

Error readSource(const Profile& selected, PimKind kind, std::optional<Source>& result) {
    Ledger ledger;
    if (const auto error = ledger.open(selected); error.status != Status::ok) return error;
    const auto saved = ledger.sources.value(kindKey(kind));
    result.reset();
    if (saved.isUndefined()) return {};
    Source source;
    if (!saved.isObject() || !decodeSource(saved.toObject(), source) || source.collection.kind != kind)
        return fail(tr("The saved desktop source could not be read."));
    result = std::move(source);
    return {};
}

Error storeSource(const Profile& selected, PimKind kind, const std::optional<Source>& source) {
    Ledger ledger;
    if (const auto error = ledger.open(selected); error.status != Status::ok) return error;
    if (source) {
        const auto value = encodeSource(*source);
        Source decoded;
        if (source->collection.kind != kind || !decodeSource(value, decoded))
            return fail(tr("Choose a valid desktop source."));
        ledger.sources.insert(kindKey(kind), value);
    } else {
        ledger.sources.remove(kindKey(kind));
    }
    return ledger.save();
}

Choices addOtherSource(const Preview& preview) {
    Choices choices;
    for (const auto& item : preview.items)
        if (item.otherSource) choices.insert(item.key, Choice::keepFrondly);
    return choices;
}

LargeDeletion largeDeletion(const Preview& preview, const Choices& choices) {
    LargeDeletion found;
    for (const auto* list : {&preview.conflicts, &preview.items}) {
        for (const auto& item : *list) {
            const auto chosen = choices.constFind(item.key);
            if (chosen == choices.cend()) {
                found.local += item.action == Item::Action::deleteLocal;
                found.desktop += item.action == Item::Action::deleteDesktop;
                continue;
            }
            for (const auto& option : item.options)
                if (option.choice == *chosen && option.deletes)
                    ++(option.choice == Choice::keepDesktop ? found.local : found.desktop);
        }
    }
    if (!preview.sourceEmpty && !isLarge(found.local, preview.linked)) found.local = 0;
    if (!isLarge(found.desktop, preview.linked)) found.desktop = 0;
    return found;
}

Error previewSync(const Profile& selected, const Source& source, Provider& provider,
                  bool includeDeletions, Preview& result) {
    Ledger ledger;
    if (const auto error = ledger.open(selected); error.status != Status::ok) return error;
    Plan plan;
    if (const auto error = planSync(selected, provider, source, ledger, includeDeletions, plan); error.status != Status::ok) return error;
    result = std::move(plan.preview);
    return {};
}

Error applySync(const Profile& selected, const Source& source, Provider& provider, bool includeDeletions,
                const QString& ticket, Outcome& result, const Choices& choices, bool allowLargeDeletion) {
    Ledger ledger;
    if (const auto error = ledger.open(selected); error.status != Status::ok) return error;
    Plan plan;
    if (const auto error = planSync(selected, provider, source, ledger, includeDeletions, plan); error.status != Status::ok) return error;
    if (ticket.isEmpty() || plan.preview.ticket != ticket)
        return fail(tr("The records changed after the preview. Preview them again."), Status::conflict);
    QList<Change> changes;
    if (const auto error = resolve(provider, ledger, plan, choices, changes, result.skipped); error.status != Status::ok) return error;
    if (const auto large = largeDeletion(plan.preview, choices); large && !allowLargeDeletion) {
        result.kept = int(changes.removeIf([&](const Change& change) {
            return (large.local && change.action == Change::Action::removeLocal) ||
                   (large.desktop && change.action == Change::Action::removeRemote);
        }));
    }
    const auto error = applyChanges(provider, plan, ledger, sourceKey(source), changes, result);
    // Everything is saved already, so a failure here only leaves the changes for the next run.
    if (ledger.changes) ledger.save();
    return error;
}

}  // namespace frondly::pim
