#ifndef NVME_TCP_PDU_DECODER_HPP
#define NVME_TCP_PDU_DECODER_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace nvme_tcp {

// NVMe-oF/TCP 1.1 common PDU header:
//   0: PDU Type
//   1: Header Flags
//   2: Header Length (HLEN, excludes HDGST)
//   3: PDU Data Offset (PDO)
//   4: PDU Length (PLEN, little endian)
inline constexpr std::size_t kCommonHeaderSize = 8U;
inline constexpr std::size_t kDigestSize = 4U;
inline constexpr std::size_t kDataPduHeaderSize = 24U;
inline constexpr std::size_t kR2tPduHeaderSize = 24U;

inline constexpr std::uint8_t kFlagHdgst = 0x01U;
inline constexpr std::uint8_t kFlagDdgst = 0x02U;
inline constexpr std::uint8_t kFlagLast = 0x04U;
inline constexpr std::uint8_t kFlagSuccess = 0x08U;

enum class PduType : std::uint8_t {
    IcReq = 0x00,
    IcResp = 0x01,
    H2cTermReq = 0x02,
    C2hTermReq = 0x03,
    CapsuleCmd = 0x04,
    CapsuleRsp = 0x05,
    H2cData = 0x06,
    C2hData = 0x07,
    R2t = 0x09,
};

enum class ProtocolError : std::uint8_t {
    None = 0x00,
    InvalidArgument = 0x01,
    ReservedBitsSet = 0x02,
    ReservedFieldNonZero = 0x03,
    InvalidPduType = 0x04,
    InvalidHeaderLength = 0x05,
    PduLengthBelowHeader = 0x06,
    InvalidPduLength = 0x07,
    PduLengthExceedsLimit = 0x08,
    PdoMisaligned = 0x09,
    PdoBeforeHeader = 0x0A,
    PayloadLengthOutOfBounds = 0x0B,
    DataLengthLimitExceeded = 0x0C,
    HeaderDigestMismatch = 0x0D,
    DataDigestMismatch = 0x0E,
    DataOutOfRange = 0x0F,
    R2tSequenceError = 0x10,
    OverlappingData = 0x11,
    TransferAlreadyComplete = 0x12,
    UnknownCommand = 0x13,
    TransferLengthMismatch = 0x14,
    InternalStateError = 0x15,
    FatalState = 0x16,
};

enum class FatalErrorStatus : std::uint8_t {
    NoFatalStatus = 0x00,
    InvalidPduHeader = 0x01,
    PduSequenceError = 0x02,
    HeaderDigestError = 0x03,
    DataOutOfRange = 0x04,
    DataTransferLimitExceeded = 0x05,
    UnsupportedParameter = 0x06,
};

inline const char* to_string(PduType type) noexcept {
    switch (type) {
    case PduType::IcReq:
        return "ICReq";
    case PduType::IcResp:
        return "ICResp";
    case PduType::H2cTermReq:
        return "H2CTermReq";
    case PduType::C2hTermReq:
        return "C2HTermReq";
    case PduType::CapsuleCmd:
        return "CapsuleCmd";
    case PduType::CapsuleRsp:
        return "CapsuleRsp";
    case PduType::H2cData:
        return "H2CData";
    case PduType::C2hData:
        return "C2HData";
    case PduType::R2t:
        return "R2T";
    }
    return "Unknown";
}

inline const char* to_string(ProtocolError error) noexcept {
    switch (error) {
    case ProtocolError::None:
        return "None";
    case ProtocolError::InvalidArgument:
        return "InvalidArgument";
    case ProtocolError::ReservedBitsSet:
        return "ReservedBitsSet";
    case ProtocolError::ReservedFieldNonZero:
        return "ReservedFieldNonZero";
    case ProtocolError::InvalidPduType:
        return "InvalidPduType";
    case ProtocolError::InvalidHeaderLength:
        return "InvalidHeaderLength";
    case ProtocolError::PduLengthBelowHeader:
        return "PduLengthBelowHeader";
    case ProtocolError::InvalidPduLength:
        return "InvalidPduLength";
    case ProtocolError::PduLengthExceedsLimit:
        return "PduLengthExceedsLimit";
    case ProtocolError::PdoMisaligned:
        return "PdoMisaligned";
    case ProtocolError::PdoBeforeHeader:
        return "PdoBeforeHeader";
    case ProtocolError::PayloadLengthOutOfBounds:
        return "PayloadLengthOutOfBounds";
    case ProtocolError::DataLengthLimitExceeded:
        return "DataLengthLimitExceeded";
    case ProtocolError::HeaderDigestMismatch:
        return "HeaderDigestMismatch";
    case ProtocolError::DataDigestMismatch:
        return "DataDigestMismatch";
    case ProtocolError::DataOutOfRange:
        return "DataOutOfRange";
    case ProtocolError::R2tSequenceError:
        return "R2tSequenceError";
    case ProtocolError::OverlappingData:
        return "OverlappingData";
    case ProtocolError::TransferAlreadyComplete:
        return "TransferAlreadyComplete";
    case ProtocolError::UnknownCommand:
        return "UnknownCommand";
    case ProtocolError::TransferLengthMismatch:
        return "TransferLengthMismatch";
    case ProtocolError::InternalStateError:
        return "InternalStateError";
    case ProtocolError::FatalState:
        return "FatalState";
    }
    return "Unknown";
}

inline constexpr FatalErrorStatus fatal_error_status(ProtocolError error) noexcept {
    switch (error) {
    case ProtocolError::HeaderDigestMismatch:
        return FatalErrorStatus::HeaderDigestError;
    case ProtocolError::DataDigestMismatch:
        // NVMe/TCP has no dedicated Fatal Error Status value for DDGST
        // failures; ProtocolError retains the precise reason.
        return FatalErrorStatus::NoFatalStatus;
    case ProtocolError::DataOutOfRange:
        return FatalErrorStatus::DataOutOfRange;
    case ProtocolError::DataLengthLimitExceeded:
        return FatalErrorStatus::DataTransferLimitExceeded;
    case ProtocolError::UnknownCommand:
    case ProtocolError::R2tSequenceError:
    case ProtocolError::OverlappingData:
    case ProtocolError::TransferAlreadyComplete:
    case ProtocolError::TransferLengthMismatch:
    case ProtocolError::InternalStateError:
    case ProtocolError::FatalState:
        return FatalErrorStatus::PduSequenceError;
    default:
        return FatalErrorStatus::InvalidPduHeader;
    }
}

inline constexpr bool is_data_pdu(PduType type) noexcept {
    return type == PduType::H2cData || type == PduType::C2hData;
}

inline constexpr bool is_known_pdu_type(PduType type) noexcept {
    return type == PduType::IcReq || type == PduType::IcResp ||
           type == PduType::H2cTermReq || type == PduType::C2hTermReq ||
           type == PduType::CapsuleCmd || type == PduType::CapsuleRsp ||
           type == PduType::H2cData || type == PduType::C2hData ||
           type == PduType::R2t;
}

namespace detail {

constexpr std::array<std::uint32_t, 256U> make_crc32c_table() noexcept {
    std::array<std::uint32_t, 256U> table{};
    for (std::size_t index = 0U; index < table.size(); ++index) {
        std::uint32_t value = static_cast<std::uint32_t>(index);
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            value = (value & 1U) != 0U ? (0x82F63B78U ^ (value >> 1U))
                                      : (value >> 1U);
        }
        table[index] = value;
    }
    return table;
}

inline constexpr std::array<std::uint32_t, 256U> kCrc32cTable =
    make_crc32c_table();

inline constexpr std::uint32_t read_le32(const std::uint8_t* data) noexcept {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

inline constexpr std::uint16_t read_le16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

inline constexpr std::uint8_t allowed_flags(PduType type) noexcept {
    switch (type) {
    case PduType::H2cData:
        return static_cast<std::uint8_t>(kFlagHdgst | kFlagDdgst | kFlagLast);
    case PduType::C2hData:
        return static_cast<std::uint8_t>(kFlagHdgst | kFlagDdgst | kFlagLast |
                                         kFlagSuccess);
    case PduType::CapsuleCmd:
        return static_cast<std::uint8_t>(kFlagHdgst | kFlagDdgst);
    case PduType::CapsuleRsp:
        return static_cast<std::uint8_t>(kFlagHdgst | kFlagSuccess);
    case PduType::IcReq:
    case PduType::IcResp:
    case PduType::H2cTermReq:
    case PduType::C2hTermReq:
    case PduType::R2t:
        return kFlagHdgst;
    }
    return 0U;
}

} // namespace detail

class Crc32c {
public:
    Crc32c() noexcept = default;

    void reset() noexcept { state_ = 0xFFFFFFFFU; }

    void update(const void* data, std::size_t length) noexcept {
        if (length == 0U) {
            return;
        }
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        for (std::size_t index = 0U; index < length; ++index) {
            const auto table_index = static_cast<std::size_t>(
                (state_ ^ static_cast<std::uint32_t>(bytes[index])) & 0xFFU);
            state_ = detail::kCrc32cTable[table_index] ^ (state_ >> 8U);
        }
    }

    [[nodiscard]] std::uint32_t value() const noexcept {
        return state_ ^ 0xFFFFFFFFU;
    }

    [[nodiscard]] static std::uint32_t compute(const void* data,
                                               std::size_t length) noexcept {
        Crc32c crc;
        crc.update(data, length);
        return crc.value();
    }

private:
    std::uint32_t state_ = 0xFFFFFFFFU;
};

inline std::uint32_t crc32c(const void* data, std::size_t length) noexcept {
    return Crc32c::compute(data, length);
}

struct CommonHeader {
    PduType type = PduType::IcReq;
    std::uint8_t flags = 0U;
    std::uint8_t hlen = 0U;
    std::uint8_t pdo = 0U;
    std::uint32_t plen = 0U;

    [[nodiscard]] constexpr bool has_hdgst() const noexcept {
        return (flags & kFlagHdgst) != 0U;
    }
    [[nodiscard]] constexpr bool has_ddgst() const noexcept {
        return (flags & kFlagDdgst) != 0U;
    }
};

inline bool parse_common_header(const std::uint8_t* data, std::size_t size,
                                CommonHeader& header) noexcept {
    if (data == nullptr || size < kCommonHeaderSize) {
        return false;
    }
    header.type = static_cast<PduType>(data[0]);
    header.flags = data[1];
    header.hlen = data[2];
    header.pdo = data[3];
    header.plen = detail::read_le32(data + 4U);
    return true;
}

struct DecoderConfig {
    std::uint32_t max_pdu_length = 64U * 1024U * 1024U;
    std::uint32_t max_data_length = 16U * 1024U * 1024U;
};

struct PduInfo {
    PduType type = PduType::IcReq;
    std::uint8_t flags = 0U;
    std::uint8_t header_length = 0U;
    std::uint8_t pdu_data_offset = 0U;
    std::uint32_t pdu_length = 0U;
    bool has_header_digest = false;
    bool has_data_digest = false;
    std::uint32_t payload_offset = 0U;
    std::uint32_t payload_length = 0U;
    const std::uint8_t* payload = nullptr;

    std::uint16_t command_id = 0U;
    std::uint16_t transfer_tag = 0U;
    std::uint32_t data_offset = 0U;
    std::uint32_t data_length = 0U;
    std::uint32_t r2t_offset = 0U;
    std::uint32_t r2t_length = 0U;
};

struct DataChunk {
    std::uint16_t command_id = 0U;
    std::uint16_t transfer_tag = 0U;
    std::uint32_t data_offset = 0U;
    const std::uint8_t* data = nullptr;
    std::size_t length = 0U;
    bool last = false;
    bool success = false;
};

struct TransferStatus {
    std::uint16_t command_id = 0U;
    std::uint32_t total_bytes = 0U;
    std::uint64_t received_bytes = 0U;
    bool complete = false;
};

struct FeedResult {
    ProtocolError error = ProtocolError::None;
    bool fatal = false;
    std::size_t consumed = 0U;
    std::size_t pdus_completed = 0U;
    std::size_t data_bytes_committed = 0U;

    [[nodiscard]] bool ok() const noexcept {
        return error == ProtocolError::None;
    }
    explicit operator bool() const noexcept { return ok(); }
};

class EventSink {
public:
    virtual ~EventSink() = default;

    // Callbacks must not re-enter the owning Decoder.
    // The PDU has passed all structural and digest checks. Pointers in `info`
    // remain valid only for the duration of this call.
    virtual void on_pdu(const PduInfo& /*info*/) {}

    // Called only after header/data digests, transfer bounds, and overlap
    // checks have succeeded. This is the single commit point for payload data.
    virtual void on_data(const DataChunk& /*chunk*/) {}

    virtual void on_transfer_complete(const TransferStatus& /*status*/) {}
    virtual void on_fatal(const FeedResult& /*result*/) {}
};

class Decoder {
public:
    explicit Decoder(DecoderConfig config = DecoderConfig{},
                     EventSink* sink = nullptr) noexcept
        : config_(config), sink_(sink) {}

    void set_sink(EventSink* sink) noexcept { sink_ = sink; }

    [[nodiscard]] const DecoderConfig& config() const noexcept { return config_; }

    // Explicitly starts/restarts a transfer. `total_bytes` is the exact command
    // data length. Re-registering a completed command ID starts a new transfer.
    bool begin_transfer(std::uint16_t command_id, std::uint32_t total_bytes) {
        const auto found = transfers_.find(command_id);
        if (found != transfers_.end() && !found->second.complete) {
            return false;
        }

        Transfer transfer;
        transfer.total_bytes = total_bytes;
        if (found == transfers_.end()) {
            transfers_.emplace(command_id, std::move(transfer));
        } else {
            found->second = std::move(transfer);
        }

        if (total_bytes == 0U) {
            auto& current = transfers_.at(command_id);
            current.complete = true;
            if (sink_ != nullptr) {
                sink_->on_transfer_complete(make_status(command_id, current));
            }
        }
        return true;
    }

    bool abort_transfer(std::uint16_t command_id) {
        return transfers_.erase(command_id) != 0U;
    }

    [[nodiscard]] bool transfer_status(std::uint16_t command_id,
                                       TransferStatus& status) const noexcept {
        const auto found = transfers_.find(command_id);
        if (found == transfers_.end()) {
            return false;
        }
        status = make_status(command_id, found->second);
        return true;
    }

    [[nodiscard]] bool is_fatal() const noexcept { return fatal_; }
    [[nodiscard]] ProtocolError fatal_error() const noexcept {
        return fatal_error_;
    }
    [[nodiscard]] std::size_t buffered_bytes() const noexcept {
        return pdu_.size();
    }

    void reset() {
        fatal_ = false;
        fatal_error_ = ProtocolError::None;
        phase_ = Phase::CommonHeader;
        pdu_.clear();
        transfers_.clear();
        clear_pending();
        pdus_completed_ = 0U;
        data_committed_ = 0U;
    }

    [[nodiscard]] FeedResult feed(const std::uint8_t* data,
                                  std::size_t size) {
        const std::size_t pdus_before = pdus_completed_;
        const std::size_t bytes_before = data_committed_;

        if (fatal_) {
            FeedResult result;
            result.error = fatal_error_;
            result.fatal = true;
            return result;
        }
        if (data == nullptr && size != 0U) {
            FeedResult result;
            result.error = ProtocolError::InvalidArgument;
            result.fatal = false;
            return result;
        }

        auto failure = [&](ProtocolError error, std::size_t consumed) {
            FeedResult result;
            result.error = error;
            result.fatal = true;
            result.consumed = consumed;
            result.pdus_completed = pdus_completed_ - pdus_before;
            result.data_bytes_committed = data_committed_ - bytes_before;
            if (sink_ != nullptr) {
                sink_->on_fatal(result);
            }
            return result;
        };

        std::size_t offset = 0U;
        while (offset < size) {
            switch (phase_) {
            case Phase::CommonHeader: {
                offset = append_until(data, size, offset, kCommonHeaderSize);
                if (pdu_.size() != kCommonHeaderSize) {
                    break;
                }
                if (!begin_pdu()) {
                    return failure(fatal_error_, offset);
                }
                if (static_cast<std::size_t>(header_.hlen) ==
                    kCommonHeaderSize) {
                    if (!on_header_bytes_complete()) {
                        return failure(fatal_error_, offset);
                    }
                } else {
                    phase_ = Phase::HeaderBody;
                }
                break;
            }
            case Phase::HeaderBody: {
                const std::size_t target =
                    static_cast<std::size_t>(header_.hlen);
                const std::size_t before = pdu_.size();
                offset = append_until(data, size, offset, target);
                header_crc_.update(pdu_.data() + before,
                                   pdu_.size() - before);
                if (pdu_.size() != target) {
                    break;
                }
                if (!on_header_bytes_complete()) {
                    return failure(fatal_error_, offset);
                }
                break;
            }
            case Phase::HeaderDigest: {
                const std::size_t target =
                    static_cast<std::size_t>(header_.hlen) + kDigestSize;
                offset = append_until(data, size, offset, target);
                if (pdu_.size() != target) {
                    break;
                }
                const std::uint32_t received =
                    detail::read_le32(pdu_.data() + header_.hlen);
                if (received != header_crc_.value()) {
                    fail(ProtocolError::HeaderDigestMismatch);
                    return failure(fatal_error_, offset);
                }
                if (!after_header_validated()) {
                    return failure(fatal_error_, offset);
                }
                break;
            }
            case Phase::Padding: {
                const std::size_t target =
                    static_cast<std::size_t>(payload_offset_);
                offset = append_until(data, size, offset, target);
                if (pdu_.size() != target) {
                    break;
                }
                if (!start_payload_or_finish()) {
                    return failure(fatal_error_, offset);
                }
                break;
            }
            case Phase::Data: {
                const std::size_t target =
                    static_cast<std::size_t>(payload_offset_ + payload_length_);
                const std::size_t before = pdu_.size();
                offset = append_until(data, size, offset, target);
                data_crc_.update(pdu_.data() + before, pdu_.size() - before);
                if (pdu_.size() != target) {
                    break;
                }
                if (header_.has_ddgst()) {
                    phase_ = Phase::DataDigest;
                } else if (!finish_pdu()) {
                    return failure(fatal_error_, offset);
                }
                break;
            }
            case Phase::DataDigest: {
                const std::size_t target =
                    static_cast<std::size_t>(header_.plen);
                offset = append_until(data, size, offset, target);
                if (pdu_.size() != target) {
                    break;
                }
                const std::uint32_t received =
                    detail::read_le32(pdu_.data() + payload_offset_ +
                                      payload_length_);
                if (received != data_crc_.value()) {
                    fail(ProtocolError::DataDigestMismatch);
                    return failure(fatal_error_, offset);
                }
                if (!finish_pdu()) {
                    return failure(fatal_error_, offset);
                }
                break;
            }
            case Phase::Fatal:
                return failure(fatal_error_, offset);
            }
        }

        FeedResult result;
        result.consumed = offset;
        result.pdus_completed = pdus_completed_ - pdus_before;
        result.data_bytes_committed = data_committed_ - bytes_before;
        return result;
    }

    [[nodiscard]] FeedResult feed(const std::vector<std::uint8_t>& bytes) {
        return feed(bytes.data(), bytes.size());
    }

private:
    enum class Phase : std::uint8_t {
        CommonHeader,
        HeaderBody,
        HeaderDigest,
        Padding,
        Data,
        DataDigest,
        Fatal,
    };

    struct Range {
        std::uint32_t begin = 0U;
        std::uint32_t end = 0U;
    };

    struct Transfer {
        std::uint32_t total_bytes = 0U;
        std::uint64_t received_bytes = 0U;
        bool complete = false;
        std::vector<Range> received;
        std::vector<Range> requested;
        bool has_r2t = false;
        std::uint32_t last_r2t_end = 0U;
    };

    [[nodiscard]] static TransferStatus make_status(
        std::uint16_t command_id, const Transfer& transfer) noexcept {
        TransferStatus status;
        status.command_id = command_id;
        status.total_bytes = transfer.total_bytes;
        status.received_bytes = transfer.received_bytes;
        status.complete = transfer.complete;
        return status;
    }

    [[nodiscard]] std::size_t append_until(const std::uint8_t* data,
                                           std::size_t size,
                                           std::size_t offset,
                                           std::size_t target) {
        if (pdu_.size() >= target) {
            return offset;
        }
        const std::size_t available = size - offset;
        const std::size_t needed = target - pdu_.size();
        const std::size_t count = std::min(available, needed);
        pdu_.insert(pdu_.end(), data + offset, data + offset + count);
        return offset + count;
    }

    bool fail(ProtocolError error) noexcept {
        fatal_ = true;
        fatal_error_ = error;
        phase_ = Phase::Fatal;
        pdu_.clear();
        clear_pending();
        return false;
    }

    [[nodiscard]] bool begin_pdu() {
        CommonHeader parsed;
        if (!parse_common_header(pdu_.data(), pdu_.size(), parsed)) {
            return fail(ProtocolError::InternalStateError);
        }
        header_ = parsed;

        if (!is_known_pdu_type(header_.type)) {
            return fail(ProtocolError::InvalidPduType);
        }
        if (header_.hlen < kCommonHeaderSize) {
            return fail(ProtocolError::InvalidHeaderLength);
        }
        if (header_.plen < static_cast<std::uint32_t>(header_.hlen)) {
            return fail(ProtocolError::PduLengthBelowHeader);
        }
        if ((header_.flags & static_cast<std::uint8_t>(
                                   ~detail::allowed_flags(header_.type))) !=
            0U) {
            return fail(ProtocolError::ReservedBitsSet);
        }
        if (header_.plen > config_.max_pdu_length) {
            return fail(ProtocolError::PduLengthExceedsLimit);
        }
        if ((static_cast<std::uint32_t>(header_.pdo) & 3U) != 0U) {
            return fail(ProtocolError::PdoMisaligned);
        }

        const std::uint32_t hdgst =
            header_.has_hdgst() ? static_cast<std::uint32_t>(kDigestSize) : 0U;
        const std::uint32_t ddgst =
            header_.has_ddgst() ? static_cast<std::uint32_t>(kDigestSize) : 0U;
        const std::uint32_t header_end =
            static_cast<std::uint32_t>(header_.hlen) + hdgst;
        if (header_.plen < header_end + ddgst) {
            return fail(ProtocolError::InvalidPduLength);
        }

        const bool data_pdu = is_data_pdu(header_.type);
        const bool has_payload = header_.plen > header_end + ddgst;
        if (data_pdu || has_payload) {
            if (static_cast<std::uint32_t>(header_.pdo) < header_end) {
                return fail(ProtocolError::PdoBeforeHeader);
            }
            if (header_.plen <
                static_cast<std::uint32_t>(header_.pdo) + ddgst) {
                return fail(ProtocolError::PayloadLengthOutOfBounds);
            }
        }

        if (data_pdu) {
            if (header_.hlen < kDataPduHeaderSize) {
                return fail(ProtocolError::InvalidHeaderLength);
            }
            const std::uint32_t payload_length =
                header_.plen - static_cast<std::uint32_t>(header_.pdo) - ddgst;
            if (payload_length > config_.max_data_length) {
                return fail(ProtocolError::DataLengthLimitExceeded);
            }
        } else if (header_.type == PduType::R2t &&
                   header_.hlen < kR2tPduHeaderSize) {
            return fail(ProtocolError::InvalidHeaderLength);
        }

        const std::size_t before = pdu_.size();
        header_crc_.reset();
        header_crc_.update(pdu_.data(), before);
        return true;
    }

    [[nodiscard]] bool on_header_bytes_complete() {
        if (header_.has_hdgst()) {
            phase_ = Phase::HeaderDigest;
            return true;
        }
        return after_header_validated();
    }

    [[nodiscard]] bool after_header_validated() {
        const std::uint32_t hdgst =
            header_.has_hdgst() ? static_cast<std::uint32_t>(kDigestSize) : 0U;
        const std::uint32_t ddgst =
            header_.has_ddgst() ? static_cast<std::uint32_t>(kDigestSize) : 0U;
        const std::uint32_t header_end =
            static_cast<std::uint32_t>(header_.hlen) + hdgst;
        const bool data_pdu = is_data_pdu(header_.type);
        const bool has_payload = header_.plen > header_end + ddgst;

        payload_offset_ = 0U;
        payload_length_ = 0U;

        if (data_pdu || header_.type == PduType::R2t) {
            if (header_.hlen < kCommonHeaderSize + 16U) {
                return fail(ProtocolError::InvalidHeaderLength);
            }
            for (std::size_t index = 20U; index < 24U; ++index) {
                if (pdu_[index] != 0U) {
                    return fail(ProtocolError::ReservedFieldNonZero);
                }
            }
        }

        if (data_pdu) {
            const std::uint32_t payload_length =
                header_.plen - static_cast<std::uint32_t>(header_.pdo) - ddgst;
            const std::uint16_t command_id =
                detail::read_le16(pdu_.data() + 8U);
            const std::uint16_t transfer_tag =
                detail::read_le16(pdu_.data() + 10U);
            const std::uint32_t data_offset =
                detail::read_le32(pdu_.data() + 12U);
            const std::uint32_t data_length =
                detail::read_le32(pdu_.data() + 16U);

            if (data_length != payload_length) {
                return fail(ProtocolError::PayloadLengthOutOfBounds);
            }

            const auto found = transfers_.find(command_id);
            if (found == transfers_.end()) {
                return fail(ProtocolError::UnknownCommand);
            }
            const Transfer& transfer = found->second;
            if (transfer.complete) {
                return fail(ProtocolError::TransferAlreadyComplete);
            }

            const std::uint64_t end =
                static_cast<std::uint64_t>(data_offset) + payload_length;
            if (end > static_cast<std::uint64_t>(transfer.total_bytes)) {
                return fail(ProtocolError::DataOutOfRange);
            }
            if (payload_length != 0U) {
                if (overlaps(transfer.received, data_offset,
                             static_cast<std::uint32_t>(end))) {
                    return fail(ProtocolError::OverlappingData);
                }
                if (transfer.has_r2t &&
                    !covered_by(transfer.requested, data_offset,
                                static_cast<std::uint32_t>(end))) {
                    return fail(ProtocolError::DataOutOfRange);
                }
            }

            pending_data_ = true;
            pending_command_id_ = command_id;
            pending_transfer_tag_ = transfer_tag;
            pending_data_offset_ = data_offset;
            pending_data_length_ = payload_length;
            payload_offset_ = static_cast<std::uint32_t>(header_.pdo);
            payload_length_ = payload_length;
        } else if (header_.type == PduType::R2t) {
            const std::uint16_t command_id =
                detail::read_le16(pdu_.data() + 8U);
            const std::uint16_t transfer_tag =
                detail::read_le16(pdu_.data() + 10U);
            const std::uint32_t r2t_offset =
                detail::read_le32(pdu_.data() + 12U);
            const std::uint32_t r2t_length =
                detail::read_le32(pdu_.data() + 16U);

            const auto found = transfers_.find(command_id);
            if (found == transfers_.end()) {
                return fail(ProtocolError::UnknownCommand);
            }
            const Transfer& transfer = found->second;
            if (transfer.complete) {
                return fail(ProtocolError::TransferAlreadyComplete);
            }

            const std::uint64_t end =
                static_cast<std::uint64_t>(r2t_offset) + r2t_length;
            if (end > static_cast<std::uint64_t>(transfer.total_bytes)) {
                return fail(ProtocolError::DataOutOfRange);
            }
            if (transfer.has_r2t && r2t_offset < transfer.last_r2t_end) {
                return fail(ProtocolError::R2tSequenceError);
            }
            if (r2t_length != 0U &&
                overlaps(transfer.requested, r2t_offset,
                         static_cast<std::uint32_t>(end))) {
                return fail(ProtocolError::R2tSequenceError);
            }

            pending_r2t_ = true;
            pending_command_id_ = command_id;
            pending_transfer_tag_ = transfer_tag;
            pending_r2t_offset_ = r2t_offset;
            pending_r2t_length_ = r2t_length;
        } else if (has_payload) {
            payload_offset_ = static_cast<std::uint32_t>(header_.pdo);
            payload_length_ =
                header_.plen - static_cast<std::uint32_t>(header_.pdo) - ddgst;
            if (payload_length_ > config_.max_data_length) {
                return fail(ProtocolError::DataLengthLimitExceeded);
            }
        } else if (header_.has_ddgst()) {
            payload_offset_ =
                header_.plen - static_cast<std::uint32_t>(kDigestSize);
        }

        if (pdu_.size() < static_cast<std::size_t>(payload_offset_)) {
            phase_ = Phase::Padding;
            return true;
        }
        return start_payload_or_finish();
    }

    [[nodiscard]] bool start_payload_or_finish() {
        if (payload_length_ != 0U) {
            data_crc_.reset();
            phase_ = Phase::Data;
            return true;
        }
        if (header_.has_ddgst()) {
            data_crc_.reset();
            phase_ = Phase::DataDigest;
            return true;
        }
        return finish_pdu();
    }

    [[nodiscard]] bool finish_pdu() {
        if (pdu_.size() != static_cast<std::size_t>(header_.plen)) {
            return fail(ProtocolError::InternalStateError);
        }

        PduInfo info;
        info.type = header_.type;
        info.flags = header_.flags;
        info.header_length = header_.hlen;
        info.pdu_data_offset = header_.pdo;
        info.pdu_length = header_.plen;
        info.has_header_digest = header_.has_hdgst();
        info.has_data_digest = header_.has_ddgst();
        info.payload_offset = payload_offset_;
        info.payload_length = payload_length_;
        if (payload_length_ != 0U) {
            info.payload = pdu_.data() + payload_offset_;
        }
        if (pending_data_ || pending_r2t_) {
            info.command_id = pending_command_id_;
            info.transfer_tag = pending_transfer_tag_;
        }
        if (pending_data_) {
            info.data_offset = pending_data_offset_;
            info.data_length = pending_data_length_;
        }
        if (pending_r2t_) {
            info.r2t_offset = pending_r2t_offset_;
            info.r2t_length = pending_r2t_length_;
        }

        if (pending_r2t_) {
            auto found = transfers_.find(pending_command_id_);
            if (found == transfers_.end() || found->second.complete) {
                return fail(ProtocolError::UnknownCommand);
            }
            Transfer& transfer = found->second;
            if (pending_r2t_length_ != 0U) {
                transfer.requested.push_back(
                    Range{pending_r2t_offset_,
                          pending_r2t_offset_ + pending_r2t_length_});
            }
            transfer.has_r2t = true;
            transfer.last_r2t_end =
                pending_r2t_offset_ + pending_r2t_length_;
            if (sink_ != nullptr) {
                sink_->on_pdu(info);
            }
        } else if (pending_data_) {
            DataChunk chunk;
            chunk.command_id = pending_command_id_;
            chunk.transfer_tag = pending_transfer_tag_;
            chunk.data_offset = pending_data_offset_;
            chunk.length = pending_data_length_;
            chunk.last = (header_.flags & kFlagLast) != 0U;
            chunk.success = (header_.flags & kFlagSuccess) != 0U;
            if (chunk.length != 0U) {
                chunk.data = pdu_.data() + payload_offset_;
            }

            if (sink_ != nullptr) {
                sink_->on_pdu(info);
                sink_->on_data(chunk);
            }

            auto found = transfers_.find(pending_command_id_);
            if (found == transfers_.end()) {
                return fail(ProtocolError::UnknownCommand);
            }
            Transfer& transfer = found->second;
            if (pending_data_length_ != 0U) {
                transfer.received.push_back(
                    Range{pending_data_offset_,
                          pending_data_offset_ + pending_data_length_});
                std::sort(transfer.received.begin(), transfer.received.end(),
                          [](const Range& left, const Range& right) {
                              return left.begin < right.begin;
                          });
            }
            transfer.received_bytes += pending_data_length_;
            data_committed_ += pending_data_length_;

            if (transfer.received_bytes ==
                static_cast<std::uint64_t>(transfer.total_bytes)) {
                if (!covers_all(transfer.received, transfer.total_bytes)) {
                    return fail(ProtocolError::TransferLengthMismatch);
                }
                transfer.complete = true;
                if (sink_ != nullptr) {
                    sink_->on_transfer_complete(
                        make_status(pending_command_id_, transfer));
                }
            }
        } else if (sink_ != nullptr) {
            sink_->on_pdu(info);
        }

        ++pdus_completed_;
        pdu_.clear();
        clear_pending();
        phase_ = Phase::CommonHeader;
        return true;
    }

    void clear_pending() noexcept {
        pending_data_ = false;
        pending_r2t_ = false;
        pending_command_id_ = 0U;
        pending_transfer_tag_ = 0U;
        pending_data_offset_ = 0U;
        pending_data_length_ = 0U;
        pending_r2t_offset_ = 0U;
        pending_r2t_length_ = 0U;
        payload_offset_ = 0U;
        payload_length_ = 0U;
    }

    [[nodiscard]] static bool overlaps(const std::vector<Range>& ranges,
                                       std::uint32_t begin,
                                       std::uint32_t end) noexcept {
        for (const Range& range : ranges) {
            if (begin < range.end && range.begin < end) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] static bool covered_by(const std::vector<Range>& ranges,
                                         std::uint32_t begin,
                                         std::uint32_t end) noexcept {
        std::uint32_t cursor = begin;
        for (const Range& range : ranges) {
            if (range.end <= cursor) {
                continue;
            }
            if (range.begin > cursor) {
                return false;
            }
            cursor = range.end;
            if (cursor >= end) {
                return true;
            }
        }
        return cursor >= end;
    }

    [[nodiscard]] static bool covers_all(const std::vector<Range>& ranges,
                                         std::uint32_t total) noexcept {
        if (total == 0U) {
            return true;
        }
        std::uint32_t cursor = 0U;
        for (const Range& range : ranges) {
            if (range.begin > cursor) {
                return false;
            }
            if (range.end > cursor) {
                cursor = range.end;
            }
            if (cursor >= total) {
                return true;
            }
        }
        return cursor >= total;
    }

    DecoderConfig config_{};
    EventSink* sink_ = nullptr;

    Phase phase_ = Phase::CommonHeader;
    bool fatal_ = false;
    ProtocolError fatal_error_ = ProtocolError::None;

    std::vector<std::uint8_t> pdu_;
    CommonHeader header_{};
    Crc32c header_crc_;
    Crc32c data_crc_;

    std::uint32_t payload_offset_ = 0U;
    std::uint32_t payload_length_ = 0U;

    bool pending_data_ = false;
    bool pending_r2t_ = false;
    std::uint16_t pending_command_id_ = 0U;
    std::uint16_t pending_transfer_tag_ = 0U;
    std::uint32_t pending_data_offset_ = 0U;
    std::uint32_t pending_data_length_ = 0U;
    std::uint32_t pending_r2t_offset_ = 0U;
    std::uint32_t pending_r2t_length_ = 0U;

    std::map<std::uint16_t, Transfer> transfers_;
    std::size_t pdus_completed_ = 0U;
    std::size_t data_committed_ = 0U;
};

} // namespace nvme_tcp

#endif // NVME_TCP_PDU_DECODER_HPP
