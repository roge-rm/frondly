#include "PimICalendar.h"

#include <libical/ical.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTimeZone>

#include <functional>
#include <memory>

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;
using Component = std::unique_ptr<icalcomponent, decltype(&icalcomponent_free)>;
using Property = std::unique_ptr<icalproperty, decltype(&icalproperty_free)>;

constexpr int lastYear = 2031;

const QStringList weekdays{"SU", "MO", "TU", "WE", "TH", "FR", "SA"};

QString message(const char* text) {
    return QCoreApplication::translate("PimICalendar", text);
}

bool fail(QString& error, const char* text) {
    error = message(text);
    return false;
}

icalcomponent_kind componentKind(PimKind kind) {
    switch (kind) {
    case PimKind::calendar: return ICAL_VEVENT_COMPONENT;
    case PimKind::tasks: return ICAL_VTODO_COMPONENT;
    case PimKind::memos: return ICAL_VJOURNAL_COMPONENT;
    case PimKind::contacts: return ICAL_NO_COMPONENT;
    }
    return ICAL_NO_COMPONENT;
}

icalcomponent* singleItem(icalcomponent* root, PimKind kind) {
    if (!root || kind == PimKind::contacts || icalcomponent_count_errors(root))
        return nullptr;
    const auto type = componentKind(kind);
    if (icalcomponent_isa(root) == type) return root;
    if (icalcomponent_isa(root) != ICAL_VCALENDAR_COMPONENT) return nullptr;
    auto* item = icalcomponent_get_first_component(root, type);
    if (item && !icalcomponent_get_next_component(root, type)) return item;
    return nullptr;
}

QString field(const PimRecord& record, const char* key) {
    const auto found = record.fields.find(key);
    return found == record.fields.end() ? QString{} : QString::fromStdString(found->second);
}

void set(PimRecord& record, const char* key, const QString& value) {
    if (!value.isEmpty()) record.fields.insert_or_assign(key, value.toStdString());
}

void set(PimRecord& record, const char* key, int value) {
    record.fields.insert_or_assign(key, std::to_string(value));
}

icalproperty* property(icalcomponent* item, icalproperty_kind kind) {
    return icalcomponent_get_first_property(item, kind);
}

QString value(icalcomponent* item, icalproperty_kind kind) {
    const auto* prop = property(item, kind);
    return prop ? QString::fromUtf8(icalproperty_get_value_as_string(prop)) : QString{};
}

struct DateTime {
    QDate date;
    QTime time;
    QString zone;
    QString tzid;  // The zone as the item names it.
    QDateTime local;
    bool allDay{};
};

// Evolution puts the source of its zone definitions in front of the name.
QString zoneName(const QString& tzid) {
    static const QRegularExpression known(QStringLiteral(
        "^/(?:freeassociation\\.sourceforge\\.net/(?:Tzfile/)?|softwarestudio\\.org/(?:Olson_[0-9]+_[0-9]+|Tzfile)/"
        "|citadel\\.org/[0-9]+_[0-9]+/)([A-Za-z].*)$"));
    const auto match = known.match(tzid);
    return match.hasMatch() ? match.captured(1) : tzid;
}

DateTime parseDateTime(QString text, const QString& tzid = {}) {
    DateTime result;
    result.allDay = text.size() == 8;
    result.date = QDate::fromString(text.left(8), "yyyyMMdd");
    if (!result.date.isValid() || result.allDay) return result;
    if (text.endsWith('Z')) {
        if (!tzid.isEmpty()) return {};
        result.zone = result.tzid = QStringLiteral("UTC");
        text.chop(1);
    } else {
        result.zone = zoneName(tzid);
        result.tzid = tzid;
    }
    if (text.size() != 15 || text[8] != 'T') return {};
    result.time = QTime::fromString(text.sliced(9), "HHmmss");
    if (!result.time.isValid()) return {};
    if (result.zone.isEmpty()) {
        // A floating calendar time has no UTC offset.
        result.local = QDateTime(result.date, result.time, QTimeZone::utc());
    } else {
        const QTimeZone zone(result.zone.toUtf8());
        const QDateTime source(result.date, result.time, zone);
        if (!zone.isValid() || !source.isValid() || source.time() != result.time) return {};
        result.local = source.toTimeZone(QTimeZone::systemTimeZone());
        result.date = result.local.date();
        result.time = result.local.time();
    }
    return result;
}

// A time with seconds can't be stored unless only its date is used.
DateTime dateTime(icalproperty* prop, bool allowSeconds = false) {
    if (!prop) return {};
    const auto* param = icalproperty_get_first_parameter(prop, ICAL_TZID_PARAMETER);
    const auto result = parseDateTime(QString::fromUtf8(icalproperty_get_value_as_string(prop)),
                                      param ? QString::fromUtf8(icalparameter_get_tzid(param)) : QString{});
    return !allowSeconds && result.time.isValid() && result.time.second() ? DateTime{} : result;
}

bool isRuleEnd(const QString& part) {
    return part.startsWith("COUNT=") || part.startsWith("UNTIL=");
}

// The last date of a rule for which fits() is true, or the first one after the handheld's last year.
// The end in the rule itself isn't used.
QDate lastOccurrence(const QString& rule, const QDate& first, const std::function<bool(const QDate&, int)>& fits) {
    auto parts = rule.split(';');
    parts.removeIf(isRuleEnd);
    const Property endless(icalproperty_new_from_string("RRULE:" + parts.join(';').toUtf8()), icalproperty_free);
    if (!endless || icalproperty_isa(endless.get()) != ICAL_RRULE_PROPERTY) return {};
    icaltimetype start{};
    start.is_date = 1;
    start.year = first.year();
    start.month = first.month();
    start.day = first.day();
    std::unique_ptr<icalrecur_iterator, decltype(&icalrecur_iterator_free)> iterator(
        icalrecur_iterator_new(icalproperty_get_rrule(endless.get()), start), icalrecur_iterator_free);
    if (!iterator) return {};
    QDate last;
    for (int number = 1;; ++number) {
        const auto next = icalrecur_iterator_next(iterator.get());
        const QDate date(next.year, next.month, next.day);
        if (icaltime_is_null_time(next) || !date.isValid()) return {};
        if (!fits(date, number)) return last;
        if (date.year() > lastYear) return date;
        last = date;
    }
}

// The last occurrence of a rule with this end, like COUNT=5 or UNTIL=20260331T035959Z. Empty if it can't be told.
// The start has to be floating or in the system's zone.
QDate lastOccurrence(const QString& rule, const DateTime& start, const QString& end) {
    const auto text = end.section('=', 1);
    if (end.startsWith("COUNT=")) {
        const int total = text.toInt();
        return lastOccurrence(rule, start.date, [total](const QDate&, int number) { return number <= total; });
    }
    const auto until = parseDateTime(text);
    if (!until.date.isValid() || (start.allDay && !until.allDay)) return {};
    return lastOccurrence(rule, start.date, [&](const QDate& date, int) {
        if (until.allDay) return date <= until.date;
        if (until.zone.isEmpty()) return date < until.date || (date == until.date && start.time <= until.time);
        return QDateTime(date, start.time, QTimeZone::systemTimeZone()) <= until.local;
    });
}

bool readEventTimes(icalcomponent* item, PimRecord& record, DateTime& start, QString& error) {
    start = dateTime(property(item, ICAL_DTSTART_PROPERTY));
    if (!start.date.isValid()) return fail(error, "The event has an unsupported start time or time zone.");
    const auto* duration = property(item, ICAL_DURATION_PROPERTY);
    auto* endProp = property(item, ICAL_DTEND_PROPERTY);
    DateTime end = endProp ? dateTime(endProp) : start;
    if (!endProp) {
        const int seconds = duration ? icaldurationtype_as_int(icalproperty_get_duration(duration))
                                     : start.allDay ? 86400 : 0;
        if (seconds < 0 || seconds > 86400 || seconds % (start.allDay ? 86400 : 60))
            return fail(error, "The event's duration cannot be represented on the handheld.");
        if (start.allDay) {
            end.date = start.date.addDays(seconds / 86400);
        } else {
            end.local = start.local.addSecs(seconds);
            end.date = end.local.date();
            end.time = end.local.time();
        }
    }
    if (end.allDay != start.allDay || end.date < start.date || (start.allDay && end.date != start.date.addDays(1))
        || (!start.allDay && end.date == start.date && end.time < start.time)
        || (endProp && !start.allDay && start.zone.isEmpty() != end.zone.isEmpty()))
        return fail(error, "The event spans a time range the handheld cannot store.");
    set(record, "date", start.date.toString(Qt::ISODate));
    if (!start.allDay) {
        set(record, "startTime", start.time.toString("HH:mm"));
        if (end.date != start.date) set(record, "endDate", end.date.toString(Qt::ISODate));
        set(record, "endTime", end.time.toString("HH:mm"));
    }
    return true;
}

bool readRepeat(icalcomponent* item, const DateTime& start, PimRecord& record, QString& error) {
    if (property(item, ICAL_RECURRENCEID_PROPERTY) || property(item, ICAL_RDATE_PROPERTY)
        || property(item, ICAL_EXRULE_PROPERTY))
        return fail(error, "The calendar item has recurrence changes the handheld cannot store.");
    auto* rule = property(item, ICAL_RRULE_PROPERTY);
    if (!rule) {
        if (property(item, ICAL_EXDATE_PROPERTY))
            return fail(error, "The item has exclusions without a recurrence rule.");
        return true;
    }
    if (record.kind != PimKind::calendar || icalcomponent_get_next_property(item, ICAL_RRULE_PROPERTY)
        || (!start.zone.isEmpty() && start.zone.toUtf8() != QTimeZone::systemTimeZoneId()))
        return fail(error, "This recurrence or its time zone cannot be represented on the handheld.");

    const QString raw = QString::fromUtf8(icalproperty_get_value_as_string(rule));
    QMap<QString, QString> parts;
    for (const auto& part : raw.split(';')) {
        const auto equal = part.indexOf('=');
        if (equal <= 0 || equal + 1 == part.size() || parts.contains(part.left(equal)))
            return fail(error, "The calendar item has an invalid recurrence rule.");
        parts.insert(part.left(equal), part.mid(equal + 1));
    }

    const QString frequency = parts.take("FREQ");
    const QString intervalText = parts.take("INTERVAL");
    bool validInterval = true;
    const int interval = intervalText.isEmpty() ? 1 : intervalText.toInt(&validInterval);
    if (!validInterval || interval < 1 || interval > 255)
        return fail(error, "The recurrence interval is too long for the handheld.");

    const QString weekStartText = parts.take("WKST");
    const int weekStart = weekStartText.isEmpty() ? 1 : weekdays.indexOf(weekStartText);
    if (weekStart < 0) return fail(error, "The calendar item has an invalid week start.");

    const QString byDay = parts.take("BYDAY");
    const QString byMonth = parts.take("BYMONTH");
    const QString byMonthDay = parts.take("BYMONTHDAY");
    const QString until = parts.take("UNTIL");
    const QString count = parts.take("COUNT");
    const int startDay = start.date.dayOfWeek() % 7;
    const auto simpleDate = byDay.isEmpty()
                            && (byMonthDay.isEmpty() || byMonthDay == QString::number(start.date.day()));
    int type = 0;
    int on = 0;
    if (frequency == "DAILY" && byDay.isEmpty() && byMonth.isEmpty() && byMonthDay.isEmpty()) {
        type = 1;
    } else if (frequency == "WEEKLY" && byMonth.isEmpty() && byMonthDay.isEmpty()) {
        type = 2;
        if (byDay.isEmpty()) {
            on = 1 << startDay;
        } else {
            for (const auto& day : byDay.split(',')) {
                const int index = weekdays.indexOf(day);
                if (index < 0) return fail(error, "The weekly recurrence has an invalid day.");
                on |= 1 << index;
            }
        }
        if (!(on & (1 << startDay)))
            return fail(error, "The event's start date does not match its recurrence rule.");
    } else if (frequency == "MONTHLY" && byMonth.isEmpty()) {
        if (simpleDate) {
            type = 4;
        } else if (byMonthDay.isEmpty() && byDay.endsWith(weekdays[startDay])) {
            bool validWeek = false;
            const int week = byDay.chopped(2).toInt(&validWeek);
            if (validWeek && ((week >= 1 && week <= 4 && (start.date.day() - 1) / 7 == week - 1)
                              || (week == -1 && start.date.addDays(7).month() != start.date.month()))) {
                type = 3;
                on = (week == -1 ? 4 : week - 1) * 7 + startDay;
            }
        }
    } else if (frequency == "YEARLY" && simpleDate
               && (byMonth.isEmpty() || byMonth == QString::number(start.date.month()))) {
        type = 5;
    }
    if (!type || !parts.isEmpty() || (!until.isEmpty() && !count.isEmpty()))
        return fail(error, "The event uses a recurrence rule the handheld cannot store.");

    QDate last;
    if (!until.isEmpty()) {
        last = lastOccurrence(raw, start, "UNTIL=" + until);
        if (!last.isValid()) return fail(error, "The recurrence end cannot be represented on the handheld.");
    } else if (!count.isEmpty()) {
        bool validCount = false;
        const int total = count.toInt(&validCount);
        if (!validCount || total < 1 || total > 999)
            return fail(error, "The recurrence has too many occurrences for the handheld.");
        last = lastOccurrence(raw, start, "COUNT=" + count);
        if (!last.isValid()) return fail(error, "The recurrence could not be expanded.");
        set(record, "repeatOccurrences", total);
    }
    if (last.isValid() && (last < start.date || last.year() > lastYear))
        return fail(error, "The recurrence ends outside the handheld date range.");

    QStringList dates;
    for (auto* exdate = property(item, ICAL_EXDATE_PROPERTY); exdate;
         exdate = icalcomponent_get_next_property(item, ICAL_EXDATE_PROPERTY)) {
        const DateTime exception = dateTime(exdate);
        if (!exception.date.isValid() || exception.allDay != start.allDay
            || (!start.allDay && exception.time != start.time))
            return fail(error, "A recurrence exclusion cannot be represented on the handheld.");
        dates.append(exception.date.toString(Qt::ISODate));
    }
    dates.removeDuplicates();
    dates.sort();
    set(record, "repeatType", type);
    set(record, "repeatInterval", interval);
    set(record, "repeatOn", on);
    set(record, "repeatWeekStart", weekStart);
    set(record, "repeatUntil", last.toString(Qt::ISODate));
    set(record, "exceptions", dates.join(','));
    return true;
}

bool readAlarm(icalcomponent* item, PimRecord& record, QString& error) {
    auto* alarm = icalcomponent_get_first_component(item, ICAL_VALARM_COMPONENT);
    if (!alarm) return true;
    if (record.kind != PimKind::calendar || icalcomponent_get_next_component(item, ICAL_VALARM_COMPONENT)
        || value(alarm, ICAL_ACTION_PROPERTY) != "DISPLAY" || property(alarm, ICAL_REPEAT_PROPERTY)
        || property(alarm, ICAL_DURATION_PROPERTY))
        return fail(error, "The calendar item has an alarm the handheld cannot store.");
    auto* trigger = property(alarm, ICAL_TRIGGER_PROPERTY);
    if (!trigger) return fail(error, "The calendar item has an invalid alarm.");
    auto* related = icalproperty_get_first_parameter(trigger, ICAL_RELATED_PARAMETER);
    const auto when = icalproperty_get_trigger(trigger);
    const int seconds = icaldurationtype_as_int(when.duration);
    if ((related && icalparameter_get_related(related) != ICAL_RELATED_START)
        || !icaltime_is_null_time(when.time) || seconds > 0 || seconds % 60)
        return fail(error, "The calendar item has an alarm the handheld cannot store.");
    const auto amount = -qint64(seconds);
    const int unit = amount <= 255 * 60 ? 0 : amount % 3600 == 0 && amount <= 255 * 3600 ? 1 : 2;
    const int units = unit == 0 ? 60 : unit == 1 ? 3600 : 86400;
    if (amount % units || amount > 255 * units)
        return fail(error, "The alarm offset cannot be represented on the handheld.");
    set(record, "alarmAdvance", int(amount / units));
    set(record, "alarmUnit", unit);
    return true;
}

bool decodeItem(icalcomponent* item, PimKind kind, PimRecord& record, QString& error) {
    record = {};
    record.kind = kind;
    const auto* category = property(item, ICAL_CATEGORIES_PROPERTY);
    if (category) record.category = QString::fromUtf8(icalproperty_get_categories(category)).toStdString();
    const QString classifier = value(item, ICAL_CLASS_PROPERTY);
    record.secret = classifier == "PRIVATE" || classifier == "CONFIDENTIAL";

    const QString summary = QString::fromUtf8(icalcomponent_get_summary(item));
    const QString description = QString::fromUtf8(icalcomponent_get_description(item));
    DateTime start;
    if (kind == PimKind::memos) {
        set(record, "text", description.isEmpty() ? summary : description);
    } else {
        set(record, "summary", summary);
        set(record, "note", description);
    }
    if (kind == PimKind::calendar) {
        if (!readEventTimes(item, record, start, error)) return false;
        set(record, "location", QString::fromUtf8(icalcomponent_get_location(item)));
    } else if (kind == PimKind::tasks) {
        auto* due = property(item, ICAL_DUE_PROPERTY);
        if (due) {
            const DateTime deadline = dateTime(due);
            if (!deadline.date.isValid() || (!deadline.allDay && !deadline.time.isValid()))
                return fail(error, "The task has a deadline time the handheld cannot store.");
            if (!deadline.allDay) set(record, "dueTime", deadline.time.toString("HH:mm"));
            set(record, "dueDate", deadline.date.toString(Qt::ISODate));
        }
        auto* priority = property(item, ICAL_PRIORITY_PROPERTY);
        if (priority && icalproperty_get_priority(priority))
            set(record, "priority", icalproperty_get_priority(priority));
        set(record, "complete", value(item, ICAL_STATUS_PROPERTY) == "COMPLETED" ? 1 : 0);
        if (auto* completed = property(item, ICAL_COMPLETED_PROPERTY)) {
            const auto done = dateTime(completed, true);
            if (!done.date.isValid()) return fail(error, "The task has an unsupported completion date.");
            set(record, "completionDate", done.date.toString(Qt::ISODate));
        }
    }
    // A server can email the guests when a handheld edit or delete reaches it.
    if (property(item, ICAL_ATTENDEE_PROPERTY))
        return fail(error, "The calendar item has guests. Edit it on the desktop.");
    return readRepeat(item, start, record, error) && readAlarm(item, record, error);
}

}  // namespace

namespace {

void removeProperty(icalcomponent* item, icalproperty_kind kind) {
    while (auto* old = property(item, kind)) {
        icalcomponent_remove_property(item, old);
        icalproperty_free(old);
    }
}

void setText(icalcomponent* item, icalproperty_kind kind, const QString& text) {
    auto* old = property(item, kind);
    if (text.isEmpty()) {
        if (old) {
            icalcomponent_remove_property(item, old);
            icalproperty_free(old);
        }
        return;
    }
    if (!old) {
        old = icalproperty_new(kind);
        icalcomponent_add_property(item, old);
    }
    icalproperty_set_value(old, icalvalue_new_text(text.toUtf8().constData()));
}

bool replaceProperty(icalcomponent* item, const QByteArray& line, icalproperty_kind kind) {
    auto* prop = icalproperty_new_from_string(line.constData());
    if (!prop || icalproperty_isa(prop) != kind) {
        if (prop) icalproperty_free(prop);
        return false;
    }
    removeProperty(item, kind);
    icalcomponent_add_property(item, prop);
    return true;
}

QByteArray dateValue(const QDate& date) {
    return date.toString("yyyyMMdd").toLatin1();
}

QByteArray timeLine(const QByteArray& name, const QDate& date, const QTime& time, const QString& tzid) {
    if (!date.isValid()) return {};
    if (!time.isValid()) return name + ";VALUE=DATE:" + dateValue(date);
    const QByteArray local = dateValue(date) + 'T' + time.toString("HHmmss").toLatin1();
    if (tzid.isEmpty()) return name + ':' + local;
    QDateTime original(date, time, QTimeZone::systemTimeZone());
    const QTimeZone zone(zoneName(tzid).toUtf8());
    if (!zone.isValid() || !original.isValid() || original.time() != time) return {};
    original = original.toTimeZone(zone);
    const auto formatted = original.toString("yyyyMMdd'T'HHmmss").toLatin1();
    if (tzid == "UTC") return name + ':' + formatted + 'Z';
    // The name was found by Qt, with or without one of the known prefixes.
    return name + ";TZID=" + tzid.toUtf8() + ':' + formatted;
}

bool different(const PimRecord& before, const PimRecord& after, std::initializer_list<const char*> fields) {
    for (const auto* key : fields)
        if (field(before, key) != field(after, key)) return true;
    return false;
}

bool writeEventTimes(icalcomponent* item, const PimRecord& desired, QString& error) {
    const QDate date = QDate::fromString(field(desired, "date"), Qt::ISODate);
    const auto endDate = field(desired, "endDate").isEmpty() ? date : QDate::fromString(field(desired, "endDate"), Qt::ISODate);
    const QString rawStart = field(desired, "startTime");
    const QString rawEnd = field(desired, "endTime");
    const QTime start = QTime::fromString(rawStart, "HH:mm");
    const QTime end = rawEnd.isEmpty() ? start : QTime::fromString(rawEnd, "HH:mm");
    if (!date.isValid() || (!rawStart.isEmpty() && !start.isValid())
        || (!rawEnd.isEmpty() && !end.isValid()) || !endDate.isValid() || endDate < date || (start.isValid() && endDate == date && end < start))
        return fail(error, "Enter a valid calendar date and time.");
    const QString startZone = dateTime(property(item, ICAL_DTSTART_PROPERTY)).tzid;
    auto* previousEnd = property(item, ICAL_DTEND_PROPERTY);
    const QString endZone = previousEnd ? dateTime(previousEnd).tzid : startZone;
    const QByteArray startLine = timeLine("DTSTART", date, start, startZone);
    const QByteArray endLine = timeLine("DTEND", start.isValid() ? endDate : date.addDays(1), end, endZone);
    if (startLine.isEmpty() || endLine.isEmpty() || !replaceProperty(item, startLine, ICAL_DTSTART_PROPERTY)
        || !replaceProperty(item, endLine, ICAL_DTEND_PROPERTY))
        return fail(error, "The updated event time cannot be written in its desktop time zone.");
    removeProperty(item, ICAL_DURATION_PROPERTY);
    return true;
}

bool writeExceptions(icalcomponent* item, const PimRecord& desired, QString& error) {
    removeProperty(item, ICAL_EXDATE_PROPERTY);
    const QString exclusions = field(desired, "exceptions");
    if (exclusions.isEmpty()) return true;
    if (!property(item, ICAL_RRULE_PROPERTY)) return fail(error, "A recurrence is needed before adding exclusions.");
    const DateTime start = dateTime(property(item, ICAL_DTSTART_PROPERTY));
    QSet<QDate> seen;
    for (const auto& value : exclusions.split(',')) {
        const QDate date = QDate::fromString(value, Qt::ISODate);
        const QByteArray line = timeLine("EXDATE", date, start.time, start.tzid);
        if (line.isEmpty()) return fail(error, "A recurrence exclusion date is invalid.");
        if (seen.contains(date)) continue;
        auto* exclusion = icalproperty_new_from_string(line.constData());
        if (!exclusion || icalproperty_isa(exclusion) != ICAL_EXDATE_PROPERTY) {
            if (exclusion) icalproperty_free(exclusion);
            return fail(error, "A recurrence exclusion could not be written.");
        }
        icalcomponent_add_property(item, exclusion);
        seen.insert(date);
    }
    return true;
}

// True if the item's rule already gives the occurrences that the handheld shows. The handheld's end date
// doesn't have to be an occurrence, and Palm leaves an old count beside a new end date.
bool sameRepeat(icalcomponent* item, const PimRecord& before, const PimRecord& desired) {
    if (different(before, desired, {"repeatType", "repeatInterval", "repeatOn"})) return false;
    // The first weekday only matters when a weekly event skips weeks.
    if (field(before, "repeatType") == "2" && field(before, "repeatInterval") != "1" &&
        different(before, desired, {"repeatWeekStart"})) return false;
    if (!different(before, desired, {"repeatUntil"})) return true;
    const QDate until = QDate::fromString(field(desired, "repeatUntil"), Qt::ISODate);
    if (!until.isValid() || field(before, "repeatUntil").isEmpty()) return false;
    const auto last = lastOccurrence(value(item, ICAL_RRULE_PROPERTY), dateTime(property(item, ICAL_DTSTART_PROPERTY)).date,
                                     [&](const QDate& date, int) { return date <= until; });
    return last.isValid() && last.toString(Qt::ISODate) == field(before, "repeatUntil");
}

bool writeRepeat(icalcomponent* item, const PimRecord& before, const PimRecord& desired, QString& error) {
    QString oldEnd;
    for (const auto& part : value(item, ICAL_RRULE_PROPERTY).split(';'))
        if (isRuleEnd(part)) oldEnd = part;
    // An end date can't stay beside a start with a time.
    if (oldEnd.startsWith("UNTIL=") && field(before, "startTime").isEmpty() != field(desired, "startTime").isEmpty()) oldEnd.clear();
    removeProperty(item, ICAL_RRULE_PROPERTY);
    const int type = field(desired, "repeatType").toInt();
    const int on = field(desired, "repeatOn").toInt();
    const int interval = field(desired, "repeatInterval").isEmpty() ? 1 : field(desired, "repeatInterval").toInt();
    if (!type) return writeExceptions(item, desired, error);
    if (type < 1 || type > 5 || interval < 1 || interval > 255)
        return fail(error, "The recurrence settings are outside the supported range.");

    const DateTime start = dateTime(property(item, ICAL_DTSTART_PROPERTY));
    const QByteArray frequency = type == 1 ? "DAILY" : type == 2 ? "WEEKLY" : type == 5 ? "YEARLY" : "MONTHLY";
    QByteArray rule = "RRULE:FREQ=" + frequency + ";INTERVAL=" + QByteArray::number(interval);
    const QString rawWeekStart = field(desired, "repeatWeekStart");
    const int weekStart = rawWeekStart.isEmpty() ? 1 : rawWeekStart.toInt();
    if (weekStart < 0 || weekStart >= weekdays.size())
        return fail(error, "The recurrence has an invalid first day of the week.");
    rule += ";WKST=" + weekdays[weekStart].toLatin1();
    if (type == 2) {
        const int dayOfWeek = start.date.dayOfWeek() % 7;
        if (on < 1 || on > 127 || !(on & (1 << dayOfWeek)))
            return fail(error, "The first event does not match the weekly recurrence.");
        QStringList days;
        for (int index = 0; index < 7; ++index) {
            if (on & (1 << index)) days.append(weekdays[index]);
        }
        rule += ";BYDAY=" + days.join(',').toLatin1();
    } else if (type == 3) {
        if (on < 0 || on >= 35) return fail(error, "The monthly recurrence day is invalid.");
        rule += ";BYDAY=" + QByteArray::number(on / 7 == 4 ? -1 : on / 7 + 1) + weekdays[on % 7].toLatin1();
    } else if (type == 4 || type == 5) {
        if (type == 5) rule += ";BYMONTH=" + QByteArray::number(start.date.month());
        rule += ";BYMONTHDAY=" + QByteArray::number(start.date.day());
    }
    const auto rawLast = field(desired, "repeatUntil");
    const QDate last = QDate::fromString(rawLast, Qt::ISODate);
    const int count = field(desired, "repeatOccurrences").toInt();
    if ((!rawLast.isEmpty() && !last.isValid()) || count < 0 || count > 999)
        return fail(error, "The recurrence has an invalid end.");
    if (last.isValid()) {
        // The end date counts. The old end stays when it still gives the same last occurrence.
        const auto text = QString::fromLatin1(rule).section(':', 1);
        const auto wanted = lastOccurrence(text, start.date, [&](const QDate& date, int) { return date <= last; });
        QByteArray end;
        for (const auto& candidate : {oldEnd, count ? "COUNT=" + QString::number(count) : QString{}})
            if (end.isEmpty() && !candidate.isEmpty() && wanted.isValid() && lastOccurrence(text, start, candidate) == wanted)
                end = candidate.toLatin1();
        if (end.isEmpty()) {
            // The RFC requires a UTC UNTIL for zoned date-times.
            const auto line = timeLine("UNTIL", last, start.time, start.zone.isEmpty() ? QString{} : QStringLiteral("UTC"));
            if (line.isEmpty()) return fail(error, "The recurrence end cannot be written in its desktop time zone.");
            end = "UNTIL=" + line.mid(line.indexOf(':') + 1);
        }
        rule += ';' + end;
    }
    if (!replaceProperty(item, rule, ICAL_RRULE_PROPERTY))
        return fail(error, "The recurrence could not be written.");
    if (!writeExceptions(item, desired, error)) return false;
    PimRecord check{};
    check.kind = PimKind::calendar;
    return readRepeat(item, start, check, error);
}

bool writeAlarm(icalcomponent* item, const PimRecord& desired, QString& error) {
    // decodeItem rejects multiple alarms before any edit.
    if (auto* existing = icalcomponent_get_first_component(item, ICAL_VALARM_COMPONENT)) {
        icalcomponent_remove_component(item, existing);
        icalcomponent_free(existing);
    }
    const auto raw = field(desired, "alarmAdvance");
    if (raw.isEmpty()) return true;
    bool valid = false;
    const int advance = raw.toInt(&valid);
    const int unit = field(desired, "alarmUnit").toInt();
    if (!valid || advance < 0 || advance > 255 || unit < 0 || unit > 2)
        return fail(error, "The event's alarm offset is invalid.");
    auto* alarm = icalcomponent_new_valarm();
    icalcomponent_add_component(item, alarm);
    const QByteArray duration = unit == 2 ? "-P" + QByteArray::number(advance) + 'D'
                                          : "-PT" + QByteArray::number(advance) + (unit == 1 ? 'H' : 'M');
    if (!replaceProperty(alarm, "TRIGGER:" + duration, ICAL_TRIGGER_PROPERTY)
        || !replaceProperty(alarm, "ACTION:DISPLAY", ICAL_ACTION_PROPERTY))
        return fail(error, "The event's alarm could not be written.");
    const QString text = field(desired, "summary");
    setText(alarm, ICAL_DESCRIPTION_PROPERTY, text.isEmpty() ? message("Calendar reminder") : text);
    return true;
}

bool writeTask(icalcomponent* item, const PimRecord& desired, const PimRecord& before, QString& error) {
    if (different(before, desired, {"dueDate", "dueTime"})) {
        const auto raw = field(desired, "dueDate");
        if (raw.isEmpty()) {
            removeProperty(item, ICAL_DUE_PROPERTY);
        } else {
            const auto date = QDate::fromString(raw, Qt::ISODate);
            const auto time = QTime::fromString(field(desired, "dueTime"), "HH:mm");
            const auto zone = dateTime(property(item, ICAL_DUE_PROPERTY)).tzid;
            if ((!field(desired, "dueTime").isEmpty() && !time.isValid()) || !date.isValid() || property(item, ICAL_DURATION_PROPERTY)
                || !replaceProperty(item, timeLine("DUE", date, time, zone), ICAL_DUE_PROPERTY))
                return fail(error, "The task's due date could not be written.");
        }
    }
    if (different(before, desired, {"priority"})) {
        const auto raw = field(desired, "priority");
        bool valid = false;
        const int priority = raw.toInt(&valid);
        if (raw.isEmpty() || (valid && priority == 0)) {
            removeProperty(item, ICAL_PRIORITY_PROPERTY);
        } else if (!valid || priority < 0 || priority > 9
                   || !replaceProperty(item, "PRIORITY:" + raw.toLatin1(), ICAL_PRIORITY_PROPERTY)) {
            return fail(error, "The task priority is invalid.");
        }
    }
    if (different(before, desired, {"complete"})) {
        if (!replaceProperty(item, field(desired, "complete") == "1" ? "STATUS:COMPLETED" : "STATUS:NEEDS-ACTION",
                             ICAL_STATUS_PROPERTY))
            return fail(error, "The task status could not be written.");
        if (property(item, ICAL_PERCENTCOMPLETE_PROPERTY))
            replaceProperty(item, field(desired, "complete") == "1" ? "PERCENT-COMPLETE:100" : "PERCENT-COMPLETE:0",
                            ICAL_PERCENTCOMPLETE_PROPERTY);
    }
    if (different(before, desired, {"complete", "completionDate"})) {
        const QString raw = field(desired, "completionDate");
        if (raw.isEmpty() || field(desired, "complete") != "1") {
            removeProperty(item, ICAL_COMPLETED_PROPERTY);
        } else {
            const auto date = QDate::fromString(raw, Qt::ISODate);
            if (!date.isValid() || !replaceProperty(item, timeLine("COMPLETED", date, QTime(0, 0), "UTC"),
                                                   ICAL_COMPLETED_PROPERTY))
                return fail(error, "The task's completion date is invalid.");
        }
    }
    return true;
}

}  // namespace

QString iCalendarUid(const QByteArray& raw, PimKind kind) {
    Component root(icalcomponent_new_from_string(raw.constData()), icalcomponent_free);
    auto* item = singleItem(root.get(), kind);
    return item ? QString::fromUtf8(icalcomponent_get_uid(item)) : QString{};
}

bool holdsOtherKind(const QByteArray& raw, PimKind kind) {
    Component root(icalcomponent_new_from_string(raw.constData()), icalcomponent_free);
    if (!root || icalcomponent_isa(root.get()) != ICAL_VCALENDAR_COMPONENT || icalcomponent_count_errors(root.get())) return false;
    bool other = false;
    for (const auto type : {ICAL_VEVENT_COMPONENT, ICAL_VTODO_COMPONENT, ICAL_VJOURNAL_COMPONENT}) {
        if (!icalcomponent_get_first_component(root.get(), type)) continue;
        if (type == componentKind(kind)) return false;
        other = true;
    }
    return other;
}

bool decodeICalendar(const QByteArray& raw, PimKind kind, PimRecord& record, QString& error) {
    Component root(icalcomponent_new_from_string(raw.constData()), icalcomponent_free);
    auto* item = singleItem(root.get(), kind);
    if (!item) {
        const auto type = componentKind(kind);
        auto* first = root && kind != PimKind::contacts && !icalcomponent_count_errors(root.get())
            ? icalcomponent_get_first_component(root.get(), type) : nullptr;
        if (!first) return fail(error, "The calendar item is invalid.");
        // The series has the name, and a changed occurrence can come before it.
        for (auto* next = first; next; next = icalcomponent_get_next_component(root.get(), type))
            if (!property(next, ICAL_RECURRENCEID_PROPERTY)) first = next;
        record.kind = kind;
        set(record, "summary", value(first, ICAL_SUMMARY_PROPERTY));
        return fail(error, "This has changed occurrences, which the handheld can't store.");
    }
    return decodeItem(item, kind, record, error);
}

QByteArray encodeICalendar(const PimRecord& record, const QString& stableUid,
                           const QByteArray& current, QString& error) {
    if (record.kind == PimKind::contacts) {
        fail(error, "Choose a calendar, task or memo.");
        return {};
    }
    Component root(current.isEmpty() ? icalcomponent_new_vcalendar()
                                     : icalcomponent_new_from_string(current.constData()), icalcomponent_free);
    const bool creating = current.isEmpty();
    auto* item = creating ? icalcomponent_new(componentKind(record.kind)) : singleItem(root.get(), record.kind);
    PimRecord before{};
    if (!item || (!creating && !decodeItem(item, record.kind, before, error))) {
        if (error.isEmpty()) fail(error, "The existing calendar item cannot safely be updated.");
        return {};
    }
    if (creating) {
        icalcomponent_add_component(root.get(), item);
        if (stableUid.isEmpty() || stableUid.contains('\r') || stableUid.contains('\n')) {
            fail(error, "The calendar item needs a valid identifier.");
            return {};
        }
        replaceProperty(root.get(), "VERSION:2.0", ICAL_VERSION_PROPERTY);
        replaceProperty(root.get(), "PRODID:-//Frondly//Desktop PIM//EN", ICAL_PRODID_PROPERTY);
        const auto stamp = QDateTime::currentDateTimeUtc().toString("yyyyMMdd'T'HHmmss'Z'").toLatin1();
        replaceProperty(item, "DTSTAMP:" + stamp, ICAL_DTSTAMP_PROPERTY);
        setText(item, ICAL_UID_PROPERTY, stableUid);
    }

    if (before.category != record.category)
        setText(item, ICAL_CATEGORIES_PROPERTY, QString::fromStdString(record.category));
    if (before.secret != record.secret)
        replaceProperty(item, record.secret ? "CLASS:PRIVATE" : "CLASS:PUBLIC", ICAL_CLASS_PROPERTY);

    if (record.kind == PimKind::memos) {
        if (different(before, record, {"text"})) {
            const QString text = field(record, "text");
            const auto firstLine = [](const QString& memo) { return memo.section('\n', 0, 0).trimmed(); };
            const auto title = QString::fromUtf8(icalcomponent_get_summary(item)).trimmed();
            const auto old = firstLine(field(before, "text"));
            setText(item, ICAL_DESCRIPTION_PROPERTY, text);
            // A title of its own stays.
            if (creating || title.isEmpty() || title == old || title == old.left(80).trimmed())
                setText(item, ICAL_SUMMARY_PROPERTY, firstLine(text).left(80));
        }
    } else {
        if (different(before, record, {"summary"})) setText(item, ICAL_SUMMARY_PROPERTY, field(record, "summary"));
        if (different(before, record, {"note"})) setText(item, ICAL_DESCRIPTION_PROPERTY, field(record, "note"));
    }

    if (record.kind == PimKind::tasks) {
        if (!writeTask(item, record, before, error)) return {};
    } else if (record.kind == PimKind::calendar) {
        if (different(before, record, {"location"}))
            setText(item, ICAL_LOCATION_PROPERTY, field(record, "location"));
        const bool temporalChange = creating || different(before, record, {"date", "startTime", "endTime", "endDate"});
        if (temporalChange && !writeEventTimes(item, record, error)) return {};
        if (temporalChange || !sameRepeat(item, before, record)) {
            if (!writeRepeat(item, before, record, error)) return {};
        } else if (different(before, record, {"exceptions"}) && !writeExceptions(item, record, error)) {
            return {};
        }
        if (different(before, record, {"alarmAdvance", "alarmUnit"}) && !writeAlarm(item, record, error)) return {};
    }
    PimRecord confirmed;
    if (!decodeItem(item, record.kind, confirmed, error)) return {};
    std::unique_ptr<char, decltype(&icalmemory_free_buffer)> bytes(icalcomponent_as_ical_string_r(root.get()),
                                                                  icalmemory_free_buffer);
    return bytes ? QByteArray(bytes.get()) : QByteArray{};
}

}  // namespace frondly::pim
