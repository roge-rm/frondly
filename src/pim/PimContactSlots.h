#pragma once

#include <string>

#include "sync/PimRecord.h"

namespace frondly::pim {

// Handhelds keep phones and addresses in numbered slots that can have gaps and carry labels.
// Desktop records number them in the order they were read. Entries are paired by content here,
// so no slot map has to be saved with the link.

bool isContactSlot(const std::string& key);

// Applies the desktop changes between before and remote to the slots in local.
void importContactSlots(frondSync::PimRecord& local, const frondSync::PimRecord& before,
                        const frondSync::PimRecord& remote);

// Puts the changes between localBase and local at the desktop's own numbering, and leaves
// the result in local. Returns false if the desktop record has no room for a new entry.
bool exportContactSlots(frondSync::PimRecord& local, const frondSync::PimRecord& localBase,
                        const frondSync::PimRecord& remote);

// Renumbers the filled slots in a fixed order, so two contacts can be compared.
void sortContactSlots(frondSync::PimRecord& record);

}  // namespace frondly::pim
