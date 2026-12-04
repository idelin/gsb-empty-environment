#pragma once

#include "tcp_ao/byte_span.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <set>
#include <vector>

namespace tcp_ao {

// Maintains the 32-bit Sequence Number Extension for one TCP direction.
//
// The sender-side transition follows the corrected RFC 5925 Appendix algorithm
// with a 32-bit half-space mask. For reception, TCP segments may arrive out of
// order around a wrap, so the authenticator tries the current extension and the
// adjacent extensions; the MAC itself selects the correct value.
class SneTracker {
public:
    uint32_t next_sent_sne(uint32_t segment_sequence);

    std::vector<uint32_t> receive_candidates(uint32_t segment_sequence) const;
    void observe_verified_sne(uint32_t sne);
    void reset();

    uint32_t current_sne() const noexcept { return current_sne_; }

private:
    static constexpr uint32_t kHalfSpace = 0x7FFFFFFFU;

    uint32_t current_sne_ = 0;
    uint32_t previous_sequence_ = 0;
    bool wrap_flag_ = false;
};

struct ReplayKey {
    uint8_t key_id = 0;
    uint32_t sne = 0;
    uint32_t sequence = 0;
    std::array<uint8_t, 12> mac{};

    bool operator<(const ReplayKey& other) const;
};

// Bounded exact-segment replay cache. A valid TCP-AO MAC authenticates the
// SNE/sequence pair; this cache rejects repeated authenticated segments while
// retaining the recent reorder window.
class ReplayGuard {
public:
    explicit ReplayGuard(std::size_t capacity = 4096);

    bool is_replay(uint8_t key_id, uint32_t sne, uint32_t sequence, ByteView mac) const;
    bool check_and_record(uint8_t key_id, uint32_t sne, uint32_t sequence, ByteView mac);
    void clear();
    std::size_t size() const noexcept { return keys_.size(); }

private:
    std::size_t capacity_;
    std::set<ReplayKey> keys_;
    std::deque<ReplayKey> insertion_order_;
};

} // namespace tcp_ao
