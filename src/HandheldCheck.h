#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "sync/SyncStore.h"
#include "Rescue.h"
#include "SyncRules.h"

namespace frondSync {

// The connected handheld. The key is empty for a new or hard-reset Palm, which has no user yet.
struct ConnectedHandheld {
    std::string deviceKey, name;
    std::string model{};  // empty if it isn't known
};

// Set before a session starts and cleared once it has stopped. The functions run on the engine's thread.
struct HandheldCheck {
    // Sync only to this profile. A missing, renamed or replaced one fails the sync.
    int64_t profileId{0};
    uint32_t profilePcId{0};
    // Called before the handheld is assigned or named and before any records are read or written.
    // It can block while it calls keepAlive at least every second. keepAlive returns false once the
    // link has ended. Returns whether to sync.
    std::function<bool(const ConnectedHandheld&, const std::function<bool()>& keepAlive)> admit;
    // Called once the handheld is assigned to the profile, with the name and key it has now.
    std::function<void(const ConnectedHandheld&)> assigned;
    // Called when a part of the sync was left out and the rest went on, with a line for the user.
    // backupOnly is true when only backups were left out.
    std::function<void(const std::string&, bool backupOnly)> leftOut;
    RescueDestination rescue{};
    BackupPlan backup{};
    std::function<bool()> includePrivate{};
    std::shared_ptr<SyncRules> rules{};
};

constexpr int handheldKeepAliveMs = 3000;

void SetHandheldCheck(HandheldCheck check);
HandheldCheck CurrentHandheldCheck();
std::optional<ProfileInfo> FindCheckedProfile(SyncLibrary& library, const HandheldCheck& check, const std::string& name,
                                              std::string& error);

}
