#include "Graph.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace frondly::pim::native {
namespace {
const QString base = "https://graph.microsoft.com/v1.0/me";
const Error invalid{Status::unavailable, "Microsoft 365 returned an incomplete list."};
const QByteArray preference = "IdType=\"ImmutableId\", outlook.timezone=\"UTC\"";

bool contact(const QJsonObject& obj, PimRecord& r) {
    bool normal = false;
    for (const auto& v : obj["singleValueExtendedProperties"].toArray()) {
        auto p = v.toObject();
        if (p["id"].toString().compare("Integer 0x36", Qt::CaseInsensitive) == 0 ||
            p["id"].toString().compare("Integer 0x0036", Qt::CaseInsensitive) == 0) {
            if (p["value"].toString() != "0") return false;
            normal = true;
        }
    }
    if (!normal) return false;
    for (const char* name : {"givenName","surname","companyName","jobTitle","mobilePhone"})
        if (!obj[name].isString() && !obj[name].isNull()) return false;
    for (const char* name : {"businessPhones","homePhones","emailAddresses"}) {
        if (!obj[name].isArray()) return false;
        for (const auto& v : obj[name].toArray()) {
            const auto value = v.isObject() && QString::fromLatin1(name) == "emailAddresses"
                ? v.toObject()["address"].toString() : v.toString();
            if (value.isEmpty()) return false;
        }
    }
    put(r,"firstName",obj["givenName"].toString());
    put(r,"lastName",obj["surname"].toString());
    put(r,"company",obj["companyName"].toString());
    put(r,"title",obj["jobTitle"].toString());
    int slot = 0;
    auto number = [&](const QString& value, const QString& type) {
        if (value.isEmpty()) return;
        auto suffix = std::to_string(++slot);
        put(r,"phone" + suffix,value);
        put(r,"phoneLabel" + suffix,type);
    };
    for (const auto& v : obj["businessPhones"].toArray()) number(v.toString(),"0");
    for (const auto& v : obj["homePhones"].toArray()) number(v.toString(),"1");
    number(obj["mobilePhone"].toString(),"7");
    for (const auto& v : obj["emailAddresses"].toArray()) number(v.toObject()["address"].toString(),"4");
    return slot <= 7;
}

bool event(const QJsonObject& obj, PimRecord& r) {
    if (!obj["subject"].isString() || !obj["location"].isObject() ||
        !obj["location"].toObject()["displayName"].isString()) return false;
    if (obj["sensitivity"] != "normal" || obj["type"] != "singleInstance" ||
        obj["isCancelled"].toBool(true) || !obj["attendees"].isArray() ||
        !obj["attendees"].toArray().isEmpty() || !obj["isAllDay"].isBool()) return false;
    const bool allDay = obj["isAllDay"].toBool();
    auto local = [allDay](QJsonObject t) -> QDateTime {
        if (t["timeZone"] != "UTC") return {};
        auto utc = QDateTime::fromString(t["dateTime"].toString() + "Z", Qt::ISODate);
        if (!utc.isValid()) return {};
        if (allDay && utc.time() != QTime(0,0)) return {};
        return allDay ? utc.date().startOfDay() : utc.toLocalTime();
    };
    put(r,"summary",obj["subject"].toString());
    put(r,"location",obj["location"].toObject()["displayName"].toString());
    return setTimes(r, {local(obj["start"].toObject()),local(obj["end"].toObject()),allDay});
}

class Graph final : public Store {
    const QString token;
    google::Exchange send;
    Error get(const QUrl& url, QJsonObject& object) {
        if (token.isEmpty() || token.contains('\r') || token.contains('\n'))
            return {Status::unauthorized, "Sign in to Microsoft 365."};
        const auto reply = send({url,"GET",{{"Authorization","Bearer " + token.toUtf8()}, {"Prefer", preference}},{}});
        if (reply.status == 401 || reply.status == 403)
            return {Status::unauthorized, "Microsoft 365 access was refused. Reconnect the source."};
        if (reply.status == 429) return {Status::unavailable, "Microsoft 365 is busy. Try later."};
        if (reply.status != 200 || reply.interrupted) return invalid;
        object = QJsonDocument::fromJson(reply.body).object();
        if (object.isEmpty() || object.contains("error")) return invalid;
        return {};
    }
    template<typename Add> Error pages(QUrl url, Add add) {
        QSet<QUrl> visited;
        QSet<QString> ids;
        while (true) {
            if (!url.isValid() || url.scheme() != "https" || url.authority() != "graph.microsoft.com" ||
                !url.path().startsWith("/v1.0/") || url.hasFragment() || visited.contains(url) || visited.size() >= 128)
                return invalid;
            visited.insert(url);
            QJsonObject page;
            if (auto error = get(url,page); error.status != Status::ok) return error;
            if (!page["value"].isArray()) return invalid;
            for (const auto& raw : page["value"].toArray()) {
                const auto object = raw.toObject();
                const auto id = object["id"].toString();
                if (id.isEmpty() || ids.contains(id) || ids.size() >= 50000) return invalid;
                ids.insert(id);
                add(id,object);
            }
            if (!page.contains("@odata.nextLink")) return {};
            url = QUrl(page["@odata.nextLink"].toString(), QUrl::StrictMode);
        }
    }
 public:
    Graph(QString t, google::Exchange s) : token(std::move(t)), send(std::move(s)) {}
    Error folders(PimKind k, QString& account, QList<Collection>& result) override {
        if (k != PimKind::contacts && k != PimKind::calendar)
            return {Status::unsupported, "Choose contacts or calendar."};
        QJsonObject me;
        if (auto error = get(QUrl(base + "?$select=id"), me); error.status != Status::ok) return error;
        account = me["id"].toString();
        if (account.isEmpty()) return invalid;
        const bool contacts = k == PimKind::contacts;
        if (contacts) result.append({"default","Contacts",k,false,false});
        return pages(QUrl(base + (contacts ? "/contactFolders?$select=id,displayName" : "/calendars?$select=id,name")),
            [&](const QString& id, const QJsonObject& folder) {
                result.append({id,folder[contacts ? "displayName" : "name"].toString(),k,false,false});
            });
    }
    Error read(const Collection& c, QList<RemoteRecord>& rows) override {
        const auto id = QString::fromLatin1(QUrl::toPercentEncoding(c.id));
        const bool contacts = c.kind == PimKind::contacts;
        auto url = base;
        if (contacts) {
            if (id != "default") url += "/contactFolders/" + id;
            url += "/contacts?$select=id,changeKey,givenName,surname,companyName,jobTitle,businessPhones,homePhones,mobilePhone,emailAddresses"
                   "&$expand=singleValueExtendedProperties($filter=id eq 'Integer 0x0036')";
        } else {
            url += "/calendars/" + id + "/events?$select=id,changeKey,type,sensitivity,isCancelled,attendees,subject,location,start,end,isAllDay";
        }
        return pages(QUrl(url), [&](const QString& key, const QJsonObject& obj) {
            RemoteRecord item;
            item.id = key;
            item.record.kind = c.kind;
            item.supported = contacts ? contact(obj,item.record) : event(obj,item.record);
            rows.append(finish(item,obj["changeKey"].toString()));
        });
    }
    Error save(const Collection&, const WriteRequest&, RemoteRecord&) override {
        return {Status::unsupported, "Microsoft 365 is read-only."};
    }
};
}
std::unique_ptr<Provider> graph(PimKind kind, const QString& token, google::Exchange send) {
    return provider(kind,std::make_unique<Graph>(token,std::move(send)));
}
}
