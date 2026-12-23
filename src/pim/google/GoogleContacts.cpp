#include "GoogleRecords.h"

#include <QCoreApplication>
#include <QDate>
#include <QJsonArray>

#include <algorithm>
#include <iterator>

namespace frondly::pim::google {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;

QString tr(const char* value) { return QCoreApplication::translate("GooglePim", value); }

constexpr auto addresses = "addresses";
constexpr auto phones = "phoneNumbers";
constexpr auto emails = "emailAddresses";

QString field(const PimRecord& record, const std::string& key)
{
    const auto index = record.fields.find(key);
    return index == record.fields.end() ? QString{} : QString::fromStdString(index->second);
}

void put(PimRecord& record, const std::string& key, const QString& value)
{
    if (!value.isEmpty()) record.fields[key] = value.toStdString();
}

QJsonObject first(const QJsonObject& object, const char* key)
{
    const auto values = object.value(key).toArray();
    return values.isEmpty() ? QJsonObject{} : values.first().toObject();
}

QJsonObject contactSource(const QJsonObject& person)
{
    QJsonObject result;
    for (const auto& item : person.value("metadata").toObject().value("sources").toArray()) {
        const auto source = item.toObject();
        if (source.value("type") != "CONTACT") continue;
        if (!result.isEmpty()) return {};
        result = source;
    }
    return result;
}

int phoneLabel(const QJsonObject& item)
{
    const auto type = item.value("type").toString();
    if (type == "home") return 1;
    if (type == "homeFax" || type == "workFax" || type == "otherFax" || type == "fax") return 2;
    if (type == "mobile" || type == "workMobile") return 7;
    if (type == "pager" || type == "workPager") return 6;
    if (type == "main") return 5;
    if (type == "work") return 0;
    return 3;
}

const char* phoneTypes[] = {"work", "home", "workFax", "other", "other", "main", "pager", "mobile"};
const struct { const char* google; const char* handheld; } addressParts[] = {
    {"streetAddress", "street"}, {"city", "city"}, {"region", "state"}, {"postalCode", "postalCode"},
    {"country", "country"}
};

bool sameFields(const PimRecord& before, const PimRecord& after, std::initializer_list<const char*> keys)
{
    for (const auto* key : keys)
        if (field(before, key) != field(after, key)) return false;
    return true;
}

void setText(QJsonObject& item, const char* key, const QString& value)
{
    if (value.isEmpty()) item.remove(key);
    else item[key] = value;
}

QJsonArray replacingFirst(const QJsonObject& current, const char* list, QJsonObject value)
{
    auto items = current.value(list).toArray();
    if (items.isEmpty()) {
        if (!value.isEmpty()) items.append(value);
    } else if (value.isEmpty()) {
        items.removeFirst();
    } else {
        items.replace(0, value);
    }
    for (qsizetype index = 0; index < items.size(); ++index) {
        auto untouched = items[index].toObject();
        untouched.remove("metadata");
        untouched.remove("formattedType");
        items.replace(index, untouched);
    }
    return items;
}

Error putPhonePatch(const QJsonObject& current, const PimRecord& previous, const PimRecord& desired, QJsonObject& patch)
{
    bool changed = false;
    for (int i = 1; i <= 7; ++i) {
        const auto suffix = std::to_string(i);
        changed |= field(previous, "phone" + suffix) != field(desired, "phone" + suffix) ||
            field(previous, "phoneLabel" + suffix) != field(desired, "phoneLabel" + suffix);
    }
    if (!changed) return {};

    // Slots count only the entries contactRecord() reads.
    const auto filled = [&](const char* list) {
        QJsonArray result;
        for (const auto& item : current.value(list).toArray())
            if (!item.toObject().value("value").toString().isEmpty()) result.append(item);
        return result;
    };
    const auto oldPhones = filled(phones);
    const auto oldEmails = filled(emails);
    if (oldPhones.size() + oldEmails.size() > 7)
        return {Status::unsupported, tr("This Google contact has extra phone or email entries. Edit them in Google.")};

    QJsonArray newPhones;
    QJsonArray newEmails;
    for (int i = 0; i < 7; ++i) {
        const auto slot = std::to_string(i + 1);
        const auto value = field(desired, "phone" + slot);
        if (value.isEmpty()) continue;
        const auto label = field(desired, "phoneLabel" + slot);
        bool numeric = false;
        const int parsed = label.toInt(&numeric);
        if ((!label.isEmpty() && !numeric) || parsed < 0 || parsed > 7)
            return {Status::unsupported, tr("This phone label cannot be stored in Google Contacts.")};
        const int selected = label.isEmpty() ? 3 : parsed;
        const auto prior = i < oldPhones.size() ? oldPhones.at(i).toObject() :
            i - oldPhones.size() < oldEmails.size() ? oldEmails.at(i - oldPhones.size()).toObject() : QJsonObject{};
        const bool wasEmail = i >= oldPhones.size() && !prior.isEmpty();
        const bool sameSlot = !prior.isEmpty() && (selected == 4) == wasEmail;
        const auto oldType = prior.value("type").toString();
        QJsonObject entry{{"value", value}};
        if (sameSlot && (wasEmail || phoneLabel(prior) == selected)) setText(entry, "type", oldType);
        else if (selected != 4) entry["type"] = QLatin1String(phoneTypes[selected]);
        if (sameSlot && wasEmail && !prior.value("displayName").toString().isEmpty())
            entry["displayName"] = prior.value("displayName");
        if (sameSlot && prior.value("metadata").toObject().value("sourcePrimary").toBool())
            entry["metadata"] = QJsonObject{{"sourcePrimary", true}};
        (selected == 4 ? newEmails : newPhones).append(entry);
    }
    const auto clean = [](QJsonArray list) {
        for (qsizetype i = 0; i < list.size(); ++i) {
            auto item = list[i].toObject();
            const bool primary = item.value("metadata").toObject().value("sourcePrimary").toBool();
            item.remove("metadata");
            if (primary) item["metadata"] = QJsonObject{{"sourcePrimary", true}};
            item.remove("formattedType");
            item.remove("canonicalForm");
            list.replace(i, item);
        }
        return list;
    };
    if (newPhones != clean(oldPhones)) patch[phones] = newPhones;
    if (newEmails != clean(oldEmails)) patch[emails] = newEmails;
    return {};
}

Error putAddressPatch(const QJsonObject& current, const PimRecord& previous, const PimRecord& desired, QJsonObject& patch)
{
    auto result = current.value(addresses).toArray();
    bool changed = false;
    for (int index = 0; index < 3; ++index) {
        const auto suffix = index == 0 ? std::string{} : std::to_string(index + 1);
        const auto prior = index < result.size() ? result[index].toObject() : QJsonObject{};
        auto address = prior;
        for (const auto& part : addressParts) {
            const auto key = part.handheld + suffix;
            const auto value = field(desired, key);
            if (field(previous, key) == value) continue;
            changed = true;
            setText(address, part.google, value);
        }
        if (address == prior) continue;
        // The API does not distinguish a generated formatted value from a value the user set.
        if (!prior.value("formattedValue").toString().isEmpty())
            return {Status::unsupported, tr("Edit this Google contact’s formatted address in Google.")};
        // An address type or country code alone isn't an address.
        const auto kept = [&](const char* key) { return !address.value(key).toString().isEmpty(); };
        if (!kept("poBox") && !kept("extendedAddress") &&
            std::none_of(std::begin(addressParts), std::end(addressParts), [&](const auto& part) { return kept(part.google); }))
            address = {};
        while (result.size() <= index) result.append(QJsonObject{});
        result.replace(index, address);
    }
    if (!changed) return {};
    QJsonArray cleaned;
    for (const auto& item : result) {
        auto address = item.toObject();
        const bool primary = address.value("metadata").toObject().value("sourcePrimary").toBool();
        address.remove("metadata");
        if (primary) address["metadata"] = QJsonObject{{"sourcePrimary", true}};
        address.remove("formattedType");
        if (!address.isEmpty()) cleaned.append(address);
    }
    patch[addresses] = cleaned;
    return {};
}

}  // namespace

RemoteRecord contactRecord(const QJsonObject& person)
{
    RemoteRecord item;
    item.record.kind = PimKind::contacts;
    item.id = person.value("resourceName").toString();
    item.revision = contactSource(person).value("etag").toString();
    item.supported = !item.revision.isEmpty() && !person.value("metadata").toObject().value("deleted").toBool();
    auto& record = item.record;

    const auto name = first(person, "names");
    put(record, "lastName", name.value("familyName").toString());
    put(record, "firstName", name.value("givenName").toString());
    if (!record.fields.count("lastName") && !record.fields.count("firstName"))
        put(record, "firstName", name.value("unstructuredName").toString());
    const auto organisation = first(person, "organizations");
    put(record, "company", organisation.value("name").toString());
    put(record, "title", organisation.value("title").toString());
    const auto biography = first(person, "biographies");
    if (biography.value("contentType") != "TEXT_HTML") put(record, "note", biography.value("value").toString());
    put(record, "webpage", first(person, "urls").value("value").toString());
    const auto birth = first(person, "birthdays").value("date").toObject();
    const QDate birthday(birth.value("year").toInt(), birth.value("month").toInt(), birth.value("day").toInt());
    if (birthday.isValid()) put(record, "birthday", birthday.toString(Qt::ISODate));
    int slot = 1;
    for (const auto* list : {phones, emails}) {
        for (const auto& value : person.value(list).toArray()) {
            if (slot > 7) break;
            const auto entry = value.toObject();
            const auto number = entry.value("value").toString();
            if (number.isEmpty()) continue;
            const auto suffix = std::to_string(slot++);
            put(record, "phone" + suffix, number);
            put(record, "phoneLabel" + suffix, QString::number(list == emails ? 4 : phoneLabel(entry)));
        }
    }
    const auto entries = person.value(addresses).toArray();
    for (qsizetype index = 0; index < qMin<qsizetype>(3, entries.size()); ++index) {
        const auto item = entries[index].toObject();
        const auto suffix = index == 0 ? std::string{} : std::to_string(index + 1);
        for (const auto& part : addressParts) put(record, part.handheld + suffix, item.value(part.google).toString());
    }
    return item;
}

bool markedContact(const QJsonObject& person, const QString& key)
{
    for (const auto& item : person.value("clientData").toArray()) {
        const auto marker = item.toObject();
        if (marker.value("key") == markerKey && marker.value("value") == key) return true;
    }
    return false;
}

Error contactChanges(const QJsonObject& current, const WriteRequest& request, QJsonObject& patch)
{
    patch = {};
    const auto& desired = request.record;
    const auto previous = contactRecord(current).record;
    if (!sameFields(previous, desired, {"firstName", "lastName"})) {
        auto item = first(current, "names");
        const auto present = [](const PimRecord& record) {
            return !field(record, "firstName").isEmpty() || !field(record, "lastName").isEmpty();
        };
        const auto partial = [&item](const char* key) { return !item.value(key).toString().isEmpty(); };
        // Without a first or last name, the whole name read from Google also has these parts in it.
        const bool named = partial("givenName") || partial("familyName");
        if ((!named || !present(desired)) && (partial("middleName") || partial("honorificPrefix") || partial("honorificSuffix")))
            return {Status::unsupported, tr("Edit the other parts of this Google contact’s name in Google.")};
        // Google makes the whole name again from the parts.
        for (const auto* name : {"displayName", "displayNameLastFirst", "unstructuredName"}) item.remove(name);
        setText(item, "givenName", field(desired, "firstName"));
        setText(item, "familyName", field(desired, "lastName"));
        patch["names"] = replacingFirst(current, "names", item);
    }
    if (!sameFields(previous, desired, {"company", "title"})) {
        auto item = first(current, "organizations");
        item.remove("formattedType");
        setText(item, "name", field(desired, "company"));
        setText(item, "title", field(desired, "title"));
        patch["organizations"] = replacingFirst(current, "organizations", item);
    }
    if (!sameFields(previous, desired, {"note"})) {
        auto item = first(current, "biographies");
        if (item.value("contentType") == "TEXT_HTML")
            return {Status::unsupported, tr("Edit this Google contact’s formatted note in Google.")};
        const auto note = field(desired, "note");
        if (!note.isEmpty()) item = {{"value", note}, {"contentType", "TEXT_PLAIN"}};
        else item = {};
        patch["biographies"] = replacingFirst(current, "biographies", item);
    }
    if (!sameFields(previous, desired, {"webpage"})) {
        auto item = first(current, "urls");
        item.remove("formattedType");
        const auto url = field(desired, "webpage");
        if (url.isEmpty()) item = {};
        else item["value"] = url;
        patch["urls"] = replacingFirst(current, "urls", item);
    }
    if (!sameFields(previous, desired, {"birthday"})) {
        const auto existing = first(current, "birthdays");
        if (!existing.isEmpty() && existing.value("date").toObject().value("year").toInt() == 0)
            return {Status::unsupported, tr("Edit this Google contact’s partial birthday in Google.")};
        const auto raw = field(desired, "birthday");
        const auto date = QDate::fromString(raw, Qt::ISODate);
        if (!raw.isEmpty() && !date.isValid()) return {Status::unsupported, tr("The contact’s birthday is invalid.")};
        const auto item = raw.isEmpty() ? QJsonObject{} :
            QJsonObject{{"date", QJsonObject{{"year", date.year()}, {"month", date.month()}, {"day", date.day()}}}};
        patch["birthdays"] = replacingFirst(current, "birthdays", item);
    }
    if (const auto error = putPhonePatch(current, previous, desired, patch); error.status != Status::ok) return error;
    if (const auto error = putAddressPatch(current, previous, desired, patch); error.status != Status::ok) return error;
    return {};
}

}  // namespace frondly::pim::google
