#pragma once

#include "PimProvider.h"

namespace frondly::pim {

// True if remote already has everything the desktop can hold of local. Handheld-only fields,
// labels on empty phone slots and the order of phones and addresses don't count.
bool sameOnDesktop(const Provider& provider, const Collection& collection, const frondSync::PimRecord& local,
                   const frondSync::PimRecord& remote);

// The same check for a record that already went through Provider::projected().
bool sameRecord(const frondSync::PimRecord& stored, const frondSync::PimRecord& remote);

// The fields of a record that any desktop source can hold, with the slots left where they are.
frondSync::PimRecord desktopFields(const frondSync::PimRecord& record);

}  // namespace frondly::pim
