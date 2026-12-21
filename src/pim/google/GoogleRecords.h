#pragma once

#include <QJsonObject>
#include <QSet>

#include "../PimProvider.h"

namespace frondly::pim::google {

inline constexpr auto contactFields =
    "metadata,names,phoneNumbers,emailAddresses,organizations,addresses,birthdays,biographies,urls,clientData";
inline constexpr auto markerKey = "frondly-sync-create";

RemoteRecord contactRecord(const QJsonObject& person);
Error contactChanges(const QJsonObject& current, const WriteRequest& request, QJsonObject& patch);
bool markedContact(const QJsonObject& person, const QString& key);

RemoteRecord eventRecord(const QJsonObject& event);
Error eventChanges(const QJsonObject& current, const WriteRequest& request, const QString& calendarZone,
                   QJsonObject& patch);

}  // namespace frondly::pim::google
