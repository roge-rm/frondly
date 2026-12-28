#include "NativeProvider.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace frondly::pim::native {
QString field(const PimRecord& record, const std::string& key) {
    const auto it = record.fields.find(key);
    return it == record.fields.end() ? QString{} : QString::fromStdString(it->second);
}

void put(PimRecord& record, const std::string& key, const QString& value) {
    if (!value.isEmpty()) record.fields[key] = QString(value).replace("\r\n", "\n").toStdString();
}

std::optional<Event> times(const PimRecord& r) {
    const auto date = QDate::fromString(field(r, "date"), Qt::ISODate);
    const auto last = field(r, "endDate");
    const auto start = field(r, "startTime"), end = field(r, "endTime");
    if (!date.isValid()) return {};
    if (start.isEmpty() && end.isEmpty() && last.isEmpty())
        return Event{date.startOfDay(), date.addDays(1).startOfDay(), true};
    const QDateTime a(date, QTime::fromString(start, "HH:mm"));
    const QDateTime b(last.isEmpty() ? date : QDate::fromString(last, Qt::ISODate), QTime::fromString(end, "HH:mm"));
    if (!a.isValid() || !b.isValid() || a >= b || a.toString("HH:mm") != start || b.toString("HH:mm") != end)
        return {};
    return Event{a, b, false};
}

bool setTimes(PimRecord& r, const Event& e) {
    if (!e.start.isValid() || !e.end.isValid() || e.start >= e.end) return false;
    put(r, "date", e.start.date().toString(Qt::ISODate));
    if (!e.allDay) {
        put(r, "startTime", e.start.toString("HH:mm"));
        put(r, "endTime", e.end.toString("HH:mm"));
        if (e.end.date() != e.start.date()) put(r, "endDate", e.end.date().toString(Qt::ISODate));
    }
    const auto back = times(r);
    return back && back->start == e.start && back->end == e.end;
}

RemoteRecord finish(RemoteRecord item, const QString& version) {
    if (!item.supported || item.record.secret || item.record.fields.empty()) {
        item.record = {};
        item.supported = false;
        item.problem = "Private, empty or unsupported desktop record.";
    }
    QJsonObject fields;
    for (const auto& [name, value] : item.record.fields)
        fields.insert(QString::fromStdString(name), QString::fromStdString(value));
    item.revision = QString::fromLatin1(QCryptographicHash::hash(version.toUtf8() + '\0' +
        QJsonDocument(fields).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    return item;
}

namespace {
class Native final : public Provider {
    PimKind kind;
    std::unique_ptr<Store> store;
    QList<Collection> known;
    bool selected(const Collection& c) const {
        return c.kind == kind && std::any_of(known.begin(), known.end(), [&](const auto& k) {
            return k.id == c.id && k.writable == c.writable;
        });
    }
 public:
    Native(PimKind k, std::unique_ptr<Store> s) : kind(k), store(std::move(s)) {}
    Error collections(QString& account, QList<Collection>& result) override {
        known.clear();
        result.clear();
        if (auto error = store->folders(kind, account, result); error.status != Status::ok) return error;
        QSet<QString> seen;
        for (auto& c : result) {
            if (account.isEmpty() || c.id.isEmpty() || seen.contains(c.id) || c.kind != kind)
                return {Status::unavailable, "The desktop returned an invalid folder list."};
            c.deletable = false;
            seen.insert(c.id);
        }
        known = result;
        return {};
    }
    Error snapshot(const Collection& c, Snapshot& result) override {
        result = {{}, false};
        if (!selected(c)) return {Status::conflict, "Choose the folder again."};
        QList<RemoteRecord> rows;
        if (auto error = store->read(c, rows); error.status != Status::ok) return error;
        QSet<QString> seen;
        for (const auto& r : rows) {
            if (r.id.isEmpty() || seen.contains(r.id) || r.revision.isEmpty() ||
                (r.supported && (r.record.kind != kind || r.record.secret)))
                return {Status::unavailable, "The desktop returned an invalid record list."};
            seen.insert(r.id);
        }
        result = {std::move(rows), true};
        return {};
    }
    std::optional<PimRecord> projected(const Collection&, const PimRecord& r) const override {
        if (r.kind != kind || r.secret || r.archived || r.deleted) return {};
        static const QSet<QString> keys[] = {
            {"firstName","lastName","company","title"},
            {"summary","date","endDate","startTime","endTime","location","note"},
            {"summary","complete","dueDate","note"}, {"text"}
        };
        PimRecord out;
        out.kind = kind;
        for (const auto& [key, value] : r.fields) {
            if (value.empty()) continue;
            if (keys[int(kind)].contains(QString::fromStdString(key))) out.fields[key] = value;
            else if (kind != PimKind::contacts || key.empty() || key.back() < '1' || key.back() > '7' ||
                     (key.substr(0, key.size()-1) != "phone" && key.substr(0, key.size()-1) != "phoneLabel"))
                return {};
        }
        if (kind == PimKind::contacts) {
            QSet<QString> labels;
            for (int i = 1; i <= 7; ++i) {
                const auto suffix = std::to_string(i);
                const auto phone = field(r, "phone" + suffix);
                if (phone.isEmpty()) continue;
                const auto label = field(r, "phoneLabel" + suffix);
                if (!QStringList{"0","1","4","7"}.contains(label) || labels.contains(label)) return {};
                labels.insert(label);
                put(out, "phone" + suffix, phone);
                put(out, "phoneLabel" + suffix, label);
            }
        }
        if (kind == PimKind::calendar && !times(r)) return {};
        if (kind == PimKind::tasks) {
            const auto date = field(r, "dueDate");
            if (!date.isEmpty() && !QDate::fromString(date, Qt::ISODate).isValid()) return {};
            if (!QStringList{"","0","1"}.contains(field(r, "complete"))) return {};
            if (field(out, "summary").isEmpty()) return {};
            if (field(out, "complete").isEmpty()) out.fields["complete"] = "0";
        }
        return out.fields.empty() ? std::nullopt : std::optional(out);
    }
    Error write(const Collection& c, const WriteRequest& request, RemoteRecord& result) override {
        result = {};
        if (!selected(c) || !c.writable || request.operation == WriteRequest::Operation::remove)
            return {Status::unsupported, "This desktop change is unavailable."};
        if (request.operation == WriteRequest::Operation::create) {
            if (request.retry) return {Status::unconfirmed, "Check the desktop for the earlier addition."};
            if (request.createKey.isEmpty() || !request.id.isEmpty()) return {Status::rejected, "Invalid addition."};
        } else if (request.expectedRevision.isEmpty() || request.id.isEmpty())
            return {Status::conflict, "Read the desktop again."};
        auto mapped = projected(c, request.record);
        if (!mapped) return {Status::unsupported, "Edit this record in the desktop app."};
        auto change = request;
        change.record = std::move(*mapped);
        if (auto error = store->save(c, change, result); error.status != Status::ok) return error;
        if (!result.supported || result.id.isEmpty() || result.revision.isEmpty() || result.record.kind != kind ||
            (!request.id.isEmpty() && request.id != result.id))
            return {Status::unconfirmed, "Could not verify the saved desktop record."};
        return {};
    }
};
}

std::unique_ptr<Provider> provider(PimKind kind, std::unique_ptr<Store> store) {
    return std::make_unique<Native>(kind, std::move(store));
}
}
