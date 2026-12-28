#include "PimMatch.h"

#include <algorithm>
#include <initializer_list>

#include "PimContactSlots.h"

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using frondSync::PimRecord;

std::string field(const PimRecord& record, const char* key) {
    const auto found = record.fields.find(key);
    return found == record.fields.end() ? std::string{} : found->second;
}

PimRecord comparable(PimRecord record) {
    if (record.kind == PimKind::contacts) {
        sortContactSlots(record);
        record.fields.erase("displayPhone");
    } else if (record.kind == PimKind::calendar) {
        // The end date and the count give the same occurrences. The first weekday only matters
        // when a weekly event skips weeks.
        if (!field(record, "repeatUntil").empty()) record.fields.erase("repeatOccurrences");
        if (field(record, "repeatType") != "2" || field(record, "repeatInterval") == "1") record.fields.erase("repeatWeekStart");
    }
    for (auto it = record.fields.begin(); it != record.fields.end();)
        it = it->second.empty() ? record.fields.erase(it) : std::next(it);
    return record;
}

}  // namespace

bool sameRecord(const PimRecord& stored, const PimRecord& remote) {
    const auto left = comparable(stored);
    const auto right = comparable(remote);
    return left.fields == right.fields && left.category == right.category && left.secret == right.secret;
}

bool sameOnDesktop(const Provider& provider, const Collection& collection, const PimRecord& local, const PimRecord& remote) {
    const auto stored = provider.projected(collection, local);
    return stored && sameRecord(*stored, remote);
}

PimRecord desktopFields(const PimRecord& record) {
    std::initializer_list<const char*> names;
    static constexpr std::initializer_list<const char*> contacts{"firstName", "lastName", "company", "title", "note",
                                                                 "webpage", "birthday"};
    static constexpr std::initializer_list<const char*> events{
        "summary", "note", "location", "date", "startTime", "endTime", "endDate", "alarmAdvance", "alarmUnit", "repeatType",
        "repeatInterval", "repeatOn", "repeatWeekStart", "repeatUntil", "repeatOccurrences", "exceptions"};
    static constexpr std::initializer_list<const char*> tasks{"summary", "note", "dueDate", "dueTime", "priority", "complete",
                                                              "completionDate"};
    static constexpr std::initializer_list<const char*> memos{"text"};
    switch (record.kind) {
        case PimKind::contacts: names = contacts; break;
        case PimKind::calendar: names = events; break;
        case PimKind::tasks: names = tasks; break;
        case PimKind::memos: names = memos; break;
    }
    PimRecord result;
    result.kind = record.kind;
    for (const auto& [key, value] : record.fields)
        if (std::find(names.begin(), names.end(), key) != names.end() ||
            (record.kind == PimKind::contacts && isContactSlot(key))) result.fields.emplace(key, value);
    return result;
}

}  // namespace frondly::pim
