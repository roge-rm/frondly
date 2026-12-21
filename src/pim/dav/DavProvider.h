#pragma once

#include <memory>

#include <QUrl>

#include "../PimProvider.h"

namespace frondly::pim {

std::unique_ptr<Provider> makeDavProvider(const QUrl& endpoint, const QString& username,
                                          const QString& password);

}  // namespace frondly::pim
