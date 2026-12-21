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

#include "sync/SyncStore.h"

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;

constexpr char ledgerOwner[] = "frondly:desktop-pim";
constexpr char ledgerKey[] = "state-v1";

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

QString describe(const PimRecord& record) {
    if (record.deleted) return tr("Deleted");
    QStringList fields;
    if (!record.category.empty()) fields << tr("Category: %1").arg(QString::fromStdString(record.category));
    for (const auto& [key, value] : record.fields)
        if (!value.empty()) fields << QStringLiteral("%1: %2").arg(QString::fromStdString(key), QString::fromStdString(value));
    return fields.isEmpty() ? tr("Empty record") : fields.join('\n');
}

class Ledger {
 public:
    Error open(const Profile& profile) {
        if (profile.id <= 0) return fail(tr("Choose a sync profile."));
        std::string error;
        if (!library.Open(profile.root.toStdString(), error)) return fail(error);
        if (!lock.Acquire(library.Root(), profile.id, error)) return fail(error);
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
        for (auto it = links.constBegin(); it != links.constEnd(); ++it) {
            bool numeric = false;
            const auto localId = it.key().toLongLong(&numeric);
            const auto row = it.value().toObject();
            if (!numeric || localId <= 0 || row.value("scope").toString().size() != 64 ||
                !row.value("remote").isString() || !row.value("localBase").isObject() ||
                !row.value("remoteBase").isObject() || !row.value("revision").isString() ||
                (row.value("remote").toString().isEmpty() &&
                 row.value("pending").toObject().value("operation").toString() != "create"))
                return fail(tr("The desktop sync history contains an invalid record link."));
        }
        return {};
    }

    Error save() {
        std::string error;
        const QJsonObject object{{"version", 1}, {"sources", sources}, {"links", links}};
        const auto data = QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString();
        return store.SetDeviceValue(ledgerOwner, ledgerKey, data, &error) ? Error{} : fail(error);
    }

    frondSync::SyncLibrary library;
    frondSync::ProfileSyncLock lock;
    frondSync::SyncProfile store;
    QJsonObject sources;
    QJsonObject links;
};

struct Change {
    enum class Action { import, exportRecord, removeLocal, removeRemote, checkpoint };
    Action action;
    qint64 local{};
    QString remote;
};

struct Plan {
    Preview preview;
    QMap<qint64, PimRecord> local;
    QMap<QString, RemoteRecord> remote;
    QList<Change> changes;
    Collection collection;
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

void skipUnrepresentableImports(const Profile& profile, Ledger& ledger, Plan& plan) {
    if (!plan.preview.toFrondly) return;
    const auto assignments = ledger.library.Assignments();
    const auto assignedPalm = [&](const frondSync::Assignment& assignment) {
        return palmAssignment(assignment, profile);
    };
    if (profile.hasOnlyWindowsMobile && profile.hasOnlyWindowsMobile(ledger.store.PcId()) &&
        std::none_of(assignments.begin(), assignments.end(), assignedPalm)) return;

    CategoryNames localNames;
    for (const auto& record : plan.local)
        if (!record.deleted && !record.archived && !record.category.empty())
            localNames.insert(QString::fromStdString(record.category));
    QList<CategoryNames> knownCategories{localNames};
    for (const auto& assignment : assignments) {
        if (!assignedPalm(assignment)) continue;
        for (const auto& name : palmDatabases(plan.collection.kind)) {
            const auto stored = backupCategories(ledger, assignment.deviceKey, name.toStdString());
            if (stored) knownCategories.append(localNames | *stored);
        }
    }
    auto current = plan.changes.begin();
    while (current != plan.changes.end()) {
        if (current->action != Change::Action::import) {
            ++current;
            continue;
        }
        const auto& remote = plan.remote[current->remote].record;
        const auto link = ledger.links.value(sid(current->local)).toObject();
        const auto record = current->local ? mergeRemote(plan.local.value(current->local), link.value("remoteBase").toObject(), remote)
                                           : remote;
        const auto category = QString::fromStdString(record.category);
        const bool categoryFits = category.isEmpty() ||
            std::all_of(knownCategories.cbegin(), knownCategories.cend(), [&](const auto& names) {
                return names.size() < 15 || names.contains(category);
            });
        if (categoryFits && fitsPalm(record)) {
            if (!category.isEmpty()) for (auto& names : knownCategories) names.insert(category);
            ++current;
            continue;
        }
        current = plan.changes.erase(current);
        --plan.preview.toFrondly;
        ++plan.preview.skipped;
        ++plan.preview.palmSkipped;
    }
}

void conflict(Plan& plan, const PimRecord* local, const PimRecord* remote, const QString& reason) {
    plan.preview.conflicts.append({local ? describe(*local) : tr("No matching record"),
                                   remote ? describe(*remote) : tr("No matching record"), reason});
}

void add(Plan& plan, Change::Action action, qint64 local, const QString& remote) {
    using Action = Change::Action;
    plan.changes.append({action, local, remote});
    switch (action) {
        case Action::import: ++plan.preview.toFrondly; break;
        case Action::exportRecord: ++plan.preview.toDesktop; break;
        case Action::removeLocal:
        case Action::removeRemote: ++plan.preview.deletions; break;
        case Action::checkpoint: ++plan.preview.links; break;
    }
}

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

void planLinked(Plan& plan, const PimRecord& record, const RemoteRecord* item, const QJsonObject& link,
                bool includeDeletions) {
    using Action = Change::Action;
    const QString id = link.value("remote").toString();
    const auto local = dataOf(record);
    const auto remote = item ? dataOf(item->record) : QJsonObject{};
    const auto pending = link.value("pending").toObject();
    const auto oldLocal = link.value("localBase").toObject();
    const auto oldRemote = link.value("remoteBase").toObject();
    const bool localChanged = local != oldLocal;
    const bool remoteChanged = remote != oldRemote;
    const bool remoteRevisionChanged = item && item->revision != link.value("revision").toString();

    if (excluded(record) || (item && (!item->supported || excluded(item->record)))) {
        ++plan.preview.skipped;
        return;
    }
    if (!pending.isEmpty()) {
        const auto outbound = pending.value("record").toObject();
        const QString op = pending.value("operation").toString();
        if (local != outbound) {
            conflict(plan, &record, item ? &item->record : nullptr, tr("The local record changed before the previous write was confirmed."));
            return;
        }
        if ((op == "update" && item && remote == outbound) || (op == "remove" && !item)) {
            add(plan, Action::checkpoint, record.id, id);
            return;
        }
        if (op == "create" && id.isEmpty() && plan.collection.writable) {
            add(plan, Action::exportRecord, record.id, {});
            return;
        }
        if (item && !remoteChanged && !remoteRevisionChanged && !item->revision.isEmpty()) {
            if (op == "update" && plan.collection.writable) {
                add(plan, Action::exportRecord, record.id, id);
                return;
            }
            if (op == "remove" && plan.collection.deletable && includeDeletions) {
                add(plan, Action::removeRemote, record.id, id);
                return;
            }
        }
        conflict(plan, &record, item ? &item->record : nullptr, tr("A previous desktop write could not be confirmed."));
        return;
    }

    if (!localChanged && !remoteChanged) return;
    if (record.deleted && !item) {
        add(plan, Action::checkpoint, record.id, id);
        return;
    }
    if (oldRemote.isEmpty()) {
        conflict(plan, &record, item ? &item->record : nullptr, tr("A previously deleted record reappeared."));
        return;
    }
    if (localChanged && remoteChanged) {
        if (item && local == remote) add(plan, Action::checkpoint, record.id, id);
        else conflict(plan, &record, item ? &item->record : nullptr, tr("Both versions changed since the last sync."));
        return;
    }
    if (!item) {
        if (includeDeletions) add(plan, Action::removeLocal, record.id, id);
        else ++plan.preview.skipped;
        return;
    }
    if (!localChanged) {
        if (record.deleted) conflict(plan, &record, &item->record, tr("The deleted local record changed on the desktop."));
        else add(plan, Action::import, record.id, id);
        return;
    }
    if (record.deleted) {
        if (includeDeletions && plan.collection.deletable && !item->revision.isEmpty() && !remoteRevisionChanged)
            add(plan, Action::removeRemote, record.id, id);
        else ++plan.preview.skipped;
    } else if (plan.collection.writable && !item->revision.isEmpty()) {
        add(plan, Action::exportRecord, record.id, id);
    } else {
        ++plan.preview.skipped;
    }
}

Error planSync(const Profile& profile, Provider& provider, const Source& source, Ledger& ledger,
               bool includeDeletions, Plan& plan) {
    if (const auto error = load(provider, source, ledger, plan); error.status != Status::ok) return error;
    using Action = Change::Action;
    const QString scope = sourceKey(source);
    QSet<QString> paired;
    bool pendingCreation = false;
    QMap<QString, QList<qint64>> localNames;
    QMap<QString, QList<QString>> remoteNames;
    QSet<QString> reservedNames;
    QList<qint64> localUnlinked;
    for (auto it = plan.local.cbegin(); it != plan.local.cend(); ++it) {
        const auto localId = sid(it.key());
        const auto link = ledger.links.value(localId).toObject();
        if (!link.isEmpty()) {
            if (link.value("scope").toString() == scope) {
                const auto id = link.value("remote").toString();
                if (!id.isEmpty() && paired.contains(id)) return fail(tr("The desktop sync history links a record twice."));
                if (!id.isEmpty()) paired.insert(id);
                else pendingCreation = true;
                const auto remote = plan.remote.constFind(id);
                planLinked(plan, it.value(), remote == plan.remote.cend() ? nullptr : &remote.value(), link, includeDeletions);
            } else if (!it->deleted && !identity(it.value()).isEmpty()) {
                reservedNames.insert(identity(it.value()));
            }
            continue;
        }
        if (it->deleted) continue;
        if (excluded(it.value())) {
            ++plan.preview.skipped;
            if (!identity(it.value()).isEmpty()) reservedNames.insert(identity(it.value()));
            continue;
        }
        localUnlinked.append(it.key());
        localNames[identity(it.value())].append(it.key());
    }
    for (const auto& [id, item] : plan.remote.asKeyValueRange())
        if (!paired.contains(id)) remoteNames[identity(item.record)].append(id);
    QSet<QString> initialCollisions;
    for (const auto localId : localUnlinked) {
        const auto& local = plan.local[localId];
        const auto name = identity(local);
        const auto possible = remoteNames.value(name);
        if (!possible.isEmpty()) {
            for (const auto& id : possible) initialCollisions.insert(id);
            const RemoteRecord* remote = possible.size() == 1 ? &plan.remote[possible.first()] : nullptr;
            if (remote && !name.isEmpty() && remote->supported && !excluded(remote->record) &&
                localNames.value(name).size() == 1 && dataOf(local) == dataOf(remote->record)) {
                add(plan, Action::checkpoint, localId, remote->id);
            } else {
                conflict(plan, &local, remote ? &remote->record : nullptr, tr("An unpaired desktop record may describe the same item."));
            }
        } else if (plan.collection.writable) {
            add(plan, Action::exportRecord, localId, {});
        } else {
            ++plan.preview.skipped;
        }
    }
    for (auto it = plan.remote.cbegin(); it != plan.remote.cend(); ++it) {
        if (paired.contains(it.key()) || initialCollisions.contains(it.key())) continue;
        // A create may have reached the desktop without its reply. Resolve it before importing unmatched records.
        if (pendingCreation || reservedNames.contains(identity(it->record)) || !it->supported || excluded(it->record))
            ++plan.preview.skipped;
        else add(plan, Action::import, 0, it.key());
    }

    skipUnrepresentableImports(profile, ledger, plan);
    QJsonArray locals, remotes, planned;
    for (const auto& [id, record] : plan.local.asKeyValueRange())
        locals.append(QJsonObject{{"id", sid(id)}, {"revision", sid(record.revision)}, {"data", dataOf(record)}});
    for (const auto& [id, item] : plan.remote.asKeyValueRange())
        remotes.append(QJsonObject{{"id", id}, {"revision", item.revision}, {"supported", item.supported},
                                   {"data", dataOf(item.record)}});
    for (const auto& change : plan.changes)
        planned.append(QJsonObject{{"action", static_cast<int>(change.action)}, {"local", sid(change.local)},
                                   {"remote", change.remote}});
    plan.preview.ticket = hash({{"source", encodeSource(source)}, {"links", ledger.links}, {"local", locals},
                                {"remote", remotes}, {"planned", planned}, {"deletions", includeDeletions},
                                {"write", plan.collection.writable}, {"delete", plan.collection.deletable}});
    return {};
}

QJsonObject checkpoint(const QString& scope, const PimRecord& local, const QString& remoteId, const RemoteRecord* remote) {
    return {{"scope", scope}, {"remote", remoteId}, {"localBase", dataOf(local)},
            {"remoteBase", remote ? dataOf(remote->record) : QJsonObject{}},
            {"revision", remote ? remote->revision : QString{}}};
}

PimRecord mergeRemote(PimRecord local, const QJsonObject& previous, const PimRecord& remote) {
    const auto before = recordOf(remote.kind, previous);
    for (const auto& [key, value] : before.fields) local.fields.erase(key);
    for (const auto& [key, value] : remote.fields) local.fields[key] = value;
    for (const auto& [key, value] : before.extras) local.extras.erase(key);
    for (const auto& [key, value] : remote.extras) local.extras[key] = value;
    if (local.category == before.category || !remote.category.empty()) local.category = remote.category;
    return local;
}

Error changeLocal(Ledger& ledger, const QString& scope, const Change& change, PimRecord local, const RemoteRecord* remote) {
    std::string error;
    if (!ledger.store.BeginPimChange(error)) return fail(error);
    if (change.action == Change::Action::import) {
        const auto link = ledger.links.value(sid(local.id)).toObject();
        local = local.id ? mergeRemote(std::move(local), link.value("remoteBase").toObject(), remote->record) : remote->record;
        local.id = change.local;
        if (!ledger.store.SavePimRecord(local, error)) {
            ledger.store.RollBackPimChange();
            return fail(error);
        }
    } else if (change.action == Change::Action::removeLocal) {
        if (!ledger.store.DeletePimRecord(local.id, local.revision, error)) {
            ledger.store.RollBackPimChange();
            return fail(error);
        }
        local.deleted = true;
    } else {
        const auto fresh = ledger.store.FindPimRecord(local.id);
        if (!fresh || fresh->revision != local.revision) {
            ledger.store.RollBackPimChange();
            return fail(tr("The local record changed after the preview."), Status::conflict);
        }
    }
    const auto key = sid(local.id);
    ledger.links.insert(key, checkpoint(scope, local, change.remote, remote));
    if (const auto failure = ledger.save(); failure.status != Status::ok) {
        ledger.store.RollBackPimChange();
        return failure;
    }
    if (!ledger.store.CommitPimChange(error)) {
        ledger.store.RollBackPimChange();
        return fail(error);
    }
    return {};
}

Error changeRemote(Provider& provider, const Collection& collection, Ledger& ledger, const QString& scope,
                   const Change& change, const PimRecord& local, const RemoteRecord* remote, QSet<QString>& known) {
    const auto fresh = ledger.store.FindPimRecord(local.id);
    if (!fresh || fresh->revision != local.revision)
        return fail(tr("The local record changed after the preview."), Status::conflict);
    const auto key = sid(local.id);
    auto link = ledger.links.value(key).toObject();
    const auto prior = link.value("pending").toObject();
    WriteRequest request;
    request.record = local;
    request.id = change.remote;
    request.expectedRevision = remote ? remote->revision : QString{};
    if (change.action == Change::Action::removeRemote) request.operation = WriteRequest::Operation::remove;
    else if (!request.id.isEmpty()) request.operation = WriteRequest::Operation::update;
    else request.createKey = prior.value("createKey").toString(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString operation = request.operation == WriteRequest::Operation::remove ? QStringLiteral("remove")
                              : request.operation == WriteRequest::Operation::update ? QStringLiteral("update")
                              : QStringLiteral("create");
    if (link.isEmpty()) link = checkpoint(scope, local, change.remote, remote);
    link.insert("pending", QJsonObject{{"operation", operation}, {"record", dataOf(local)}, {"createKey", request.createKey}});
    ledger.links.insert(key, link);
    if (const auto failure = ledger.save(); failure.status != Status::ok) return failure;
    RemoteRecord result;
    const auto written = provider.write(collection, request, result);
    if (written.status != Status::ok) {
        if (written.status == Status::unsupported) {
            if (!prior.isEmpty()) return written;
            if (request.operation == WriteRequest::Operation::create) ledger.links.remove(key);
            else {
                link.remove("pending");
                ledger.links.insert(key, link);
            }
            if (const auto failure = ledger.save(); failure.status != Status::ok) return failure;
        }
        return written;
    }
    if (result.id.isEmpty() || (!request.id.isEmpty() && result.id != request.id) ||
        (request.id.isEmpty() && known.contains(result.id)))
        return fail(tr("The desktop source returned a conflicting record ID."));
    if (request.operation == WriteRequest::Operation::remove) {
        ledger.links.insert(key, checkpoint(scope, local, result.id, nullptr));
    } else {
        if (result.record.kind != collection.kind || result.record.deleted || !result.supported)
            return fail(tr("The desktop source could not confirm the saved record."));
        ledger.links.insert(key, checkpoint(scope, local, result.id, &result));
        known.insert(result.id);
    }
    return ledger.save();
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
                const QString& ticket, Outcome& result) {
    Ledger ledger;
    if (const auto error = ledger.open(selected); error.status != Status::ok) return error;
    Plan plan;
    if (const auto error = planSync(selected, provider, source, ledger, includeDeletions, plan); error.status != Status::ok) return error;
    if (ticket.isEmpty() || plan.preview.ticket != ticket)
        return fail(tr("The records changed after the preview. Preview them again."), Status::conflict);
    const auto scope = sourceKey(source);
    QSet<QString> known;
    for (const auto& value : ledger.links) {
        const auto link = value.toObject();
        if (link.value("scope").toString() == scope) known.insert(link.value("remote").toString());
    }
    for (const auto& change : plan.changes) {
        if (stopped()) return fail(tr("Desktop sync stopped."));
        const auto remote = plan.remote.constFind(change.remote);
        const RemoteRecord* item = remote != plan.remote.cend() ? &remote.value() : nullptr;
        const auto local = plan.local.value(change.local);
        const bool outbound = change.action == Change::Action::exportRecord || change.action == Change::Action::removeRemote;
        const auto error = outbound ? changeRemote(provider, plan.collection, ledger, scope, change, local, item, known)
                                    : changeLocal(ledger, scope, change, local, item);
        if (error.status == Status::unsupported) {
            result.skipped.append(error.message);
            continue;
        }
        if (error.status != Status::ok) return error;
        ++result.completed;
    }
    return {};
}

}  // namespace frondly::pim
