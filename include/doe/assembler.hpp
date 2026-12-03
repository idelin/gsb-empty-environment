// SPDX-License-Identifier: MIT
//
// Sequence-checked fragment reassembly for transports that tunnel DOE objects
// as numbered chunks (message-bus / management-channel deliveries). Each
// session owns its own assembler so interleaved chunks from different parties
// can never be concatenated into one buffer.

#pragma once

#include "doe/types.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace doe {

class SequencedAssembler {
public:
    explicit SequencedAssembler(std::size_t max_bytes = (1U << 20));

    void reset();

    // Submit fragment `seq` (zero-based, contiguous) with `data`/`size`.
    // Out-of-order, duplicate or gapped sequence numbers are rejected without
    // modifying the reassembly buffer.
    Status submit(std::uint32_t seq, const std::uint8_t* data, std::size_t size);
    Status submit(std::uint32_t seq, const std::vector<std::uint8_t>& chunk);

    // Verify the reassembled byte count equals the expected object length.
    Status finish(std::size_t expected_total_bytes);

    bool finished() const noexcept { return finished_; }
    std::size_t size() const noexcept { return buffer_.size(); }
    std::uint32_t nextSequence() const noexcept { return next_seq_; }
    std::size_t maxBytes() const noexcept { return max_bytes_; }

    const std::vector<std::uint8_t>& data() const noexcept { return buffer_; }
    std::vector<std::uint8_t> take();

private:
    std::vector<std::uint8_t> buffer_;
    std::size_t max_bytes_;
    std::uint32_t next_seq_ = 0;
    bool finished_ = false;
};

} // namespace doe
