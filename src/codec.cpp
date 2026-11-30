#include "iscsi/codec.hpp"

#include "iscsi/byte_order.hpp"
#include "iscsi/crc32c.hpp"

#include <algorithm>
#include <limits>

namespace iscsi {
namespace {

std::size_t padded_size(std::uint32_t size) noexcept {
    return (static_cast<std::size_t>(size) + 3u) & ~static_cast<std::size_t>(3u);
}

void append_be32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    const std::size_t offset = output.size();
    output.resize(offset + 4u);
    store_be32(output.data() + offset, value);
}

} // namespace

std::vector<std::uint8_t> encode_pdu(const Pdu& pdu, DigestConfig digest) {
    const std::array<std::uint8_t, kBhsSize> bhs = pdu.encode_bhs();

    std::vector<std::uint8_t> output;
    output.reserve(kBhsSize + pdu.additional_header.size() + 8u +
                   pdu.data.size() + 3u);

    output.insert(output.end(), bhs.begin(), bhs.end());
    output.insert(output.end(), pdu.additional_header.begin(),
                  pdu.additional_header.end());

    if (digest.header_digest) {
        append_be32(output, crc32c(output.data(), output.size()));
    }

    const std::size_t data_offset = output.size();
    output.insert(output.end(), pdu.data.begin(), pdu.data.end());
    const std::size_t padded = padded_size(static_cast<std::uint32_t>(pdu.data.size()));
    output.resize(data_offset + padded, 0u);

    if (digest.data_digest) {
        append_be32(output, crc32c(output.data() + data_offset, padded));
    }

    return output;
}

PduParser::PduParser(DigestConfig digest, std::uint32_t max_data_segment_length)
    : digest_(digest),
      max_data_segment_length_(max_data_segment_length) {
}

void PduParser::append(const std::uint8_t* data, std::size_t size) {
    if (size != 0u) {
        buffer_.insert(buffer_.end(), data, data + size);
    }
}

void PduParser::append(const std::vector<std::uint8_t>& data) {
    append(data.data(), data.size());
}

void PduParser::consume(std::size_t size) {
    buffer_.erase(buffer_.begin(),
                  buffer_.begin() + static_cast<std::vector<std::uint8_t>::difference_type>(size));
}

ParseResult PduParser::next() {
    ParseResult result;
    if (buffer_.size() < kBhsSize) {
        return result;
    }

    const std::uint32_t data_length = load_be24(buffer_.data() + 5);
    if (data_length > max_data_segment_length_) {
        result.status = ParseStatus::ProtocolError;
        result.message = "iSCSI DataSegmentLength exceeds configured limit";
        consume(kBhsSize);
        return result;
    }

    const std::size_t ahs_size = static_cast<std::size_t>(buffer_[4]) * 4u;
    const std::size_t header_size = kBhsSize + ahs_size;
    const std::size_t header_digest_size = digest_.header_digest ? 4u : 0u;
    const std::size_t data_size = padded_size(data_length);
    const std::size_t data_digest_size = digest_.data_digest ? 4u : 0u;

    if (header_size > std::numeric_limits<std::size_t>::max() - header_digest_size ||
        data_size > std::numeric_limits<std::size_t>::max() - header_size -
                        header_digest_size ||
        data_digest_size > std::numeric_limits<std::size_t>::max() - header_size -
                               header_digest_size - data_size) {
        result.status = ParseStatus::ProtocolError;
        result.message = "iSCSI PDU length overflow";
        consume(kBhsSize);
        return result;
    }

    const std::size_t total_size =
        header_size + header_digest_size + data_size + data_digest_size;
    if (buffer_.size() < total_size) {
        return result;
    }

    result.pdu = Pdu::from_bhs(buffer_.data());
    if (ahs_size != 0u) {
        result.pdu.additional_header.assign(
            buffer_.begin() + static_cast<std::vector<std::uint8_t>::difference_type>(kBhsSize),
            buffer_.begin() + static_cast<std::vector<std::uint8_t>::difference_type>(header_size));
    }

    std::size_t data_offset = header_size;
    if (digest_.header_digest) {
        result.received_digest = load_be32(buffer_.data() + header_size);
        result.computed_digest = crc32c(buffer_.data(), header_size);
        if (result.computed_digest != result.received_digest) {
            result.status = ParseStatus::DigestError;
            result.digest_error = DigestError::Header;
            result.message = "iSCSI header digest mismatch";
            consume(total_size);
            return result;
        }
        data_offset += 4u;
    }

    result.pdu.data.assign(
        buffer_.begin() + static_cast<std::vector<std::uint8_t>::difference_type>(data_offset),
        buffer_.begin() +
            static_cast<std::vector<std::uint8_t>::difference_type>(data_offset + data_length));

    if (digest_.data_digest) {
        const std::size_t digest_offset = data_offset + data_size;
        result.received_digest = load_be32(buffer_.data() + digest_offset);
        result.computed_digest = crc32c(buffer_.data() + data_offset, data_size);
        if (result.computed_digest != result.received_digest) {
            result.status = ParseStatus::DigestError;
            result.digest_error = DigestError::Data;
            result.message = "iSCSI data digest mismatch";
            consume(total_size);
            return result;
        }
    }

    result.status = ParseStatus::Pdu;
    consume(total_size);
    return result;
}

} // namespace iscsi
