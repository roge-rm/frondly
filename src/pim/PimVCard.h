#pragma once

#include <QByteArray>
#include <QString>

#include "sync/PimRecord.h"

namespace frondly::pim {

bool decodeVCard(const QByteArray& data, frondSync::PimRecord& record, QString& error);
QString vCardUid(const QByteArray& data);
QByteArray encodeVCard(const frondSync::PimRecord& record, const QString& stableUid,
                       const QByteArray& current, QString& error);

}  // namespace frondly::pim
