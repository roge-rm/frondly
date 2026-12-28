#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "sync/Dlp.h"
#include "sync/SynceRapi.h"

class QString;
namespace storage { struct Browser; }

namespace frondSync {
class SyncProfile;
using RescueDestination = std::function<std::string(const std::string&, const std::function<bool()>&)>;
using ReadPalm = std::function<bool(const DbInfo&, PalmDb&, std::string&)>;

struct RestorePlan {
    std::string folder, key, hash;
    RescueDestination confirm{};
    std::function<void(const QString&)> compare{};
};

struct BackupPlan {
    std::string deviceId;
    std::function<std::string(const std::string&)> due;
    std::function<void(const std::string&)> completed;
    RestorePlan restore{};
    std::shared_ptr<storage::Browser> browser{};
    bool infrared{};
};

struct BackupSource {
    std::string deviceId, identity, os;
    bool required{};
    bool legacy{};
    bool infrared{};
};

void backupDesktop(SyncProfile&, const QString& destination, const std::string& deviceId);
bool VerifyPartialBackup(const QString& folder);
bool VerifyBackup(const QString& folder);
std::string RescuePalm(const RescueDestination&, DlpClient&, const std::vector<DbInfo>&, const ReadPalm&, const BackupSource&,
                       const SysInfo&, const RestorePlan&);
std::string RescueDocuments(const RescueDestination&, FrondRapi*, const BackupSource&, SyncProfile* profile = nullptr,
                            const RestorePlan& restore = {});
}
