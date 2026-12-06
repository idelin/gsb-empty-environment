#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "rail50159/common.hpp"

namespace rail50159 {

// Direction-specific 32-bit sequence sliding window.
//
// The wire sequence is 32 bits. Internally the window uses an extended
// 64-bit base so that a legitimate 0xFFFFFFFF -> 0 wrap is represented as a
// forward step. Replayed values below the contiguous base are rejected even
// if their 32-bit representation was used in an earlier wrap epoch.
class SequenceWindow {
public:
    struct Check {
        ErrorCode code = ErrorCode::Ok;
        std::uint32_t wire_sequence = 0;
        std::uint64_t extended_sequence = 0;
        bool newly_accepted = false;
        bool advanced = false;
    };

    explicit SequenceWindow(std::size_t window_size = 64,
                            std::uint64_t initial_extended = 0);

    Check checkAndMark(std::uint32_t wire_sequence);
    void reset(std::uint64_t initial_extended = 0);

    std::uint64_t nextExpected() const noexcept;
    std::size_t windowSize() const noexcept;
    std::uint64_t acceptedCount() const noexcept;

private:
    std::size_t window_size_;
    std::uint64_t next_expected_;
    std::vector<std::uint8_t> seen_;
    std::uint64_t accepted_count_ = 0;
};

}  // namespace rail50159
