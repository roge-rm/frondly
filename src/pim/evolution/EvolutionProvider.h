#pragma once

#include "../PimProvider.h"

#include <memory>

namespace frondly::pim {

std::unique_ptr<Provider> makeEvolutionProvider();

}  // namespace frondly::pim
