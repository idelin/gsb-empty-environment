#include "sdls/secure_frame.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace sdls {
namespace {

void wipeOutput(std::vector<std::uint8_t>& output) noexcept {
    if (!output.empty()) {
        secureZero(output.data(), output.size());
    }
    output.clear();
}

void zeroOutput(std::vector<std::uint8_t>& output, std::size_t size) {
    output.assign(size, 0);
    if (!output.empty()) {
        secureZero(output.data(), output.size());
    }
}

std::uint16_t readU16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8U) |
                                      static_cast<std::uint16_t>(data[1]));
}

std::uint64_t readU64(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(data[i]);
    }
    return value;
}

void writeU16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 8U);
    data[1] = static_cast<std::uint8_t>(value);
}

void writeU64(std::uint8_t* data, std::uint64_t value) noexcept {
    for (std::size_t i = 0; i < 8; ++i) {
        data[7 - i] = static_cast<std::uint8_t>(value >> (8U * i));
    }
}

bool isChannelAllowed(const std::vector<ChannelId>& channels, const PrimaryHeader& header) noexcept {
    for (const ChannelId& channel : channels) {
        if (channel.spacecraft_id == header.spacecraft_id &&
            channel.virtual_channel_id == header.virtual_channel_id) {
            return true;
        }
    }
    return false;
}

} // namespace

struct SecurityEngine::SaRecord {
    SaConfig config;
    Aes128Key key{};
    bool key_present = false;
    SaState state = SaState::Unkeyed;

    bool tx_has_sent = false;
    std::uint64_t tx_highest_sequence = 0;

    bool rx_initialized = false;
    std::uint64_t rx_highest_sequence = 0;
    std::bitset<kMaxReplayWindowWidth> rx_bitmap{};

    ~SaRecord() {
        secureZero(key.data(), key.size());
    }

    void eraseKey() noexcept {
        secureZero(key.data(), key.size());
        key_present = false;
    }
};

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
    case ErrorCode::Ok:
        return "Ok";
    case ErrorCode::InvalidArgument:
        return "InvalidArgument";
    case ErrorCode::InvalidPrimaryHeader:
        return "InvalidPrimaryHeader";
    case ErrorCode::TruncatedFrame:
        return "TruncatedFrame";
    case ErrorCode::FrameLengthMismatch:
        return "FrameLengthMismatch";
    case ErrorCode::FrameTooLarge:
        return "FrameTooLarge";
    case ErrorCode::UnknownSpi:
        return "UnknownSpi";
    case ErrorCode::SaAlreadyExists:
        return "SaAlreadyExists";
    case ErrorCode::SaNotFound:
        return "SaNotFound";
    case ErrorCode::SaNotOperational:
        return "SaNotOperational";
    case ErrorCode::InvalidStateTransition:
        return "InvalidStateTransition";
    case ErrorCode::SecurityModeMismatch:
        return "SecurityModeMismatch";
    case ErrorCode::UnauthenticatedModeForbidden:
        return "UnauthenticatedModeForbidden";
    case ErrorCode::ScidMismatch:
        return "ScidMismatch";
    case ErrorCode::VcidMismatch:
        return "VcidMismatch";
    case ErrorCode::ReplayExpired:
        return "ReplayExpired";
    case ErrorCode::ReplayDuplicate:
        return "ReplayDuplicate";
    case ErrorCode::SequenceExhausted:
        return "SequenceExhausted";
    case ErrorCode::SequenceReuse:
        return "SequenceReuse";
    case ErrorCode::AuthenticationFailed:
        return "AuthenticationFailed";
    case ErrorCode::CryptoFailure:
        return "CryptoFailure";
    case ErrorCode::InternalError:
        return "InternalError";
    }
    return "UnknownError";
}

Status Status::success() {
    return Status{};
}

Status Status::failure(ErrorCode code, std::string message, std::size_t offset) {
    Status status;
    status.code = code;
    status.message = std::move(message);
    status.offset = offset;
    return status;
}

Status FrameCodec::validatePrimaryHeader(const PrimaryHeader& header) {
    if (header.version > 3U) {
        return Status::failure(ErrorCode::InvalidPrimaryHeader,
                               "primary header version must fit in two bits", 0);
    }
    if (header.spacecraft_id > 0x03FFU) {
        return Status::failure(ErrorCode::InvalidPrimaryHeader,
                               "spacecraft ID must fit in ten bits", 0);
    }
    if (header.virtual_channel_id > 7U) {
        return Status::failure(ErrorCode::InvalidPrimaryHeader,
                               "virtual channel ID must fit in three bits", 0);
    }
    if (header.operational_control > 1U) {
        return Status::failure(ErrorCode::InvalidPrimaryHeader,
                               "operational control flag must fit in one bit", 0);
    }
    return Status::success();
}

std::array<std::uint8_t, kPrimaryHeaderSize> FrameCodec::serializePrimaryHeader(
    const PrimaryHeader& header) {
    std::array<std::uint8_t, kPrimaryHeaderSize> bytes{};
    const std::uint32_t first_word_value =
        (static_cast<std::uint32_t>(header.version & 0x03U) << 14U) |
        (static_cast<std::uint32_t>(header.spacecraft_id & 0x03FFU) << 4U) |
        (static_cast<std::uint32_t>(header.virtual_channel_id & 0x07U) << 1U) |
        static_cast<std::uint32_t>(header.operational_control & 0x01U);
    const std::uint16_t first_word = static_cast<std::uint16_t>(first_word_value);
    writeU16(bytes.data(), first_word);
    bytes[2] = header.master_channel_frame_count;
    bytes[3] = header.virtual_channel_frame_count;
    writeU16(bytes.data() + 4, header.frame_length);
    writeU16(bytes.data() + 6, header.idle_bits);
    return bytes;
}

std::array<std::uint8_t, kPrimaryHeaderSize> FrameCodec::serializeAadPrimaryHeader(
    const PrimaryHeader& header) {
    auto bytes = serializePrimaryHeader(header);
    bytes[2] = 0;
    bytes[3] = 0;
    bytes[6] = 0;
    bytes[7] = 0;
    return bytes;
}

Result<PrimaryHeader> FrameCodec::parsePrimaryHeader(const std::uint8_t* bytes,
                                                     std::size_t size) {
    if (bytes == nullptr || size < kPrimaryHeaderSize) {
        return Result<PrimaryHeader>::failure(
            ErrorCode::TruncatedFrame,
            "buffer is shorter than the primary header",
            bytes == nullptr ? 0 : size);
    }
    const std::uint16_t first_word = readU16(bytes);
    PrimaryHeader header;
    header.version = static_cast<std::uint8_t>((first_word >> 14U) & 0x03U);
    header.spacecraft_id = static_cast<std::uint16_t>((first_word >> 4U) & 0x03FFU);
    header.virtual_channel_id = static_cast<std::uint8_t>((first_word >> 1U) & 0x07U);
    header.operational_control = static_cast<std::uint8_t>(first_word & 0x01U);
    header.master_channel_frame_count = bytes[2];
    header.virtual_channel_frame_count = bytes[3];
    header.frame_length = readU16(bytes + 4);
    header.idle_bits = readU16(bytes + 6);
    return Result<PrimaryHeader>::success(header);
}

std::size_t FrameCodec::securityHeaderSize(SecurityMode mode) noexcept {
    switch (mode) {
    case SecurityMode::Authentication:
        return kAuthenticationSecurityHeaderSize;
    case SecurityMode::AuthenticatedEncryption:
        return kAeadSecurityHeaderSize;
    case SecurityMode::EncryptionOnly:
        return 0;
    }
    return 0;
}

Result<SecurityHeader> FrameCodec::parseSecurityHeader(const std::uint8_t* bytes,
                                                       std::size_t size,
                                                       SecurityMode mode) {
    const std::size_t expected = securityHeaderSize(mode);
    if (expected == 0) {
        if (mode == SecurityMode::EncryptionOnly) {
            return Result<SecurityHeader>::failure(
                ErrorCode::UnauthenticatedModeForbidden,
                "encryption-only service has no authenticated wire format");
        }
        return Result<SecurityHeader>::failure(
            ErrorCode::SecurityModeMismatch, "unknown security mode");
    }
    if (bytes == nullptr || size < expected) {
        return Result<SecurityHeader>::failure(
            ErrorCode::TruncatedFrame,
            "buffer is shorter than the security header",
            bytes == nullptr ? 0 : size);
    }

    SecurityHeader header;
    header.spi = readU16(bytes);
    if (mode == SecurityMode::Authentication) {
        header.sequence_number = readU64(bytes + kSpiSize);
    } else {
        std::memcpy(header.iv.data(), bytes + kSpiSize, kGcmIvSize);
        header.sequence_number = readU64(header.iv.data() + 4);
    }
    return Result<SecurityHeader>::success(header);
}

std::vector<std::uint8_t> FrameCodec::serializeSecurityHeader(const SecurityHeader& header,
                                                             SecurityMode mode) {
    std::vector<std::uint8_t> bytes(securityHeaderSize(mode), 0);
    if (bytes.empty()) {
        return bytes;
    }
    writeU16(bytes.data(), header.spi);
    if (mode == SecurityMode::Authentication) {
        writeU64(bytes.data() + kSpiSize, header.sequence_number);
    } else {
        std::memcpy(bytes.data() + kSpiSize, header.iv.data(), kGcmIvSize);
    }
    return bytes;
}

std::uint64_t FrameCodec::replaySequenceNumber(const SecurityHeader& header,
                                               SecurityMode mode) noexcept {
    (void)mode;
    return header.sequence_number;
}

std::vector<std::uint8_t> FrameCodec::buildAad(const PrimaryHeader& header,
                                               const SecurityHeader& security,
                                               SecurityMode mode) {
    const auto primary = serializeAadPrimaryHeader(header);
    const auto security_bytes = serializeSecurityHeader(security, mode);
    std::vector<std::uint8_t> aad;
    aad.reserve(primary.size() + security_bytes.size());
    aad.insert(aad.end(), primary.begin(), primary.end());
    aad.insert(aad.end(), security_bytes.begin(), security_bytes.end());
    return aad;
}

Result<TransferFrame> FrameCodec::parse(const std::vector<std::uint8_t>& frame,
                                       SecurityMode mode) {
    if (mode == SecurityMode::EncryptionOnly) {
        return Result<TransferFrame>::failure(
            ErrorCode::UnauthenticatedModeForbidden,
            "encryption-only service is prohibited");
    }
    if (mode != SecurityMode::Authentication &&
        mode != SecurityMode::AuthenticatedEncryption) {
        return Result<TransferFrame>::failure(
            ErrorCode::SecurityModeMismatch, "unknown security mode");
    }
    if (frame.size() > std::numeric_limits<std::uint16_t>::max()) {
        return Result<TransferFrame>::failure(
            ErrorCode::FrameTooLarge,
            "frame exceeds the 16-bit frame length field",
            4);
    }
    const std::size_t security_size = securityHeaderSize(mode);
    const std::size_t minimum_size =
        kPrimaryHeaderSize + security_size + kSecurityTrailerSize;
    if (frame.size() < minimum_size) {
        return Result<TransferFrame>::failure(
            ErrorCode::TruncatedFrame,
            "frame is shorter than primary header plus security header plus trailer",
            frame.size());
    }

    auto primary_result = parsePrimaryHeader(frame.data(), frame.size());
    if (!primary_result.ok()) {
        return Result<TransferFrame>::failure(primary_result.status);
    }
    const PrimaryHeader primary = *primary_result;
    if (primary.frame_length < minimum_size) {
        return Result<TransferFrame>::failure(
            ErrorCode::FrameLengthMismatch,
            "declared frame length is shorter than mandatory frame overhead",
            4);
    }
    if (primary.frame_length > frame.size()) {
        return Result<TransferFrame>::failure(
            ErrorCode::TruncatedFrame,
            "declared frame length exceeds supplied frame bytes",
            4);
    }
    if (primary.frame_length < frame.size()) {
        return Result<TransferFrame>::failure(
            ErrorCode::FrameLengthMismatch,
            "declared frame length is shorter than supplied frame bytes",
            4);
    }
    auto security_result =
        parseSecurityHeader(frame.data() + kPrimaryHeaderSize, security_size, mode);
    if (!security_result.ok()) {
        return Result<TransferFrame>::failure(security_result.status);
    }

    TransferFrame result;
    result.mode = mode;
    result.header = primary;
    result.security = *security_result;
    const std::size_t payload_offset = kPrimaryHeaderSize + security_size;
    const std::size_t payload_size =
        frame.size() - payload_offset - kSecurityTrailerSize;
    result.payload.assign(frame.begin() + static_cast<std::ptrdiff_t>(payload_offset),
                          frame.begin() + static_cast<std::ptrdiff_t>(payload_offset + payload_size));
    std::memcpy(result.tag.data(),
                frame.data() + payload_offset + payload_size,
                kSecurityTrailerSize);
    return Result<TransferFrame>::success(std::move(result));
}

Result<std::vector<std::uint8_t>> FrameCodec::assemble(
    PrimaryHeader header,
    const SecurityHeader& security,
    SecurityMode mode,
    const std::vector<std::uint8_t>& payload,
    const AuthTag& tag) {
    if (mode == SecurityMode::EncryptionOnly) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::UnauthenticatedModeForbidden,
            "encryption-only service is prohibited");
    }
    if (mode != SecurityMode::Authentication &&
        mode != SecurityMode::AuthenticatedEncryption) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::SecurityModeMismatch, "unknown security mode");
    }
    const std::size_t security_size = securityHeaderSize(mode);
    const std::size_t overhead =
        kPrimaryHeaderSize + security_size + kSecurityTrailerSize;
    if (payload.size() >
        static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max()) - overhead) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::FrameTooLarge,
            "assembled frame exceeds the 16-bit frame length field", 4);
    }
    const std::size_t total_size = overhead + payload.size();
    header.frame_length = static_cast<std::uint16_t>(total_size);
    const Status header_status = validatePrimaryHeader(header);
    if (!header_status.ok()) {
        return Result<std::vector<std::uint8_t>>::failure(header_status);
    }
    if (security_size == 0) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::SecurityModeMismatch, "unsupported security mode");
    }

    std::vector<std::uint8_t> frame;
    frame.reserve(total_size);
    const auto primary_bytes = serializePrimaryHeader(header);
    frame.insert(frame.end(), primary_bytes.begin(), primary_bytes.end());
    const auto security_bytes = serializeSecurityHeader(security, mode);
    if (security_bytes.size() != security_size) {
        return Result<std::vector<std::uint8_t>>::failure(
            ErrorCode::InternalError, "security header serialization length mismatch");
    }
    frame.insert(frame.end(), security_bytes.begin(), security_bytes.end());
    frame.insert(frame.end(), payload.begin(), payload.end());
    frame.insert(frame.end(), tag.begin(), tag.end());
    return Result<std::vector<std::uint8_t>>::success(std::move(frame));
}

SecurityEngine::SecurityEngine() = default;

SecurityEngine::~SecurityEngine() = default;

Status SecurityEngine::createSa(const SaConfig& config) {
    if (sa_table_.find(config.spi) != sa_table_.end()) {
        return Status::failure(ErrorCode::SaAlreadyExists, "SPI already exists");
    }
    if (config.mode == SecurityMode::EncryptionOnly) {
        return Status::failure(
            ErrorCode::UnauthenticatedModeForbidden,
            "pure encryption without authentication is prohibited by default");
    }
    if (config.mode != SecurityMode::Authentication &&
        config.mode != SecurityMode::AuthenticatedEncryption) {
        return Status::failure(ErrorCode::SecurityModeMismatch, "unsupported security mode");
    }
    if (config.allowed_channels.empty()) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "an SA must bind at least one (SCID, VCID) pair");
    }
    for (const ChannelId& channel : config.allowed_channels) {
        if (channel.spacecraft_id > 0x03FFU || channel.virtual_channel_id > 7U) {
            return Status::failure(ErrorCode::InvalidArgument,
                                   "channel binding exceeds header field width");
        }
    }
    if (config.replay_window_width == 0 ||
        config.replay_window_width > kMaxReplayWindowWidth) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "replay window width must be in [1, 1024]");
    }
    if (config.max_frame_count == 0) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "maximum frame count must be non-zero");
    }

    auto record = std::make_unique<SaRecord>();
    record->config = config;
    record->state = SaState::Unkeyed;
    sa_table_.emplace(config.spi, std::move(record));
    return Status::success();
}

Status SecurityEngine::installKey(std::uint16_t spi, const Aes128Key& key) {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        return Status::failure(ErrorCode::SaNotFound, "SPI is not present");
    }
    SaRecord& record = *iterator->second;
    if (record.state != SaState::Unkeyed) {
        return Status::failure(ErrorCode::InvalidStateTransition,
                               "key installation is only valid from Unkeyed");
    }
    std::memcpy(record.key.data(), key.data(), key.size());
    record.key_present = true;
    record.state = SaState::Keyed;
    return Status::success();
}

Status SecurityEngine::activate(std::uint16_t spi) {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        return Status::failure(ErrorCode::SaNotFound, "SPI is not present");
    }
    SaRecord& record = *iterator->second;
    if (record.state != SaState::Keyed) {
        return Status::failure(ErrorCode::InvalidStateTransition,
                               "activation is only valid from Keyed");
    }
    record.state = SaState::Operational;
    return Status::success();
}

Status SecurityEngine::expire(std::uint16_t spi) {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        return Status::failure(ErrorCode::SaNotFound, "SPI is not present");
    }
    SaRecord& record = *iterator->second;
    record.eraseKey();
    record.state = SaState::Expired;
    record.rx_initialized = false;
    record.rx_highest_sequence = 0;
    record.rx_bitmap.reset();
    return Status::success();
}

Status SecurityEngine::deleteSa(std::uint16_t spi) {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        return Status::failure(ErrorCode::SaNotFound, "SPI is not present");
    }
    iterator->second->eraseKey();
    sa_table_.erase(iterator);
    return Status::success();
}

Status SecurityEngine::rekey(std::uint16_t old_spi,
                             std::uint16_t new_spi,
                             const Aes128Key& new_key,
                             bool activate_new_sa) {
    const auto old_iterator = sa_table_.find(old_spi);
    if (old_iterator == sa_table_.end()) {
        return Status::failure(ErrorCode::SaNotFound, "old SPI is not present");
    }
    if (old_spi == new_spi) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "rekey requires a distinct new SPI");
    }
    if (sa_table_.find(new_spi) != sa_table_.end()) {
        return Status::failure(ErrorCode::SaAlreadyExists, "new SPI already exists");
    }
    const SaRecord& old_record = *old_iterator->second;
    if (old_record.state != SaState::Keyed &&
        old_record.state != SaState::Operational) {
        return Status::failure(ErrorCode::InvalidStateTransition,
                               "only a Keyed or Operational SA can be rekeyed");
    }
    if (constantTimeEqual(old_record.key.data(), new_key.data(), new_key.size())) {
        return Status::failure(
            ErrorCode::InvalidArgument,
            "rekey requires fresh key material to avoid IV reuse under the old key");
    }

    SaConfig new_config = old_record.config;
    new_config.spi = new_spi;
    Status status = createSa(new_config);
    if (!status.ok()) {
        return status;
    }
    status = installKey(new_spi, new_key);
    if (!status.ok()) {
        deleteSa(new_spi);
        return status;
    }

    SaRecord& new_record = *sa_table_.at(new_spi);
    new_record.tx_has_sent = old_record.tx_has_sent;
    new_record.tx_highest_sequence = old_record.tx_highest_sequence;
    if (activate_new_sa) {
        status = activate(new_spi);
        if (!status.ok()) {
            deleteSa(new_spi);
            return status;
        }
    }
    return Status::success();
}

std::optional<SaSnapshot> SecurityEngine::inspectSa(std::uint16_t spi) const {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        return std::nullopt;
    }
    const SaRecord& record = *iterator->second;
    SaSnapshot snapshot;
    snapshot.spi = spi;
    snapshot.state = record.state;
    snapshot.mode = record.config.mode;
    snapshot.allowed_channels = record.config.allowed_channels;
    snapshot.replay_window_width = record.config.replay_window_width;
    snapshot.max_frame_count = record.config.max_frame_count;
    snapshot.has_transmitted = record.tx_has_sent;
    snapshot.highest_transmitted_sequence = record.tx_highest_sequence;
    snapshot.has_received = record.rx_initialized;
    snapshot.highest_authenticated_sequence = record.rx_highest_sequence;
    return snapshot;
}

Result<std::vector<std::uint8_t>> SecurityEngine::protect(
    std::uint16_t spi,
    PrimaryHeader header,
    const std::vector<std::uint8_t>& plaintext) {
    Result<std::vector<std::uint8_t>> result;
    const Status status =
        protectImpl(spi, header, plaintext, 0, true, result);
    if (!status.ok()) {
        return Result<std::vector<std::uint8_t>>::failure(status);
    }
    return result;
}

Result<std::vector<std::uint8_t>> SecurityEngine::protectWithSequence(
    std::uint16_t spi,
    PrimaryHeader header,
    const std::vector<std::uint8_t>& plaintext,
    std::uint64_t sequence_number) {
    Result<std::vector<std::uint8_t>> result;
    const Status status =
        protectImpl(spi, header, plaintext, sequence_number, false, result);
    if (!status.ok()) {
        return Result<std::vector<std::uint8_t>>::failure(status);
    }
    return result;
}

Status SecurityEngine::protectImpl(std::uint16_t spi,
                                   PrimaryHeader header,
                                   const std::vector<std::uint8_t>& plaintext,
                                   std::uint64_t sequence_number,
                                   bool allocate_sequence,
                                   Result<std::vector<std::uint8_t>>& output) {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        return Status::failure(ErrorCode::UnknownSpi, "no SA is registered for SPI");
    }
    SaRecord& record = *iterator->second;
    if (record.state != SaState::Operational) {
        return Status::failure(ErrorCode::SaNotOperational,
                               "SA is not Operational");
    }
    if (!record.key_present) {
        return Status::failure(ErrorCode::InternalError, "Operational SA has no key");
    }
    if (record.config.mode == SecurityMode::EncryptionOnly) {
        return Status::failure(ErrorCode::UnauthenticatedModeForbidden,
                               "pure encryption without authentication is prohibited");
    }
    const Status header_status = FrameCodec::validatePrimaryHeader(header);
    if (!header_status.ok()) {
        return header_status;
    }
    if (!isChannelAllowed(record.config.allowed_channels, header)) {
        if (header.spacecraft_id != record.config.allowed_channels.front().spacecraft_id) {
            return Status::failure(ErrorCode::ScidMismatch,
                                   "frame SCID is not bound to this SA");
        }
        return Status::failure(ErrorCode::VcidMismatch,
                               "frame VCID is not bound to this SA");
    }

    if (allocate_sequence) {
        if (!record.tx_has_sent) {
            sequence_number = 1;
        } else if (record.tx_highest_sequence == std::numeric_limits<std::uint64_t>::max()) {
            return Status::failure(ErrorCode::SequenceExhausted,
                                   "sequence number cannot advance without wrapping");
        } else {
            sequence_number = record.tx_highest_sequence + 1;
        }
    }
    if (sequence_number >= record.config.max_frame_count) {
        return Status::failure(ErrorCode::SequenceExhausted,
                               "sequence number reached the configured lock threshold");
    }
    if (record.tx_has_sent && sequence_number <= record.tx_highest_sequence) {
        return Status::failure(ErrorCode::SequenceReuse,
                               "sequence number would reuse a previously transmitted IV/SN");
    }

    const std::size_t security_size =
        FrameCodec::securityHeaderSize(record.config.mode);
    if (security_size == 0) {
        return Status::failure(ErrorCode::SecurityModeMismatch,
                               "unsupported security mode");
    }
    const std::size_t overhead =
        kPrimaryHeaderSize + security_size + kSecurityTrailerSize;
    if (plaintext.size() >
        static_cast<std::size_t>(std::numeric_limits<std::uint16_t>::max()) - overhead) {
        return Status::failure(ErrorCode::FrameTooLarge,
                               "plaintext produces a frame larger than 65535 bytes", 4);
    }
    const std::size_t total_size = overhead + plaintext.size();

    header.frame_length = static_cast<std::uint16_t>(total_size);
    SecurityHeader security;
    security.spi = spi;
    security.sequence_number = sequence_number;
    if (record.config.mode == SecurityMode::AuthenticatedEncryption) {
        std::memcpy(security.iv.data(), record.config.tx_iv_prefix.data(),
                    record.config.tx_iv_prefix.size());
        writeU64(security.iv.data() + 4, sequence_number);
    }

    const std::vector<std::uint8_t> aad =
        FrameCodec::buildAad(header, security, record.config.mode);
    std::vector<std::uint8_t> protected_payload;
    AuthTag tag{};
    if (record.config.mode == SecurityMode::Authentication) {
        std::vector<std::uint8_t> mac_input;
        mac_input.reserve(aad.size() + plaintext.size());
        mac_input.insert(mac_input.end(), aad.begin(), aad.end());
        mac_input.insert(mac_input.end(), plaintext.begin(), plaintext.end());
        Aes128Cmac::compute(record.key, mac_input.data(), mac_input.size(), tag);
        secureZero(mac_input.data(), mac_input.size());
        protected_payload = plaintext;
    } else {
        if (!Aes128Gcm::encrypt(record.key, security.iv, aad.data(), aad.size(),
                                plaintext.data(), plaintext.size(),
                                protected_payload, tag)) {
            return Status::failure(ErrorCode::CryptoFailure,
                                   "AES-GCM encryption failed");
        }
    }

    auto frame_result = FrameCodec::assemble(header, security, record.config.mode,
                                            protected_payload, tag);
    if (!frame_result.ok()) {
        return frame_result.status;
    }

    record.tx_has_sent = true;
    record.tx_highest_sequence = sequence_number;
    output = std::move(frame_result);
    return Status::success();
}

Status SecurityEngine::decryptInto(std::uint16_t spi,
                                   const std::vector<std::uint8_t>& frame,
                                   std::vector<std::uint8_t>& plaintext) {
    return decryptImpl(spi, frame, nullptr, plaintext);
}

Status SecurityEngine::decryptInto(std::uint16_t spi,
                                   const std::vector<std::uint8_t>& frame,
                                   SecurityMode observed_wire_mode,
                                   std::vector<std::uint8_t>& plaintext) {
    return decryptImpl(spi, frame, &observed_wire_mode, plaintext);
}

Result<std::vector<std::uint8_t>> SecurityEngine::unprotect(
    std::uint16_t spi,
    const std::vector<std::uint8_t>& frame) {
    std::vector<std::uint8_t> plaintext;
    const Status status = decryptImpl(spi, frame, nullptr, plaintext);
    if (!status.ok()) {
        return Result<std::vector<std::uint8_t>>::failure(status);
    }
    return Result<std::vector<std::uint8_t>>::success(std::move(plaintext));
}

Status SecurityEngine::decryptImpl(std::uint16_t spi,
                                   const std::vector<std::uint8_t>& frame,
                                   const SecurityMode* observed_wire_mode,
                                   std::vector<std::uint8_t>& plaintext) {
    const auto iterator = sa_table_.find(spi);
    if (iterator == sa_table_.end()) {
        wipeOutput(plaintext);
        return Status::failure(ErrorCode::UnknownSpi, "no SA is registered for SPI");
    }
    SaRecord& record = *iterator->second;
    if (record.state != SaState::Operational) {
        wipeOutput(plaintext);
        return Status::failure(ErrorCode::SaNotOperational,
                               "SA is not Operational");
    }
    if (observed_wire_mode != nullptr && *observed_wire_mode != record.config.mode) {
        wipeOutput(plaintext);
        return Status::failure(ErrorCode::SecurityModeMismatch,
                               "frame security mode does not match the SA service");
    }
    if (!record.key_present) {
        wipeOutput(plaintext);
        return Status::failure(ErrorCode::InternalError, "Operational SA has no key");
    }

    auto frame_result = FrameCodec::parse(frame, record.config.mode);
    if (!frame_result.ok()) {
        wipeOutput(plaintext);
        return frame_result.status;
    }
    TransferFrame& parsed = *frame_result;
    auto rejectAfterParse = [&](ErrorCode code, std::string message, std::size_t offset = 0) {
        zeroOutput(plaintext, parsed.payload.size());
        return Status::failure(code, std::move(message), offset);
    };

    if (parsed.security.spi != spi) {
        return rejectAfterParse(ErrorCode::UnknownSpi,
                                "frame SPI does not identify the requested SA");
    }
    if (parsed.header.spacecraft_id != record.config.allowed_channels.front().spacecraft_id) {
        return rejectAfterParse(ErrorCode::ScidMismatch,
                                "frame SCID is not bound to this SA");
    }
    if (!isChannelAllowed(record.config.allowed_channels, parsed.header)) {
        return rejectAfterParse(ErrorCode::VcidMismatch,
                                "frame VCID is not bound to this SA");
    }

    const std::uint64_t sequence =
        FrameCodec::replaySequenceNumber(parsed.security, record.config.mode);
    if (sequence >= record.config.max_frame_count) {
        return rejectAfterParse(ErrorCode::SequenceExhausted,
                                "sequence number reached the configured lock threshold");
    }
    if (record.rx_initialized) {
        if (sequence < record.rx_highest_sequence) {
            const std::uint64_t distance = record.rx_highest_sequence - sequence;
            if (distance >= record.config.replay_window_width) {
                return rejectAfterParse(ErrorCode::ReplayExpired,
                                        "sequence number is left of the replay window");
            }
            if (record.rx_bitmap.test(static_cast<std::size_t>(distance))) {
                return rejectAfterParse(ErrorCode::ReplayDuplicate,
                                        "sequence number was already authenticated");
            }
        } else if (sequence == record.rx_highest_sequence &&
                   record.rx_bitmap.test(0)) {
            return rejectAfterParse(ErrorCode::ReplayDuplicate,
                                    "sequence number was already authenticated");
        }
    }

    const std::vector<std::uint8_t> aad =
        FrameCodec::buildAad(parsed.header, parsed.security, record.config.mode);
    std::vector<std::uint8_t> cleartext;
    if (record.config.mode == SecurityMode::Authentication) {
        std::vector<std::uint8_t> mac_input;
        mac_input.reserve(aad.size() + parsed.payload.size());
        mac_input.insert(mac_input.end(), aad.begin(), aad.end());
        mac_input.insert(mac_input.end(), parsed.payload.begin(), parsed.payload.end());
        AuthTag calculated{};
        Aes128Cmac::compute(record.key, mac_input.data(), mac_input.size(), calculated);
        const bool authenticated =
            constantTimeEqual(calculated.data(), parsed.tag.data(), calculated.size());
        secureZero(calculated.data(), calculated.size());
        secureZero(mac_input.data(), mac_input.size());
        if (!authenticated) {
            return rejectAfterParse(ErrorCode::AuthenticationFailed,
                                    "CMAC verification failed");
        }
        cleartext = parsed.payload;
    } else {
        if (!Aes128Gcm::decrypt(record.key, parsed.security.iv, aad.data(), aad.size(),
                                parsed.payload.data(), parsed.payload.size(),
                                parsed.tag, cleartext)) {
            return rejectAfterParse(ErrorCode::AuthenticationFailed,
                                    "GCM authentication tag verification failed");
        }
    }

    if (sequence > record.rx_highest_sequence || !record.rx_initialized) {
        if (!record.rx_initialized) {
            record.rx_bitmap.reset();
        } else {
            const std::uint64_t shift = sequence - record.rx_highest_sequence;
            if (shift >= record.config.replay_window_width) {
                record.rx_bitmap.reset();
            } else {
                record.rx_bitmap <<= static_cast<std::size_t>(shift);
            }
        }
        record.rx_highest_sequence = sequence;
        record.rx_bitmap.set(0);
        record.rx_initialized = true;
    } else {
        const std::uint64_t distance = record.rx_highest_sequence - sequence;
        record.rx_bitmap.set(static_cast<std::size_t>(distance));
    }

    plaintext = std::move(cleartext);
    return Status::success();
}

} // namespace sdls
