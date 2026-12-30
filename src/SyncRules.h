#pragma once

#include <memory>
#include <array>
#include <functional>
class QJsonArray;
class QString;
class QJsonObject;
#include "sync/SyncStore.h"
#include "device/DeviceJobs.h"

namespace frondSync {
enum class Direction { both, receive, send, off };
struct Rule {
    Direction direction{Direction::both};
    bool deletes{true}, preview{};
    bool receive() const { return direction == Direction::both || direction == Direction::receive; }
    bool send() const { return direction == Direction::both || direction == Direction::send; }
    bool off() const { return direction == Direction::off; }
};
enum class Decision { defer, apply, handheld, computer, both };
constexpr bool largeRemoval(int count, int linked) {
    return count > 0 && (count >= linked || count >= 20 || (count >= 3 && count * 4 >= linked));
}

class SyncJudge;
void configureAirJudge(SyncJudge&, const std::vector<PimKind>&);
frondDevice::JobControl configureSync(frondDevice::SyncRequest&, const std::vector<PimKind>&);
void recordReceipts(const std::vector<SyncReceipt>&);

struct SyncRules {
    std::string scope, noteProfile;
    void keepNote(const std::string& path, const Bytes& object) const;
    bool coordinated{}, previewAll{};
    std::array<Rule,5> items{};
    std::function<std::string(const std::string&,int)> ask;
    std::function<bool()> keepAlive;
    void load(SyncProfile&, const std::string& key, bool pocket, bool sendMemos);
    void save(SyncProfile&);
    QJsonArray history(SyncProfile&) const;
    bool undo(SyncProfile&, const QJsonObject&);
    void start(SyncProfile&, const std::string& key, bool pocket = false, bool sendMemos = true);
    void finish(SyncProfile&, int installed, const std::string& files = {});
    std::map<int64_t,PimRecord> before;
    int outbound{}, skipped{};
};
std::shared_ptr<SyncRules> activeRules();
Rule rule(PimKind kind);
Rule fileRule();
void beginInstall(SyncProfile&, const InstallItem&);
bool allowRemoval(Rule policy, const std::string& name, bool send, int count, int linked, bool partial = false);
Decision review(SyncProfile&, PimKind, const PimRecord* computer, const PimRecord* handheld,
                bool send, bool conflict = false, bool both = false);
QString describeRecord(const PimRecord*);
}
