#pragma once

#include <memory>

#include "../PimProvider.h"
#include "GoogleHttp.h"

namespace frondly::pim {

std::unique_ptr<Provider> makeGoogleProvider(const QString& accessToken, frondSync::PimKind kind,
                                             google::Exchange request = google::exchange);

}  // namespace frondly::pim
