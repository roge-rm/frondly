#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pollen {
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t maxPayload = 4096;

inline Bytes frame(std::uint8_t type, const std::uint8_t* payload = nullptr, std::size_t size = 0) {
    if (size > maxPayload || (size && !payload)) return {};
    Bytes result{0xb7, type, std::uint8_t(size), std::uint8_t(size >> 8)};
    if (size) result.insert(result.end(), payload, payload + size);
    return result;
}

class Decoder {
    Bytes pending;
 public:
    // Return false from badHeader to close the session, true to look for the next frame.
    // Payload pointers are valid only inside receive. Discard the decoder on failure.
    template<typename Receive, typename BadHeader>
    bool feed(const std::uint8_t* input, std::size_t size, Receive receive, BadHeader badHeader) {
        for (std::size_t i = 0; i < size; ++i) {
            pending.push_back(input[i]);
            while (!pending.empty()) {
                if (pending[0] == 0xb7 && pending.size() < 4) break;
                if (pending[0] == 0xb7) {
                    const auto length = std::size_t(pending[2]) + 256u * pending[3];
                    if (length <= maxPayload) {
                        if (pending.size() < 4 + length) break;
                        if (!receive(pending[1], pending.data()+4, length)) return false;
                        pending.clear();
                        break;
                    }
                }
                if (!badHeader()) return false;
                pending.erase(pending.begin());
            }
        }
        return true;
    }
};
}
