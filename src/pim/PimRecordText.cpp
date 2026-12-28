#include "PimRecordText.h"

#include <QCoreApplication>
#include <QLocale>
#include <QStringList>

#include <set>
#include <vector>

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;

QString tr(const char* message) {
    return QCoreApplication::translate("PimDesktopSync", message);
}

// The record editor has these labels too.
QString editorText(const char* message) {
    return QCoreApplication::translate("SyncWindow", message);
}

struct Row {
    QString key;
    QString label;
};

std::vector<Row> rows(PimKind kind) {
    switch (kind) {
        case PimKind::contacts: {
            std::vector<Row> result{{"firstName", editorText("First name")}, {"lastName", editorText("Last name")},
                                    {"company", editorText("Company")}, {"title", editorText("Job title")}};
            for (int i = 1; i <= 7; ++i) result.push_back({"phone" + QString::number(i), editorText("Phone or email %1").arg(i)});
            for (int i = 1; i <= 3; ++i) {
                const auto add = [&](const char* key, const char* label) {
                    if (i == 1) result.push_back({key, editorText(label)});
                    else result.push_back({key + QString::number(i), editorText("%1 (%2)").arg(editorText(label)).arg(i)});
                };
                add("street", "Street");
                add("city", "City");
                add("state", "Province or state");
                add("postalCode", "Postal code");
                add("country", "Country");
            }
            result.insert(result.end(), {{"birthday", tr("Birthday")}, {"webpage", editorText("Website")},
                                         {"chat1", editorText("Chat 1")}, {"chat2", editorText("Chat 2")}});
            for (int i = 1; i <= 9; ++i) result.push_back({"custom" + QString::number(i), editorText("Custom %1").arg(i)});
            result.insert(result.end(), {{"children", tr("Children")}, {"note", editorText("Note")}});
            return result;
        }
        case PimKind::calendar:
            return {{"summary", editorText("Summary")}, {"date", tr("Date")}, {"startTime", tr("Start")}, {"endDate", tr("End date")}, {"endTime", tr("End")},
                    {"location", editorText("Location")}, {"alarmAdvance", tr("Reminder")}, {"repeatType", tr("Repeats")},
                    {"repeatInterval", tr("Repeat interval")}, {"repeatOn", tr("Repeats on")},
                    {"repeatWeekStart", tr("Week starts on")}, {"repeatUntil", tr("Repeats until")},
                    {"repeatOccurrences", tr("Number of repeats")}, {"exceptions", tr("Dates left out")},
                    {"note", editorText("Note")}};
        case PimKind::tasks:
            return {{"summary", editorText("Summary")}, {"dueDate", tr("Due")}, {"dueTime", tr("Due time")}, {"priority", editorText("Priority")},
                    {"complete", editorText("Completed")}, {"completionDate", tr("Completed on")},
                    {"alarmTime", tr("Reminder time")}, {"alarmDays", tr("Reminder days before")},
                    {"repeatStart", tr("Repeats from")}, {"repeatType", tr("Repeats")}, {"repeatInterval", tr("Repeat interval")},
                    {"repeatOn", tr("Repeats on")}, {"repeatWeekStart", tr("Week starts on")},
                    {"repeatUntil", tr("Repeats until")}, {"note", editorText("Note")}};
        case PimKind::memos: return {{"text", editorText("Text")}};
    }
    return {};
}

// Handheld settings and saved wire data. No desktop source has them.
bool internal(const QString& key) {
    static const std::set<QString> keys{"displayPhone", "contactOptions", "addressOptions", "chatOptions",
                                        "birthdayOptions", "birthdayReminder", "taskOptions"};
    return keys.count(key) || key.startsWith("airsync");
}

QString raw(const PimRecord& record, const QString& key) {
    const auto found = record.fields.find(key.toStdString());
    return found == record.fields.end() ? QString{} : QString::fromStdString(found->second);
}

QString named(const QString& value, const QStringList& names) {
    bool number = false;
    const int index = value.toInt(&number);
    return number && index >= 0 && index < names.size() ? names.at(index) : value;
}

QString phone(const PimRecord& record, const QString& key, const QString& value) {
    auto label = raw(record, "phoneLabel" + key.mid(5));
    // The same defaults as the contact comparison.
    if (label.isEmpty()) label = value.contains('@') ? "4" : "3";
    const auto name = named(label, {editorText("Work"), editorText("Home"), editorText("Fax"), editorText("Other"),
                                    editorText("Email"), editorText("Main"), editorText("Pager"), editorText("Mobile")});
    return tr("%1 (%2)").arg(value, name == label ? editorText("Custom %1").arg(label) : name);
}

QString reminder(const PimRecord& record, const QString& value) {
    const auto unit = raw(record, "alarmUnit");
    const auto text = unit.isEmpty() || unit == "0" ? tr("%1 min before") : unit == "1" ? tr("%1 h before")
        : unit == "2" ? tr("%1 days before") : tr("%1 before, unit %2").arg("%1", unit);
    return text.arg(value);
}

// Weekdays count from Sunday here.
QString weekday(int day) {
    return QLocale().standaloneDayName(day ? day : 7);
}

QString repeatDays(const PimRecord& record, const QString& value) {
    const auto type = raw(record, "repeatType");
    bool number = false;
    const int on = value.toInt(&number);
    if (type == "2" && number && on > 0 && on < 128) {
        QStringList days;
        for (int day = 0; day < 7; ++day) if (on >> day & 1) days << weekday(day);
        return days.join(", ");
    }
    if (type == "3" && number && on >= 0 && on < 35) {
        const QStringList weeks{tr("First %1"), tr("Second %1"), tr("Third %1"), tr("Fourth %1"), tr("Last %1")};
        return weeks.at(on / 7).arg(weekday(on % 7));
    }
    // The other kinds don't use it.
    return type == "2" || type == "3" ? value : QString{};
}

QString shown(const PimRecord& record, const QString& key) {
    const auto value = raw(record, key);
    if (value.isEmpty()) return {};
    if (record.kind == PimKind::contacts)
        return key.startsWith("phone") && key.size() == 6 ? phone(record, key, value) : value;
    if (key == "complete") return named(value, {tr("No"), tr("Yes")});
    if (key == "alarmAdvance") return reminder(record, value);
    if (key == "repeatType")
        return named(value, {tr("Never"), tr("Daily"), tr("Weekly"), tr("Monthly by day"), tr("Monthly by date"), tr("Yearly")});
    if (key == "repeatOn") return repeatDays(record, value);
    // These two are left out where the event comparison ignores them.
    if (key == "repeatWeekStart") {
        const auto interval = raw(record, "repeatInterval");
        if (raw(record, "repeatType") != "2" || interval == "1") return {};
        return named(value, {weekday(0), weekday(1), weekday(2), weekday(3), weekday(4), weekday(5), weekday(6)});
    }
    if (key == "repeatOccurrences" && !raw(record, "repeatUntil").isEmpty()) return {};
    return value;
}

bool usual(const PimRecord& record, const QString& key) {
    const auto value = raw(record, key);
    return value.isEmpty() || ((key == "complete" || key == "repeatType") && value == "0") || (key == "repeatInterval" && value == "1");
}

}  // namespace

QString recordText(const PimRecord& record, const PimRecord* other) {
    QStringList lines;
    std::set<QString> done;
    const auto add = [&](const QString& key, const QString& label) {
        done.insert(key);
        const auto value = shown(record, key);
        const bool different = other && value != shown(*other, key);
        if (!value.isEmpty() && (different || !usual(record, key))) lines << QStringLiteral("%1: %2").arg(label, value);
    };
    for (const auto& row : rows(record.kind)) add(row.key, row.label);
    if (!record.category.empty()) lines.prepend(tr("Category: %1").arg(QString::fromStdString(record.category)));
    for (const auto& field : record.fields) {
        const auto key = QString::fromStdString(field.first);
        // Labels and units are shown with their value, and mean nothing without one.
        const bool part = (record.kind == PimKind::contacts && key.startsWith("phoneLabel")) || key == "alarmUnit";
        if (!done.count(key) && !internal(key) && !part) add(key, key);
    }
    return lines.join('\n');
}

}  // namespace frondly::pim
