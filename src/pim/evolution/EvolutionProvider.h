#pragma once

#include "../PimProvider.h"

#include <memory>

struct _GError;

namespace frondly::pim {

std::unique_ptr<Provider> makeEvolutionProvider();

// Sorts the error from an add or modify call. Takes ownership of it.
Error evolutionWriteError(_GError* error);

}  // namespace frondly::pim
