#include "RecordPolicy.h"
#include "sync/PimRules.h"
#include <QJsonArray>
#include "RecordSnapshot.h"
#include "SyncRules.h"
#include "HandheldCheck.h"

#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QSaveFile>
#include <QJsonDocument>

namespace frondSync {
namespace {
void write(SyncProfile& profile, const std::string& scope, const char* key, QJsonArray data) {
    std::string error;
    if (!profile.SetDeviceValue(scope, key, QJsonDocument(data).toJson(QJsonDocument::Compact).toStdString(), &error))
        throw std::runtime_error(error);
}

QJsonArray read(SyncProfile& profile, const std::string& scope, const char* key) {
    const auto data = profile.DeviceValue(scope, key);
    if (data.empty()) return {};
    const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(data));
    if (!doc.isArray()) throw std::runtime_error("Cannot read the handheld's sync settings or history.");
    return doc.array();
}


}

std::shared_ptr<SyncRules> activeRules() { return CurrentHandheldCheck().rules; }
Rule rule(PimKind kind) {
    auto rules = activeRules();
    return rules ? rules->items[int(kind)] : Rule{};
}
Rule fileRule() {
    auto rules = activeRules();
    return rules ? rules->items[4] : Rule{};
}

// A queued item with a receipt may already have reached the handheld.
void beginInstall(SyncProfile& profile, const InstallItem& item) {
    auto rules = activeRules();
    const auto marker = "install-started-" + std::to_string(item.id);
    const bool uncertain = profile.DeviceValue({}, marker) == item.sha256 && !item.sha256.empty();
    if (uncertain || (rules && rules->coordinated)) {
        const auto question = (uncertain ? "Delivery wasn't confirmed. Check the handheld first. Send again?\n"
                                         : "Send this app or database to the handheld?\n") + item.fileName;
        if (!rules || !rules->ask || rules->ask(question, 1) != "apply")
            throw std::runtime_error("Install still queued. Check Apps before trying again.");
    }
    std::string error;
    if (rules && !profile.SetDeviceValue({}, marker, item.sha256, &error)) throw std::runtime_error(error);
}

void SyncRules::keepNote(const std::string& path, const Bytes& object) const {
    const auto policy = items[int(PimKind::memos)];
    if (noteProfile.empty() || !policy.receive() || policy.preview || previewAll) return;

    // RRA stores attributes, a terminated UTF-16 path and two flag bytes before the PWI.
    size_t pos = 4;
    while (pos+1 < object.size() && (object[pos] || object[pos+1])) pos += 2;
    pos += 4;
    if (pos >= object.size()) return;
    const QByteArrayView bytes(reinterpret_cast<const char*>(object.data()+pos), object.size()-pos);
    auto title = QString::fromStdString(path).section('\\',-1).chopped(4).left(48);
    for (auto& c : title) if (!c.isLetterOrNumber() && c!='-') c = '_';
    const auto digest = QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex();
    QDir root(QString::fromStdString(noteProfile));
    const auto folder = root.filePath("Note originals");
    const auto fail = [] { throw std::runtime_error("Cannot keep a copy of the Pocket PC note."); };
    if (QFileInfo(folder).isSymLink() || (!root.exists("Note originals") && !root.mkdir("Note originals"))) fail();
    const auto name = folder+"/Note-"+title+"-"+QString::fromLatin1(digest)+".pwi";
    if (QFileInfo(name).isSymLink()) fail();
    if (QFileInfo::exists(name)) {
        QFile file(name);
        if (!file.open(QIODevice::ReadOnly) || file.size()!=bytes.size() || file.read(bytes.size())!=bytes) fail();
        return;
    }
    QSaveFile file(name);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes.data(),bytes.size())!=bytes.size() || !file.commit()) fail();
}

void SyncRules::load(SyncProfile& profile, const std::string& key, bool pocket, bool sendMemos) {
    items = {};
    const auto saved = read(profile, scope, "rules");
    if (saved.isEmpty()) {
        if (pocket && !sendMemos) items[3].direction = Direction::receive;
        for (int i = 0; i < 4; ++i)
            if (profile.GetPimAction(key,PimKind(i)) == PimAction::skip) items[i].direction = Direction::off;
        return;
    }
    if (saved.size() != 5) throw std::runtime_error("Incomplete sync rules.");
    for (int i = 0; i < 5; ++i) {
        const int direction = saved[i]["direction"].toInt(-1);
        if (direction < 0 || direction > 3) throw std::runtime_error("Unknown sync direction.");
        items[i] = {Direction(direction), saved[i]["deletes"].toBool(), saved[i]["preview"].toBool(true)};
    }
}

void SyncRules::save(SyncProfile& profile) {
    QJsonArray rows;
    for (auto item : items) rows.append(QJsonObject{{"direction",int(item.direction)}, {"deletes",item.deletes}, {"preview",item.preview}});
    write(profile, scope, "rules", rows);
}

void SyncRules::start(SyncProfile& profile, const std::string& key, bool pocket, bool sendMemos) {
    load(profile,key,pocket,sendMemos);
    if (previewAll) for (auto& item : items) item.preview = true;
    before.clear();
    outbound = skipped = 0;
    for (int i = 0; i < 4; ++i) {
        if (items[i].off()) continue;
        const auto kind = PimKind(i);
        std::string error;
        if (profile.GetPimAction(key,kind) != PimAction::synchronize &&
            !profile.SetPimAction(key,kind,PimAction::synchronize,error)) throw std::runtime_error(error);
        std::vector<PimRecord> rows;
        if (!profile.ReadPimRecords(kind,true,rows,error)) throw std::runtime_error(error);
        for (auto& r : rows) before.emplace(r.id,std::move(r));
    }
}

QJsonArray SyncRules::history(SyncProfile& profile) const { return read(profile,scope,"changes"); }

void SyncRules::finish(SyncProfile& profile, int installed, const std::string& files) {
    auto runs = history(profile);
    QJsonArray changes;
    int hidden = 0;
    for (int i = 0; i < 4; ++i) {
        if (items[i].off()) continue;
        std::vector<PimRecord> rows;
        std::string error;
        if (!profile.ReadPimRecords(PimKind(i),true,rows,error)) throw std::runtime_error(error);
        for (const auto& r : rows) {
            auto old = before.find(r.id);
            if (old != before.end() && old->second.revision == r.revision) continue;
            if (r.secret || (old != before.end() && old->second.secret)) { ++hidden; continue; }
            QJsonObject change{{"id",qint64(r.id)},{"revision",qint64(r.revision)},{"kind",i}};
            if (old != before.end()) change["before"] = dataOf(old->second);
            changes.append(change);
        }
    }
    runs.prepend(QJsonObject{{"date",QDateTime::currentDateTime().toString(Qt::ISODate)}, {"records",changes},
                            {"private",hidden}, {"sent",outbound}, {"skipped",skipped}, {"installs",installed},
                            {"files",!files.empty()}});
    while (runs.size() > 20) runs.removeLast();
    write(profile,scope,"changes",runs);
    before.clear();
    if (const auto check = CurrentHandheldCheck(); skipped && check.leftOut)
        check.leftOut("Changes left for later: " + std::to_string(skipped) + ".",false);
}

bool SyncRules::undo(SyncProfile& profile, const QJsonObject& change) {
    auto current = profile.FindPimRecord(change["id"].toInteger());
    if (!current || current->secret || int(current->kind) != change["kind"].toInt() ||
        current->revision != change["revision"].toInteger()) return false;
    std::string error;
    if (!change.contains("before")) return profile.DeletePimRecord(current->id,current->revision,error);
    auto restored = recordOf(current->kind,change["before"].toObject());
    restored.id = current->id;
    restored.revision = current->revision;
    return profile.SavePimRecord(restored,error);
}

QString describeRecord(const PimRecord* r) {
    if (!r || r->deleted || r->archived) return "(absent)";
    if (r->secret) return "(private)";
    QStringList lines;
    if (!r->category.empty()) lines << QString::fromStdString(r->category);
    for (const auto& [name,text] : r->fields)
        if (!text.empty()) lines << QString::fromStdString(name + "  " + text);
    if (!r->extras.empty()) lines << QString("Additional fields  %1").arg(r->extras.size());
    return lines.join('\n');
}

bool allowRemoval(Rule policy, const std::string& name, bool send, int count, int linked, bool partial) {
    if (!count) return true;
    auto rules = activeRules();
    if (!policy.deletes || !(send ? policy.send() : policy.receive())) {
        if (rules) rules->skipped += count;
        return false;
    }
    if (!rules || (!rules->coordinated && !partial && !largeRemoval(count,linked))) return true;
    const auto message = QString("%1\nRemove %2 of %3 linked items (%4%) from the %5?")
        .arg(QString::fromStdString(name)).arg(count).arg(linked).arg(linked ? 100LL*count/linked : 100)
        .arg(send ? "handheld" : "computer");
    if (rules->ask && rules->ask(message.toStdString(),1) == "apply") return true;
    rules->skipped += count;
    return false;
}

Decision review(SyncProfile& profile, PimKind kind, const PimRecord* computer, const PimRecord* handheld,
                bool send, bool conflict, bool both) {
    auto rules = activeRules();
    if (!rules) return Decision::apply;
    const auto policy = rule(kind);
    const auto source = send ? computer : handheld;
    const bool removing = !source || source->deleted || source->archived;
    const auto defer = [&] {
        ++rules->skipped;
        return Decision::defer;
    };
    if (!(send ? policy.send() : policy.receive()) || (removing && !policy.deletes) ||
        (conflict && policy.direction != Direction::both)) return defer();
    if (!policy.preview && !conflict) {
        if (send) ++rules->outbound;
        return Decision::apply;
    }
    const auto title = QString("%1   %2").arg(PimKindName(kind),
        conflict ? "Both changed" : send ? "Computer → handheld" : "Handheld → computer");
    const auto text = QJsonDocument(QJsonArray{title,describeRecord(computer),describeRecord(handheld)})
                          .toJson(QJsonDocument::Compact).toStdString();
    const auto answer = rules->ask ? rules->ask(text,conflict ? both ? 3 : 2 : 1) : "";
    if (computer && computer->id) {
        const auto now = profile.FindPimRecord(computer->id);
        if (!now || now->revision != computer->revision) throw std::runtime_error("Record changed during preview. Sync again.");
    }
    if (conflict) {
        if (answer == "both" && both) return Decision::both;
        if (answer == "computer" && (policy.deletes || (computer && !computer->deleted && !computer->archived))) return Decision::computer;
        if (answer == "handheld" && (policy.deletes || (handheld && !handheld->deleted && !handheld->archived))) return Decision::handheld;
    } else if (answer == "apply") {
        if (send) ++rules->outbound;
        return Decision::apply;
    }
    return defer();
}
}


namespace frondSync {
void configureAirJudge(SyncJudge& judge, const std::vector<PimKind>& kinds) {
    const auto rules = activeRules();
    const bool privates = privateSyncEnabled();
    for (const auto kind : kinds) {
        const auto policy = rule(kind);
        judge.rules[kind] = {SyncDirection(policy.direction), policy.deletes, privates, policy.preview};
    }
    if (!rules) return;
    judge.previewAll = rules->previewAll;
    judge.askAllRemovals = rules->coordinated;
    judge.decideRemovals = [rules](const SyncRemovals& batch) {
        const auto message = QString("%1\nRemove %2 of %3 linked items%5 from the %4?")
            .arg(PimKindName(batch.kind)).arg(batch.count).arg(batch.linked)
            .arg(batch.from == SyncSide::device ? "handheld" : "computer")
            .arg(batch.linked ? QString(" (%1%)").arg(100LL * batch.count / batch.linked) : QString());
        return rules->ask && rules->ask(message.toStdString(), 1) == "apply";
    };
    judge.decide = [rules](const SyncChange& change) {
        if (!rules->ask) return SyncDecision::defer;
        const bool conflict = change.what == SyncChange::What::conflict;
        const auto title = QString("%1   %2").arg(PimKindName(change.kind),
            change.possibleMatch ? "Possible duplicate" : conflict ? "Both changed" : change.to == SyncSide::device ? "Computer → handheld" : "Handheld → computer");
        const auto text = QJsonDocument(QJsonArray{title, describeRecord(change.computer ? &*change.computer : nullptr),
            describeRecord(change.device ? &*change.device : nullptr)}).toJson(QJsonDocument::Compact).toStdString();
        const auto answer = rules->ask(text, conflict ? (change.Allows(SyncDecision::both) ? 3 : 2) : 1);
        const auto decision = answer == "apply" ? SyncDecision::apply : answer == "both" ? SyncDecision::both :
            answer == "handheld" ? SyncDecision::handheld : answer == "computer" ? SyncDecision::computer : SyncDecision::defer;
        return change.Allows(decision) ? decision : SyncDecision::defer;
    };
}

frondDevice::JobControl configureSync(frondDevice::SyncRequest& request, const std::vector<PimKind>& kinds) {
    SyncJudge judge;
    configureAirJudge(judge, kinds);
    if (activeRules()) request.rules = std::move(judge.rules);
    request.previewAll = judge.previewAll;
    request.askAllRemovals = judge.askAllRemovals;
    frondDevice::JobControl control;
    control.decideMatch = judge.decide;
    control.decide = std::move(judge.decide);
    control.decideRemovals = std::move(judge.decideRemovals);
    return control;
}

void recordReceipts(const std::vector<SyncReceipt>& receipts) {
    if (const auto rules = activeRules()) {
        for (const auto& receipt : receipts) {
            rules->outbound += receipt.toDevice;
            rules->skipped += receipt.deferred + receipt.skipped + receipt.privates + receipt.unsupported;
        }
    }
}
}
