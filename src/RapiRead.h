#pragma once

#include "sync/SyncStream.h"

namespace frondSync {
// A large RAPI reply can take several read intervals over infrared.
inline bool ReadRapiReply(SyncStream& stream, void* data, size_t size, int idleMs) {
    auto* out = static_cast<uint8_t*>(data);
    while (size) {
        const auto count = stream.Read(out, size, idleMs);
        if (count <= 0 || size_t(count) > size) return false;
        out += count;
        size -= size_t(count);
    }
    return true;
}
}
