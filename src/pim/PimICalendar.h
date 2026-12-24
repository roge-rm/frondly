#pragma once

#include <QByteArray>
#include <QString>

#include "sync/PimRecord.h"

namespace frondly::pim {

QString iCalendarUid(const QByteArray& raw, frondSync::PimKind kind);
// Holds other items, like tasks, and none of this kind.
bool holdsOtherKind(const QByteArray& raw, frondSync::PimKind kind);
bool decodeICalendar(const QByteArray& raw, frondSync::PimKind kind,
                     frondSync::PimRecord& record, QString& error);
QByteArray encodeICalendar(const frondSync::PimRecord& record, const QString& stableUid,
                           const QByteArray& current, QString& error);

}  // namespace frondly::pim
