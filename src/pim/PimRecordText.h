#pragma once

#include <QString>

#include "sync/PimRecord.h"

namespace frondly::pim {

// The fields of a record for the preview, one per line. Defaults like "not completed" are left out
// unless the other record has something else there.
QString recordText(const frondSync::PimRecord& record, const frondSync::PimRecord* other = nullptr);

}  // namespace frondly::pim
