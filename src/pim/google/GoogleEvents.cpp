#include "GoogleRecords.h"
#include "../PimICalendar.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTimeZone>

#include <libical/ical.h>
#include <memory>

namespace frondly::pim::google {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;
using ICal = std::unique_ptr<icalcomponent, decltype(&icalcomponent_free)>;

QString tr(const char* value) { return QCoreApplication::translate("GooglePim", value); }

QString field(const PimRecord& record, const char* key)
{
    const auto index = record.fields.find(key);
    return index == record.fields.end() ? QString{} : QString::fromStdString(index->second);
}

bool sameFields(const PimRecord& before, const PimRecord& after, std::initializer_list<const char*> keys)
{
    for (const auto* key : keys)
        if (field(before, key) != field(after, key)) return false;
    return true;
}

bool unambiguous(const QDateTime& instant, const QTimeZone& zone)
{
    const auto local = instant.toTimeZone(zone);
    if (!local.isValid()) return false;
    const QDateTime wall(local.date(), local.time(), QTimeZone(QByteArrayLiteral("UTC")));
    const auto utc = instant.toUTC();
    for (const auto delta : {-172800, 172800}) {
        const auto offset = zone.offsetFromUtc(utc.addSecs(delta));
        if (offset == local.offsetFromUtc()) continue;
        const auto alternate = wall.addSecs(-offset).toTimeZone(zone);
        if (alternate.date() == local.date() && alternate.time() == local.time()) return false;
    }
    return true;
}

QByteArray timeProperty(const QByteArray& name, const QJsonObject& source)
{
    if (source.contains("date")) {
        const auto date = QDate::fromString(source.value("date").toString(), Qt::ISODate);
        if (!date.isValid()) return {};
        return name + ";VALUE=DATE:" + date.toString("yyyyMMdd").toLatin1();
    }
    static const QRegularExpression offset(QStringLiteral("(?:Z|[+-][0-9]{2}:[0-9]{2})$"));
    const auto raw = source.value("dateTime").toString();
    const auto id = source.value("timeZone").toString().toUtf8();
    const auto instant = QDateTime::fromString(raw, Qt::ISODate);
    if (!instant.isValid() || instant.time().msec()) return {};
    const bool explicitOffset = offset.match(raw).hasMatch();
    if (id.isEmpty()) {
        if (!explicitOffset || !unambiguous(instant, QTimeZone::systemTimeZone())) return {};
        return name + ':' + instant.toUTC().toString("yyyyMMdd'T'HHmmss'Z'").toLatin1();
    }
    const QTimeZone zone(id);
    if (!zone.isValid()) return {};
    const auto local = explicitOffset ? instant.toTimeZone(zone) :
        QDateTime(instant.date(), instant.time(), zone);
    if (!local.isValid() || (!explicitOffset && local.time() != instant.time()) ||
        (explicitOffset && !raw.endsWith('Z') && local.offsetFromUtc() != instant.offsetFromUtc()) ||
        !unambiguous(local, zone) || !unambiguous(local, QTimeZone::systemTimeZone())) return {};
    return name + ";TZID=" + id + ':' + local.toString("yyyyMMdd'T'HHmmss").toLatin1();
}

QByteArray escaped(QString value)
{
    value.replace('\\', "\\\\").replace(';', "\\;").replace(',', "\\,")
        .replace("\r\n", "\\n").replace('\r', "\\n").replace('\n', "\\n");
    return value.toUtf8();
}

QByteArray calendarText(const QJsonObject& event)
{
    const auto start = timeProperty("DTSTART", event.value("start").toObject());
    const auto end = timeProperty("DTEND", event.value("end").toObject());
    const auto id = event.value("id").toString();
    const auto description = event.value("description").toString();
    static const QRegularExpression html(QStringLiteral("<(?:/?[A-Za-z][^>]*|!--[^>]*)>"));
    if (id.isEmpty() || start.isEmpty() || end.isEmpty() || description.contains(html) ||
        event.value("status") == "cancelled" || !event.value("recurringEventId").toString().isEmpty() ||
        !event.value("attendees").toArray().isEmpty() || event.value("attendeesOmitted").toBool() ||
        !event.value("attachments").toArray().isEmpty() ||
        (!event.value("eventType").toString().isEmpty() && event.value("eventType") != "default"))
        return {};

    QByteArray result = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:" + escaped(id) + "\r\n" + start + "\r\n" + end + "\r\n";
    for (const auto& [key, property] : {std::pair{"summary", "SUMMARY"}, {"description", "DESCRIPTION"},
                                       {"location", "LOCATION"}}) {
        const auto value = event.value(key).toString();
        if (!value.isEmpty()) result += QByteArray(property) + ':' + escaped(value) + "\r\n";
    }
    if (event.value("visibility") == "private" || event.value("visibility") == "confidential") result += "CLASS:PRIVATE\r\n";
    static const QRegularExpression recurring(QStringLiteral("^(RRULE:|EXDATE[;:])[A-Za-z0-9_+;=,:./-]+$"));
    for (const auto& item : event.value("recurrence").toArray()) {
        const auto rule = item.toString();
        if (rule.contains('\r') || rule.contains('\n') || !recurring.match(rule).hasMatch()) return {};
        result += rule.toLatin1() + "\r\n";
    }
    const auto reminders = event.value("reminders").toObject().value("overrides").toArray();
    if (!reminders.isEmpty()) {
        const auto reminder = reminders.first().toObject();
        const int minutes = reminder.value("minutes").toInt(-1);
        if (reminders.size() != 1 || reminder.value("method") != "popup" || minutes < 0 || minutes > 40320) return {};
        result += "BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:Reminder\r\nTRIGGER:-PT" +
            QByteArray::number(minutes) + "M\r\nEND:VALARM\r\n";
    }
    result += "END:VEVENT\r\nEND:VCALENDAR\r\n";
    return result;
}

QJsonObject dateObject(icalproperty* property, bool start, const QString& calendarZone)
{
    if (!property) return {};
    const auto value = start ? icalproperty_get_dtstart(property) : icalproperty_get_dtend(property);
    const QDate date(value.year, value.month, value.day);
    if (!date.isValid()) return {};
    if (value.is_date) return {{"date", date.toString(Qt::ISODate)}};
    const QTime time(value.hour, value.minute, value.second);
    const auto* parameter = icalproperty_get_first_parameter(property, ICAL_TZID_PARAMETER);
    const auto id = icaltime_is_utc(value) ? QByteArray("UTC") :
        parameter ? QByteArray(icalparameter_get_tzid(parameter)) : QByteArray{};
    const auto sourceZone = id.isEmpty() ? QTimeZone::systemTimeZone() : QTimeZone(id);
    const auto targetZone = id.isEmpty() && !calendarZone.isEmpty() ? QTimeZone(calendarZone.toUtf8()) : sourceZone;
    const QDateTime dateTime(date, time, sourceZone);
    if (!targetZone.isValid() || !dateTime.isValid() || dateTime.date() != date || dateTime.time() != time ||
        !unambiguous(dateTime, sourceZone) || !unambiguous(dateTime, targetZone)) return {};
    return {{"dateTime", dateTime.toTimeZone(targetZone).toString(Qt::ISODate)},
            {"timeZone", QString::fromUtf8(targetZone.id())}};
}

QString recurrenceLine(icalproperty* property)
{
    auto* result = icalproperty_as_ical_string_r(property);
    QString text = QString::fromUtf8(result);
    if (result) icalmemory_free_buffer(result);
    return text.replace("\r\n ", "").replace("\r\n\t", "").trimmed();
}

QJsonArray recurrenceLines(const QByteArray& calendar)
{
    QJsonArray result;
    const ICal tree(icalcomponent_new_from_string(calendar.constData()), icalcomponent_free);
    auto* event = tree ? icalcomponent_get_first_component(tree.get(), ICAL_VEVENT_COMPONENT) : nullptr;
    if (!event) return result;
    for (const auto kind : {ICAL_RRULE_PROPERTY, ICAL_EXDATE_PROPERTY}) {
        for (auto* prop = icalcomponent_get_first_property(event, kind); prop;
             prop = icalcomponent_get_next_property(event, kind))
            result.append(recurrenceLine(prop));
    }
    return result;
}

}  // namespace

RemoteRecord eventRecord(const QJsonObject& event)
{
    RemoteRecord item;
    item.record.kind = PimKind::calendar;
    item.id = event.value("id").toString();
    item.revision = event.value("etag").toString();
    const auto raw = calendarText(event);
    QString error;
    item.supported = !item.revision.isEmpty() && !raw.isEmpty() &&
        decodeICalendar(raw, PimKind::calendar, item.record, error);
    if (raw.isEmpty()) {
        // These events have no projection, and the summary still names them in the preview.
        const auto summary = event.value("summary").toString();
        if (!summary.isEmpty()) item.record.fields["summary"] = summary.toStdString();
        error = !event.value("attendees").toArray().isEmpty() || event.value("attendeesOmitted").toBool()
            ? tr("The event has guests. Edit it in Google Calendar.")
            : !event.value("attachments").toArray().isEmpty()
            ? tr("The event has attachments. Edit it in Google Calendar.")
            : tr("The event has details the handheld can't store.");
    }
    if (!item.supported) item.problem = error;
    return item;
}

Error eventChanges(const QJsonObject& current, const WriteRequest& request, const QString& calendarZone,
                   QJsonObject& patch)
{
    const auto& record = request.record;
    const bool create = current.isEmpty();
    const auto prior = eventRecord(current);
    const auto& before = prior.record;
    patch = {};
    if (!create && (!prior.supported || current.value("locked").toBool() ||
                    current.value("organizer").toObject().value("self") == false))
        return {Status::unsupported, tr("This Google event cannot be changed from the handheld.")};

    const auto oldCalendar = create ? QByteArray{} : calendarText(current);
    const auto uid = create ? QStringLiteral("new-event") : prior.id;
    QString error;
    const auto newCalendar = encodeICalendar(record, uid, oldCalendar, error);
    if (newCalendar.isEmpty())
        return {Status::unsupported, error};
    ICal tree(icalcomponent_new_from_string(newCalendar.constData()), icalcomponent_free);
    auto* event = tree ? icalcomponent_get_first_component(tree.get(), ICAL_VEVENT_COMPONENT) : nullptr;
    if (!event)
        return {Status::unsupported, tr("The event could not be stored in Google Calendar.")};
    for (const auto& [key, attr] : {std::pair{"summary", "summary"}, {"note", "description"}, {"location", "location"}}) {
        if (!sameFields(before, record, {key})) patch[attr] = field(record, key);
    }
    if (create || before.secret != record.secret) patch["visibility"] = record.secret ? "private" : "default";

    const bool timing = create || !sameFields(before, record, {"date", "startTime", "endTime", "endDate"});
    if (timing) {
        const auto zone = icalcomponent_get_first_property(event, ICAL_RRULE_PROPERTY) ? QString{} : calendarZone;
        const auto start = dateObject(icalcomponent_get_first_property(event, ICAL_DTSTART_PROPERTY), true, zone);
        const auto end = dateObject(icalcomponent_get_first_property(event, ICAL_DTEND_PROPERTY), false, zone);
        if (start.isEmpty() || end.isEmpty())
            return {Status::unsupported, tr("The event time cannot be represented on Google Calendar.")};
        patch["start"] = start;
        patch["end"] = end;
    }

    const auto rules = recurrenceLines(newCalendar);
    if (rules != recurrenceLines(oldCalendar) || (timing && !current.value("recurrence").toArray().isEmpty()))
        patch["recurrence"] = rules;

    if (create || !sameFields(before, record, {"alarmUnit", "alarmAdvance"})) {
        QJsonArray reminders;
        if (auto* alarm = icalcomponent_get_first_component(event, ICAL_VALARM_COMPONENT)) {
            const auto* trigger = icalcomponent_get_first_property(alarm, ICAL_TRIGGER_PROPERTY);
            if (!trigger) return {Status::unsupported, tr("The event reminder is invalid.")};
            const int minutes = -icaldurationtype_as_int(icalproperty_get_trigger(trigger).duration) / 60;
            if (minutes < 0 || minutes > 40320)
                return {Status::unsupported, tr("The event reminder exceeds Google Calendar’s limit.")};
            reminders.append(QJsonObject{{"method", "popup"}, {"minutes", minutes}});
        }
        patch["reminders"] = QJsonObject{{"useDefault", false}, {"overrides", reminders}};
    }
    return {};
}

}  // namespace frondly::pim::google
