#pragma once
#include "Storage.h"
#include "device/DeviceSession.h"

namespace storage {
using Device = std::shared_ptr<frondDevice::Session>;
inline void checked(const frondDevice::Error& error) {
    if (!error.ok()) throw std::runtime_error(error.path.empty()?error.message:error.path+": "+error.message);
}
template<class T> T checked(frondDevice::Result<T> result) {
    checked(result.error);
    return std::move(result.value);
}
Store deviceStore(Device,frondDevice::Volume,bool mobile);
}
