#pragma once

#include <algorithm>
#include <vector>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>

#include "sync/SyncStore.h"

namespace syncSample {
using namespace frondSync;

inline std::vector<PimRecord> records() {
    std::vector<PimRecord> rows;
    for (const auto* company : {"Garage", "School"}) {
        PimRecord person;
        person.kind = PimKind::contacts;
        person.fields = {{"firstName", "René"}, {"lastName", "Côté"}, {"company", company}};
        person.category = rows.empty() ? "Business" : "Personal";
        rows.push_back(person);
    }
    PimRecord meeting;
    meeting.kind = PimKind::calendar;
    meeting.fields = {{"summary", "Café"}, {"date", "2027-01-12"}, {"startTime", "14:00"}, {"endTime", "14:30"},
                      {"repeatType", "2"}, {"repeatInterval", "1"}, {"repeatOn", "4"}, {"repeatWeekStart", "0"},
                      {"repeatUntil", "2027-02-16"}, {"exceptions", "2027-01-26"}, {"alarmAdvance", "15"}, {"alarmUnit", "0"}};
    rows.push_back(meeting);
    PimRecord task;
    task.kind = PimKind::tasks;
    task.fields = {{"summary", "Buy milk"}, {"dueDate", "2027-01-15"}};
    task.secret = true;
    rows.push_back(task);
    PimRecord memo;
    memo.kind = PimKind::memos;
    memo.fields = {{"text", "Résumé"}};
    rows.push_back(memo);
    return rows;
}

// Keep the drawing and card outside the exchange folder until a simulator can serve them.
inline const QMap<QString, QByteArray> originals{
    {"Card/lab.txt", "Lab file 1\n"},
    {"Notes/mixed.svg", R"(<svg xmlns="http://www.w3.org/2000/svg" width="120" height="80"><text x="5" y="20">Milk</text><path d="M5 40 L20 55 L55 25" fill="none" stroke="black"/></svg>)"}
};

inline bool seed(SyncProfile& store, const QString& folder) {
    std::string error;
    for (auto row : records())
        if (!store.SavePimRecord(row, error)) return false;
    for (auto it = originals.begin(); it != originals.end(); ++it) {
        QFile file(folder + "/Sample/" + it.key());
        if (!QDir().mkpath(QFileInfo(file).absolutePath()) || !file.open(QIODevice::NewOnly | QIODevice::WriteOnly) ||
            file.write(it.value()) != it.value().size()) return false;
    }
    // A dummy installer for another handheld must stay queued.
    Bytes cab(100);
    std::copy_n("MSCF", 4, cab.begin());
    InstallItem item;
    return store.QueueInstall("winmo:11111111111111111111111111111111", "Lab.cab", cab, item, error, "cab");
}

inline bool containsFields(const PimRecord& row, const PimRecord& wanted) {
    return std::includes(row.fields.begin(), row.fields.end(), wanted.fields.begin(), wanted.fields.end());
}

inline bool intact(SyncProfile& store, const QString& folder) {
    for (auto it = originals.begin(); it != originals.end(); ++it) {
        QFile file(folder + "/Sample/" + it.key());
        if (!file.open(QIODevice::ReadOnly) || file.readAll() != it.value()) return false;
    }
    if (store.InstallQueue(true).size() != 1) return false;
    const auto expected = records();
    for (auto kind : {PimKind::contacts, PimKind::calendar, PimKind::tasks, PimKind::memos}) {
        auto rows = store.PimRecords(kind);
        for (const auto& wanted : expected) {
            if (wanted.kind != kind) continue;
            const auto match = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
                return row.category == wanted.category && row.secret == wanted.secret && containsFields(row, wanted);
            });
            if (match == rows.end()) return false;
            rows.erase(match);
        }
        if (!rows.empty()) return false;
    }
    return true;
}
}
