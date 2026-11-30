#pragma once

#include "iscsi/pdu.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace iscsi {

std::vector<std::uint8_t> encode_pdu(const Pdu& pdu,
                                     DigestConfig digest = DigestConfig{});

enum class ParseStatus {
    NeedMore,
    Pdu,
    DigestError,
    ProtocolError
};

struct ParseResult {
    ParseStatus status = ParseStatus::NeedMore;
    Pdu pdu;
    DigestError digest_error = DigestError::None;
    std::uint32_t computed_digest = 0;
    std::uint32_t received_digest = 0;
    std::string message;
};

class PduParser {
public:
    explicit PduParser(DigestConfig digest = DigestConfig{},
                       std::uint32_t max_data_segment_length = kMaxDataSegmentLength);

    void append(const std::uint8_t* data, std::size_t size);
    void append(const std::vector<std::uint8_t>& data);

    ParseResult next();

    std::size_t buffered() const noexcept {
        return buffer_.size();
    }

    void reset() noexcept {
        buffer_.clear();
    }

private:
    void consume(std::size_t size);

    DigestConfig digest_;
    std::uint32_t max_data_segment_length_;
    std::vector<std::uint8_t> buffer_;
};

} // namespace iscsi
