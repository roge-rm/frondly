#pragma once

#include "../PimProvider.h"

#include <QDateTime>
#include <memory>

namespace frondly::pim::native {
using namespace frondSync;

struct Event {
    QDateTime start, end;
    bool allDay{};
};
std::optional<Event> times(const PimRecord&);
bool setTimes(PimRecord&, const Event&);
QString field(const PimRecord&, const std::string&);
void put(PimRecord&, const std::string&, const QString&);
RemoteRecord finish(RemoteRecord, const QString& version);

class Store {
 public:
    virtual ~Store() = default;
    virtual Error folders(PimKind, QString&, QList<Collection>&) = 0;
    virtual Error read(const Collection&, QList<RemoteRecord>&) = 0;
    // Recheck the folder and revision on the actual object before changing it.
    virtual Error save(const Collection&, const WriteRequest&, RemoteRecord&) = 0;
};

std::unique_ptr<Provider> provider(PimKind, std::unique_ptr<Store>);
std::unique_ptr<Store> openStore();
}
