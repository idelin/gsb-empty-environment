#pragma once

#include <cstdint>

#include "sscp/sscp.h"
#include "sscp_internal.h"

namespace sscp {

// Inner fragment header (inside the encrypted payload):
//   uint16 total_message_size
//   uint16 fragment_offset
//   uint16 fragment_length
//   bytes  fragment data
constexpr std::size_t FRAG_HDR_SIZE = 6;

class Reassembler {
public:
    Reassembler(std::size_t max_message_size, std::size_t max_fragments,
                std::uint32_t timeout_ms, const IClock* clock);

    // Reset state, e.g. when a non-fragment frame arrives or handshake runs.
    void reset();

    // Insert one decrypted FRAGMENT payload. Returns:
    //   OK_FRAGMENT_PENDING when more fragments are needed,
    //   OK with complete message copied into out,
    //   or a rejection status.
    Status insert(const std::uint8_t* payload, std::size_t n,
                  std::uint64_t now_ms, Bytes& out);

    bool active() const {
        return total_ > 0;
    }

private:
    std::size_t max_message_;
    std::size_t max_fragments_;
    std::uint32_t timeout_ms_;

    Bytes buffer_;
    std::vector<bool> filled_;
    std::size_t total_ = 0;
    std::size_t filled_count_ = 0;
    std::size_t fragment_count_ = 0;
    std::uint64_t start_ms_ = 0;
};

} // namespace sscp
