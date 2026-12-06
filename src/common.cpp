#include "av2/common.hpp"

#include <algorithm>
#include <atomic>

namespace av2 {

void secureZero(void* data, std::size_t size) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    std::uint8_t* p = static_cast<std::uint8_t*>(data);
    volatile std::uint8_t* vp = p;
    while (size-- > 0) {
        *vp++ = 0;
    }
#else
    std::uint8_t* p = static_cast<std::uint8_t*>(data);
    std::fill(p, p + size, 0);
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

void secureZero(Bytes& data) noexcept {
    if (!data.empty()) {
        secureZero(data.data(), data.size());
    }
}

bool constantTimeEqual(const std::uint8_t* left,
                       const std::uint8_t* right,
                       std::size_t size) noexcept {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < size; ++i) {
        diff |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return diff == 0;
}

Nid maskNid(Nid nid) noexcept {
    nid[6] &= 0x3F;
    return nid;
}

bool nidReservedBitsClear(const Nid& nid) noexcept {
    return (nid[6] & 0xC0) == 0;
}

bool nidEqual(const Nid& left, const Nid& right) noexcept {
    return constantTimeEqual(left.data(), right.data(), left.size());
}

Bytes toBytes(const std::string& value) noexcept {
    return Bytes(value.begin(), value.end());
}

}  // namespace av2
