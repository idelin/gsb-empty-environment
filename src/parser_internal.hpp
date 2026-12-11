#pragma once

#include "bufr_stream/bufr.hpp"

#include <cstdint>
#include <span>

namespace bufr::detail {

struct DecodeOutcome {
    DecodeError error;
    bool zero_subsets = false;
};

DecodeOutcome decode_message(std::span<const std::uint8_t> message,
                            std::uint64_t base_offset,
                            TableRegistry& tables,
                            EventSink& sink,
                            const DecodeOptions& options);

std::uint32_t descriptor_code(std::uint8_t first, std::uint8_t second) noexcept;
std::uint16_t descriptor_wire(std::uint32_t code) noexcept;

} // namespace bufr::detail
