#pragma once

#include "sync/Dlp.h"
#include <set>

namespace frondSync {
// Before DLP 1.4 the whole request has to fit in one Palm OS memory chunk.
constexpr size_t palmRequestLimit = 65505;

inline std::string palmWriteProblem(const PalmDb& db, uint32_t maxRecord, bool largeEntries) {
    const auto fits = [largeEntries](size_t size, size_t overhead) {
        return size <= 65535 && (largeEntries || size <= palmRequestLimit - overhead);
    };
    if (!fits(db.appInfo.size(), 10) || !fits(db.sortInfo.size(), 10))
        return "The database has an information block too large for this handheld.";
    std::set<uint64_t> ids;
    for (const auto& r : db.records) {
        if (!db.Resource() && (r.attributes & recDeleted)) continue;
        const auto size = r.data.size();
        if (!size) {
            if (db.Resource()) return "Empty resource " + FourCc(r.type) + " " + std::to_string(r.id) + ".";
            return "The database contains an empty record.";
        }
        if (size > 65525 || (maxRecord && size > maxRecord) || !fits(size, db.Resource() ? 16 : 14))
            return "A record or resource is too large for this handheld.";
        // The handheld assigns a fresh ID to each new record with ID zero.
        if (!db.Resource() && !r.uid) continue;
        const uint64_t id = db.Resource() ? (uint64_t(r.type) << 16) | r.id : r.uid;
        if (!ids.insert(id).second) return "Two records or resources have the same ID.";
    }
    return {};
}
}
