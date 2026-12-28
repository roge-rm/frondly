#pragma once
#include "NativeProvider.h"
#include "../google/GoogleHttp.h"

namespace frondly::pim::native {
std::unique_ptr<Provider> graph(PimKind, const QString& token, google::Exchange send = google::exchange);
}
