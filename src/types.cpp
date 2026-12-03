// SPDX-License-Identifier: MIT

#include "doe/types.hpp"

#include <cstdio>

namespace doe {

const char* toString(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "ok";
        case ErrorCode::NeedMoreData: return "need-more-data";
        case ErrorCode::TruncatedHeader: return "truncated-header";
        case ErrorCode::TruncatedObject: return "truncated-object";
        case ErrorCode::TrailingData: return "trailing-data";
        case ErrorCode::LengthTooSmall: return "length-too-small";
        case ErrorCode::LengthTooLarge: return "length-too-large";
        case ErrorCode::LengthMismatch: return "length-mismatch";
        case ErrorCode::PayloadOverflow: return "payload-overflow";
        case ErrorCode::BadFragmentSequence: return "bad-fragment-sequence";
        case ErrorCode::FragmentSizeInvalid: return "fragment-size-invalid";
        case ErrorCode::VendorNotAllowed: return "vendor-not-allowed";
        case ErrorCode::ProtocolNotAllowed: return "protocol-not-allowed";
        case ErrorCode::WhitelistEmpty: return "whitelist-empty";
        case ErrorCode::SessionNotFound: return "session-not-found";
        case ErrorCode::SessionBusy: return "session-busy";
        case ErrorCode::SessionClosed: return "session-closed";
        case ErrorCode::InvalidSessionState: return "invalid-session-state";
        case ErrorCode::MailboxBusy: return "mailbox-busy";
        case ErrorCode::MailboxError: return "mailbox-error";
        case ErrorCode::DataNotReady: return "data-not-ready";
        case ErrorCode::IoError: return "io-error";
        case ErrorCode::Aborted: return "aborted";
        case ErrorCode::InvalidArgument: return "invalid-argument";
        case ErrorCode::PolicyViolation: return "policy-violation";
        case ErrorCode::Internal: return "internal";
    }
    return "unknown";
}

std::string ProtocolId::str() const {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%04X:%02X",
                  static_cast<unsigned>(vendor_id),
                  static_cast<unsigned>(type));
    return std::string(buffer);
}

namespace {

void storeLe32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>(value & 0xFFU);
    out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

std::uint32_t loadLe32(const std::uint8_t* in) {
    return static_cast<std::uint32_t>(in[0]) |
           (static_cast<std::uint32_t>(in[1]) << 8) |
           (static_cast<std::uint32_t>(in[2]) << 16) |
           (static_cast<std::uint32_t>(in[3]) << 24);
}

} // namespace

std::uint32_t DoeHeader::headerWord0() const {
    return (static_cast<std::uint32_t>(protocol.vendor_id) &
            spec::kHeader1VendorMask) |
           ((static_cast<std::uint32_t>(protocol.type) <<
             spec::kHeader1TypeShift) &
            spec::kHeader1TypeMask);
}

std::uint32_t DoeHeader::headerWord1() const {
    // The maximum length 2^18 DWs is represented by the zero encoding,
    // matching the kernel's `if (length == PCI_DOE_MAX_LENGTH) length = 0`.
    if (length_dwords >= spec::kMaxLengthDwords) {
        return 0U;
    }
    return length_dwords & spec::kHeader2LengthMask;
}

std::array<std::uint8_t, 8> DoeHeader::encodeBytes() const {
    std::array<std::uint8_t, 8> bytes{};
    storeLe32(bytes.data(), headerWord0());
    storeLe32(bytes.data() + 4, headerWord1());
    return bytes;
}

Result<DoeHeader> DoeHeader::fromWords(std::uint32_t word0,
                                       std::uint32_t word1) {
    DoeHeader header;
    header.protocol.vendor_id =
        static_cast<std::uint16_t>(word0 & spec::kHeader1VendorMask);
    header.protocol.type = static_cast<std::uint8_t>(
        (word0 & spec::kHeader1TypeMask) >> spec::kHeader1TypeShift);

    const std::uint32_t raw_length = word1 & spec::kHeader2LengthMask;
    header.length_dwords =
        (raw_length == 0U) ? spec::kMaxLengthDwords : raw_length;

    if (header.length_dwords < spec::kMinLengthDwords) {
        return Result<DoeHeader>(
            ErrorCode::LengthTooSmall,
            "DOE header length field encodes " +
                std::to_string(header.length_dwords) +
                " DWs, minimum is 2 (header only)");
    }
    if (header.length_dwords > spec::kMaxLengthDwords) {
        return Result<DoeHeader>(ErrorCode::LengthTooLarge,
                                 "DOE header length exceeds spec maximum");
    }
    return header;
}

Result<DoeHeader> DoeHeader::fromBytes(const std::uint8_t* data,
                                        std::size_t size) {
    if (data == nullptr || size < 8U) {
        return Result<DoeHeader>(ErrorCode::TruncatedHeader,
                                 "DOE header requires 8 bytes (2 DWs)");
    }
    return fromWords(loadLe32(data), loadLe32(data + 4));
}

Result<std::vector<std::uint8_t>> DoeDataObject::encode() const {
    if (payload.size() % 4U != 0U) {
        return Result<std::vector<std::uint8_t>>(
            ErrorCode::InvalidArgument,
            "DOE payload must be DW aligned or padded before encoding");
    }
    const std::uint32_t payload_dwords =
        static_cast<std::uint32_t>(payload.size() / 4U);
    const std::uint64_t total_dwords =
        static_cast<std::uint64_t>(spec::kHeaderDwords) + payload_dwords;
    if (total_dwords > spec::kMaxLengthDwords) {
        return Result<std::vector<std::uint8_t>>(
            ErrorCode::LengthTooLarge,
            "encoded DOE object exceeds 2^18 DW spec limit");
    }

    DoeHeader effective = header;
    effective.length_dwords = static_cast<std::uint32_t>(total_dwords);

    std::vector<std::uint8_t> frame;
    frame.resize(static_cast<std::size_t>(effective.totalBytes()));
    const auto header_bytes = effective.encodeBytes();
    for (std::size_t i = 0; i < header_bytes.size(); ++i) {
        frame[i] = header_bytes[i];
    }
    for (std::size_t i = 0; i < payload.size(); ++i) {
        frame[8 + i] = payload[i];
    }
    return frame;
}

} // namespace doe
