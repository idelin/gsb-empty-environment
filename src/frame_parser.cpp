// SPDX-License-Identifier: MIT

#include "doe/frame_parser.hpp"

#include <algorithm>
#include <cstring>

namespace doe {

namespace {

std::uint32_t loadLe32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

void storeLe32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFFU);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

} // namespace

Result<DoeDataObject> parseFrame(const std::uint8_t* data, std::size_t size,
                                 const PolicyLimits& limits) {
    if (data == nullptr) {
        return Result<DoeDataObject>(ErrorCode::InvalidArgument,
                                     "null frame buffer");
    }
    if (size < 8U) {
        return Result<DoeDataObject>(ErrorCode::TruncatedHeader,
                                     "frame shorter than the 8-byte DOE header");
    }

    Result<DoeHeader> header_result = DoeHeader::fromBytes(data, size);
    if (!header_result.ok()) {
        return Result<DoeDataObject>(header_result.status());
    }
    const DoeHeader& header = header_result.value();

    if (header.length_dwords > limits.max_total_dwords) {
        return Result<DoeDataObject>(
            ErrorCode::LengthTooLarge,
            "declared length " + std::to_string(header.length_dwords) +
                " DWs exceeds policy limit " +
                std::to_string(limits.max_total_dwords) + " DWs");
    }

    const std::size_t total_bytes = header.totalBytes();
    if (size < total_bytes) {
        return Result<DoeDataObject>(
            ErrorCode::TruncatedObject,
            "header declares " + std::to_string(header.length_dwords) +
                " DWs (" + std::to_string(total_bytes) + " bytes) but only " +
                std::to_string(size) + " bytes are present");
    }
    if (size > total_bytes) {
        return Result<DoeDataObject>(
            ErrorCode::TrailingData,
            "buffer has " + std::to_string(size - total_bytes) +
                " trailing bytes beyond the declared DOE frame");
    }

    DoeDataObject object;
    object.header = header;
    object.payload.assign(data + 8, data + total_bytes);
    return object;
}

Result<DoeDataObject> parseFrame(const std::vector<std::uint8_t>& buffer,
                                 const PolicyLimits& limits) {
    return parseFrame(buffer.data(), buffer.size(), limits);
}

Result<std::vector<std::uint8_t>> encodeFrame(ProtocolId protocol,
                                              const std::uint8_t* payload,
                                              std::size_t payload_size) {
    if (payload_size > 0 && payload == nullptr) {
        return Result<std::vector<std::uint8_t>>(ErrorCode::InvalidArgument,
                                                 "null payload with non-zero size");
    }
    const std::size_t padded_size = (payload_size + 3U) & ~static_cast<std::size_t>(3U);
    const std::uint64_t total_dwords =
        static_cast<std::uint64_t>(spec::kHeaderDwords) +
        static_cast<std::uint64_t>(padded_size / 4U);
    if (total_dwords > spec::kMaxLengthDwords) {
        return Result<std::vector<std::uint8_t>>(
            ErrorCode::LengthTooLarge, "payload exceeds DOE 2^18-DW object limit");
    }

    DoeDataObject object;
    object.header.protocol = protocol;
    object.header.length_dwords = static_cast<std::uint32_t>(total_dwords);
    object.payload.resize(padded_size, 0);
    if (payload_size != 0) {
        std::copy(payload, payload + payload_size, object.payload.begin());
    }
    return object.encode();
}

Result<std::vector<std::uint8_t>> encodeFrame(
    ProtocolId protocol, const std::vector<std::uint8_t>& payload) {
    return encodeFrame(protocol, payload.data(), payload.size());
}

FrameDecoder::FrameDecoder() : FrameDecoder(PolicyLimits{}) {}

FrameDecoder::FrameDecoder(PolicyLimits limits) : limits_(limits) {
    reset();
    limits_ = limits;
}

void FrameDecoder::reset() {
    stage_ = Stage::Header0;
    error_ = Status::success();
    object_ = DoeDataObject{};
    byte_pending_.clear();
    dwords_seen_ = 0;
    expected_dwords_ = 0;
}

void FrameDecoder::fail(ErrorCode code, std::string message) {
    stage_ = Stage::Error;
    error_ = Status::failure(code, std::move(message));
}

bool FrameDecoder::consumeHeader1(std::uint32_t word1) {
    const std::uint32_t word0 = object_.header.headerWord0();
    Result<DoeHeader> header_result = DoeHeader::fromWords(word0, word1);
    if (!header_result.ok()) {
        fail(header_result.code(), header_result.message());
        return false;
    }
    object_.header = header_result.value();
    expected_dwords_ = object_.header.length_dwords;

    if (expected_dwords_ > limits_.max_total_dwords) {
        fail(ErrorCode::LengthTooLarge,
             "DOE length " + std::to_string(expected_dwords_) +
                 " DWs exceeds decoder policy limit " +
                 std::to_string(limits_.max_total_dwords) + " DWs");
        return false;
    }
    if (expected_dwords_ < spec::kMinLengthDwords) {
        fail(ErrorCode::LengthTooSmall,
             "DOE length below the 2-DW header minimum");
        return false;
    }
    object_.payload.reserve(object_.header.payloadBytes());

    if (dwords_seen_ >= expected_dwords_) {
        completeObject();
        return true;
    }
    stage_ = Stage::Body;
    return true;
}

void FrameDecoder::appendPayloadDword(std::uint32_t dword) {
    std::uint8_t bytes[4];
    storeLe32(bytes, dword);
    object_.payload.insert(object_.payload.end(), bytes, bytes + 4);
}

void FrameDecoder::completeObject() {
    if (object_.payload.size() != object_.header.payloadBytes()) {
        fail(ErrorCode::LengthMismatch,
             "reassembled payload size does not match declared length");
        return;
    }
    stage_ = Stage::Done;
}

bool FrameDecoder::pushDword(std::uint32_t dword, Status* error) {
    auto report = [&](bool result) {
        if (error != nullptr) {
            *error = result ? Status::success() : error_;
        }
        return result;
    };

    if (stage_ == Stage::Error) {
        if (error != nullptr) {
            *error = error_;
        }
        return false;
    }
    if (stage_ == Stage::Done) {
        fail(ErrorCode::PayloadOverflow,
             "DW written after the declared DOE object length was complete");
        if (error != nullptr) {
            *error = error_;
        }
        return false;
    }

    ++dwords_seen_;

    if (stage_ == Stage::Header0) {
        object_.header.protocol.vendor_id =
            static_cast<std::uint16_t>(dword & spec::kHeader1VendorMask);
        object_.header.protocol.type = static_cast<std::uint8_t>(
            (dword & spec::kHeader1TypeMask) >> spec::kHeader1TypeShift);
        stage_ = Stage::Header1;
        return report(true);
    }

    if (stage_ == Stage::Header1) {
        return report(consumeHeader1(dword));
    }

    // Stage::Body
    if (dwords_seen_ > expected_dwords_) {
        fail(ErrorCode::PayloadOverflow,
             "received more DWs than the header Length declares");
        if (error != nullptr) {
            *error = error_;
        }
        return false;
    }
    appendPayloadDword(dword);
    if (dwords_seen_ == expected_dwords_) {
        completeObject();
    }
    // The DW was accepted; completion is observed via finished(). A failure
    // here means completeObject() detected an invariant violation.
    if (stage_ == Stage::Error) {
        if (error != nullptr) {
            *error = error_;
        }
        return false;
    }
    return report(true);
}

bool FrameDecoder::pushBytes(const std::uint8_t* data, std::size_t size,
                            Status* error) {
    if (data == nullptr && size != 0) {
        fail(ErrorCode::InvalidArgument, "null byte stream");
        if (error != nullptr) {
            *error = error_;
        }
        return false;
    }
    byte_pending_.insert(byte_pending_.end(), data, data + size);

    std::size_t consumed = 0;
    while (byte_pending_.size() - consumed >= 4U) {
        const std::uint32_t dword = loadLe32(byte_pending_.data() + consumed);
        if (!pushDword(dword, error)) {
            return false;
        }
        consumed += 4U;
        if (stage_ == Stage::Done) {
            break;
        }
    }
    if (consumed != 0) {
        byte_pending_.erase(byte_pending_.begin(),
                            byte_pending_.begin() +
                                static_cast<std::ptrdiff_t>(consumed));
    }
    if (error != nullptr && stage_ != Stage::Error) {
        *error = Status::success();
    }
    return stage_ == Stage::Done || stage_ == Stage::Body ||
           stage_ == Stage::Header0 || stage_ == Stage::Header1;
}

DoeDataObject FrameDecoder::takeObject() {
    return std::move(object_);
}

} // namespace doe
