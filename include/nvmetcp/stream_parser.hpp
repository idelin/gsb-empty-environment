#pragma once

#include "nvmetcp/codec.hpp"
#include "nvmetcp/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nvmetcp {

struct ParserConfig {
    bool header_digest = false;
    bool data_digest = false;
    std::uint32_t max_pdu_length = 16U * 1024U * 1024U;
    std::uint8_t pdu_data_alignment = 4;
    LocalSide local_side = LocalSide::Host;
    bool generate_term_request = true;
};

struct ParseEvent {
    enum class Kind {
        Pdu,
        Error,
    };

    Kind kind = Kind::Pdu;
    ParsedPdu pdu;
    ProtocolError error;

    static ParseEvent from_pdu(ParsedPdu parsed) {
        ParseEvent event;
        event.kind = Kind::Pdu;
        event.pdu = std::move(parsed);
        return event;
    }

    static ParseEvent from_error(ProtocolError protocol_error) {
        ParseEvent event;
        event.kind = Kind::Error;
        event.error = std::move(protocol_error);
        return event;
    }
};

class StreamParser {
public:
    explicit StreamParser(ParserConfig config = ParserConfig{})
        : config_(config),
          alignment_(std::max<std::uint8_t>(4U, config.pdu_data_alignment)) {}

    void reset() {
        buffer_.clear();
        consumed_ = 0;
        failed_ = false;
        last_error_ = ProtocolError{};
    }

    void set_digests(bool header_digest, bool data_digest) {
        config_.header_digest = header_digest;
        config_.data_digest = data_digest;
    }

    bool failed() const noexcept { return failed_; }
    const ProtocolError& last_error() const noexcept { return last_error_; }
    std::size_t buffered_bytes() const noexcept {
        return buffer_.size() - consumed_;
    }

    std::vector<ParseEvent> feed(const std::uint8_t* data, std::size_t length) {
        std::vector<ParseEvent> events;
        if (failed_) {
            return events;
        }
        if (data == nullptr && length != 0U) {
            return events;
        }
        if (length != 0U) {
            buffer_.insert(buffer_.end(), data, data + length);
        }

        while (!failed_) {
            const std::size_t available = buffer_.size() - consumed_;
            if (available < kCommonHeaderSize) {
                break;
            }

            const std::uint8_t* raw = buffer_.data() + consumed_;
            const CommonHeader common = decode_common_header(raw);
            Layout layout;
            ProtocolError validation_error;
            if (!validate_header(common, layout, validation_error)) {
                events.push_back(fail(common, std::move(validation_error)));
                break;
            }

            if (available < common.pdu_length) {
                break;
            }

            ParsedPdu parsed;
            parsed.common = common;
            parsed.header.assign(raw, raw + common.header_length);
            parsed.has_header_digest = layout.has_header_digest;
            parsed.has_data_digest = layout.has_data_digest;
            parsed.padding_length = layout.padding_length;
            if (layout.data_length != 0U) {
                parsed.data.assign(
                    raw + common.pdu_data_offset,
                    raw + common.pdu_data_offset + layout.data_length);
            }

            if (layout.has_header_digest) {
                parsed.header_digest = detail::read_le32(
                    raw + common.header_length);
                const std::uint32_t actual =
                    crc32c(raw, common.header_length);
                if (actual != parsed.header_digest) {
                    events.push_back(fail(
                        common,
                        make_protocol_error(
                            FatalErrorStatus::HeaderDigestError,
                            common.header_length,
                            "header digest mismatch")));
                    break;
                }
            }

            if (is_data_type(common.type) &&
                detail::read_le32(parsed.header.data() + 16) !=
                    layout.data_length) {
                events.push_back(fail(
                    common,
                    make_protocol_error(
                        FatalErrorStatus::InvalidPduHeader, 16,
                        "PDU data length field does not match PLEN/PDO")));
                break;
            }

            if (layout.has_data_digest) {
                const std::size_t digest_offset =
                    static_cast<std::size_t>(common.pdu_data_offset) +
                    layout.data_length;
                parsed.data_digest = detail::read_le32(raw + digest_offset);
                const std::uint32_t actual =
                    crc32c(parsed.data.data(), parsed.data.size());
                if (actual != parsed.data_digest) {
                    events.push_back(fail(
                        common,
                        make_protocol_error(
                            FatalErrorStatus::InvalidDataDigest,
                            common.pdu_data_offset,
                            "data digest mismatch")));
                    break;
                }
            }

            events.push_back(ParseEvent::from_pdu(std::move(parsed)));
            consumed_ += common.pdu_length;
        }

        compact();
        return events;
    }

    std::vector<ParseEvent> feed(const std::vector<std::uint8_t>& bytes) {
        return feed(bytes.data(), bytes.size());
    }

    std::vector<ParseEvent> feed(const std::string_view bytes) {
        return feed(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                    bytes.size());
    }

private:
    struct Layout {
        bool has_header_digest = false;
        bool has_data_digest = false;
        std::uint32_t data_length = 0;
        std::uint32_t padding_length = 0;
    };

    static bool is_exact_header_length(PduType type,
                                       std::size_t length) noexcept {
        switch (type) {
        case PduType::IcReq:
        case PduType::IcResp:
            return length == kIcPduSize;
        case PduType::CapsuleCmd:
            return length == kCapsuleCmdHeaderSize;
        case PduType::CapsuleResp:
            return length == kCapsuleRespHeaderSize;
        case PduType::H2cData:
        case PduType::C2hData:
            return length == kDataHeaderSize;
        case PduType::R2t:
            return length == kR2tHeaderSize;
        case PduType::H2cTermReq:
        case PduType::C2hTermReq:
            return true;
        }
        return false;
    }

    static bool is_data_type(PduType type) noexcept {
        return type == PduType::H2cData || type == PduType::C2hData;
    }

    static bool is_ic_type(PduType type) noexcept {
        return type == PduType::IcReq || type == PduType::IcResp;
    }

    static bool is_no_data_type(PduType type) noexcept {
        return type == PduType::IcReq || type == PduType::IcResp ||
               type == PduType::CapsuleResp || type == PduType::R2t ||
               type == PduType::H2cTermReq ||
               type == PduType::C2hTermReq;
    }

    ProtocolError make_protocol_error(FatalErrorStatus status,
                                      std::uint16_t information,
                                      std::string message) const {
        ProtocolError error;
        error.status = status;
        error.information = information;
        error.message = std::move(message);
        return error;
    }

    bool validate_header(const CommonHeader& common,
                         Layout& layout,
                         ProtocolError& error) const {
        if (!is_known_pdu_type(common.type)) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader, 0,
                                        "unknown PDU type");
            return false;
        }

        std::uint8_t allowed_flags = 0;
        switch (common.type) {
        case PduType::IcReq:
        case PduType::IcResp:
            allowed_flags = 0;
            break;
        case PduType::H2cData:
            allowed_flags = static_cast<std::uint8_t>(
                kFlagHeaderDigest | kFlagDataDigest | kFlagLastPdu);
            break;
        case PduType::C2hData:
            allowed_flags = static_cast<std::uint8_t>(
                kFlagHeaderDigest | kFlagDataDigest | kFlagLastPdu |
                kFlagSuccess);
            break;
        case PduType::H2cTermReq:
        case PduType::C2hTermReq:
        case PduType::CapsuleCmd:
        case PduType::CapsuleResp:
        case PduType::R2t:
            allowed_flags =
                static_cast<std::uint8_t>(kFlagHeaderDigest |
                                          kFlagDataDigest);
            break;
        }
        if ((common.flags & static_cast<std::uint8_t>(~allowed_flags)) !=
            0U) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader,
                                        1, "reserved PDU flag is set");
            return false;
        }

        const std::size_t header_length = common.header_length;
        if (header_length < kCommonHeaderSize ||
            header_length > common.pdu_length ||
            !is_exact_header_length(common.type, header_length)) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader,
                                        2, "invalid PDU header length");
            return false;
        }

        if (common.type == PduType::H2cTermReq &&
            header_length < kH2cTermHeaderSize) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader,
                                        2, "short H2CTermReq header");
            return false;
        }
        if (common.type == PduType::C2hTermReq &&
            header_length < kC2hTermHeaderSize) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader,
                                        2, "short C2HTermReq header");
            return false;
        }
        if ((header_length % 4U) != 0U) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader,
                                        2, "PDU header is not dword aligned");
            return false;
        }

        if (common.pdu_length > config_.max_pdu_length ||
            common.pdu_length < kCommonHeaderSize) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader,
                                        4, "PDU length is out of range");
            return false;
        }

        if (alignment_ == 0U ||
            (alignment_ & static_cast<std::uint8_t>(alignment_ - 1U)) != 0U) {
            error = make_protocol_error(
                FatalErrorStatus::UnsupportedParameter, 3,
                "invalid PDU data alignment");
            return false;
        }

        // ICReq and ICResp are exchanged before digests are active.  For all
        // other PDU types the presence of digests is advertised in the flags
        // and may also be forced by the negotiated connection state.
        if (!is_ic_type(common.type)) {
            layout.has_header_digest =
                config_.header_digest ||
                (common.flags & kFlagHeaderDigest) != 0U;
            layout.has_data_digest =
                common.pdu_data_offset != 0U &&
                (config_.data_digest ||
                 (common.flags & kFlagDataDigest) != 0U);
        }

        if (is_no_data_type(common.type) &&
            common.pdu_data_offset != 0U) {
            error = make_protocol_error(FatalErrorStatus::DataOutOfRange, 3,
                                        "no-data PDU has a non-zero PDO");
            return false;
        }

        if ((common.flags & kFlagDataDigest) != 0U &&
            common.pdu_data_offset == 0U) {
            error = make_protocol_error(
                FatalErrorStatus::DataOutOfRange, 3,
                "data digest requested without PDU data");
            return false;
        }

        const std::uint32_t header_digest_length =
            layout.has_header_digest
                ? static_cast<std::uint32_t>(kDigestSize)
                : 0U;
        const std::uint32_t data_digest_length =
            layout.has_data_digest
                ? static_cast<std::uint32_t>(kDigestSize)
                : 0U;

        if (common.pdu_data_offset == 0U) {
            const std::uint64_t expected =
                static_cast<std::uint64_t>(header_length) +
                header_digest_length;
            if (expected != common.pdu_length) {
                error = make_protocol_error(
                    FatalErrorStatus::InvalidPduHeader, 4,
                    "PDU length does not match header layout");
                return false;
            }
            if (is_data_type(common.type)) {
                error = make_protocol_error(
                    FatalErrorStatus::DataOutOfRange, 3,
                    "data PDU has no PDU data offset");
                return false;
            }
            return true;
        }

        const std::uint32_t minimum_offset =
            static_cast<std::uint32_t>(header_length) +
            header_digest_length;
        if (common.pdu_data_offset < minimum_offset) {
            error = make_protocol_error(FatalErrorStatus::DataOutOfRange, 3,
                                        "PDO overlaps the PDU header");
            return false;
        }
        if ((common.pdu_data_offset % alignment_) != 0U) {
            error = make_protocol_error(FatalErrorStatus::DataOutOfRange, 3,
                                        "PDO is not aligned");
            return false;
        }
        if (common.pdu_data_offset > common.pdu_length ||
            static_cast<std::uint64_t>(common.pdu_data_offset) +
                    data_digest_length >
                common.pdu_length) {
            error = make_protocol_error(FatalErrorStatus::DataOutOfRange, 3,
                                        "PDO exceeds the PDU length");
            return false;
        }

        const std::uint64_t data_length_64 =
            static_cast<std::uint64_t>(common.pdu_length) -
            common.pdu_data_offset - data_digest_length;
        if (data_length_64 > std::numeric_limits<std::uint32_t>::max()) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader, 4,
                                        "PDU data length overflows");
            return false;
        }
        layout.data_length = static_cast<std::uint32_t>(data_length_64);
        layout.padding_length =
            static_cast<std::uint32_t>(common.pdu_data_offset) -
            minimum_offset;

        if (is_data_type(common.type) && layout.data_length == 0U) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader, 4,
                                        "data PDU contains no payload");
            return false;
        }
        if (!is_data_type(common.type) &&
            common.type != PduType::CapsuleCmd &&
            layout.data_length != 0U) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader, 4,
                                        "PDU type must not carry data");
            return false;
        }
        if (layout.data_length == 0U && data_digest_length != 0U) {
            error = make_protocol_error(FatalErrorStatus::InvalidPduHeader, 4,
                                        "data digest has no payload");
            return false;
        }
        return true;
    }

    ParseEvent fail(const CommonHeader& common,
                    ProtocolError error) {
        std::copy(buffer_.begin() +
                      static_cast<std::ptrdiff_t>(consumed_),
                  buffer_.begin() +
                      static_cast<std::ptrdiff_t>(consumed_ +
                                                  kCommonHeaderSize),
                  error.offending_header.begin());
        failed_ = true;
        last_error_ = error;
        if (config_.generate_term_request) {
            EncodingOptions options;
            options.header_digest = config_.header_digest;
            options.data_digest = config_.data_digest;
            options.pdu_data_alignment = alignment_;
            last_error_.term_request =
                encode_error_term_request(last_error_, config_.local_side,
                                          options);
        }
        (void)common;
        return ParseEvent::from_error(last_error_);
    }

    void compact() {
        if (consumed_ == 0U) {
            return;
        }
        if (consumed_ >= buffer_.size()) {
            buffer_.clear();
            consumed_ = 0;
            return;
        }
        if (consumed_ >= 65536U || buffer_.size() > consumed_ * 2U) {
            buffer_.erase(buffer_.begin(),
                          buffer_.begin() +
                              static_cast<std::ptrdiff_t>(consumed_));
            consumed_ = 0;
        }
    }

    ParserConfig config_;
    std::uint8_t alignment_ = 4;
    std::vector<std::uint8_t> buffer_;
    std::size_t consumed_ = 0;
    bool failed_ = false;
    ProtocolError last_error_;
};

} // namespace nvmetcp
