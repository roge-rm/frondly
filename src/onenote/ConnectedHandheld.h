#pragma once

#include "OneNoteLink.h"

namespace oneNote {

// The handheld that ActiveSync still has open after a sync.
std::unique_ptr<HandheldFiles> connectedHandheld(std::shared_ptr<frondSync::RapiAccess> access);

} // namespace oneNote
