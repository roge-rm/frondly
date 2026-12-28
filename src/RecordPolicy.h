#pragma once

#include "HandheldCheck.h"

namespace frondSync {

inline bool privateSyncEnabled() {
    const auto check = CurrentHandheldCheck();
    return check.includePrivate && check.includePrivate();
}

inline void recordNotice(const PimRecord& record, const std::string& reason) {
    const auto check = CurrentHandheldCheck();
    if (check.leftOut)
        check.leftOut(std::string(PimKindName(record.kind)) + " #" + std::to_string(record.id) + ". " + reason, false);
}

inline bool keepPrivate(const PimRecord& record, bool notify = true) {
    if (!record.secret || privateSyncEnabled()) return false;
    if (notify) recordNotice(record, "Private record left here.");
    return true;
}

}
