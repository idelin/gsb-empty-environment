#include "gsb/srtp.h"

#include <vector>

#include "gsb/hmac_sha1.h"

namespace gsb {
namespace {

Status compute_srtp_tag(const std::uint8_t* packet,
                        const SrtpHeaderInfo& header,
                        std::uint32_t roc,
                        const std::uint8_t* auth_key,
                        std::size_t auth_key_length,
                        std::uint8_t expected_tag[kHmacSha180TagSize]) {
    std::vector<std::uint8_t> authenticated;
    authenticated.reserve(header.authenticated_length + 4U);
    authenticated.insert(authenticated.end(), packet, packet + header.authenticated_length);
    std::uint8_t roc_bytes[4];
    store_be32(roc_bytes, roc);
    authenticated.insert(authenticated.end(), roc_bytes, roc_bytes + 4U);

    hmac_sha1_80(auth_key, auth_key_length, authenticated.data(), authenticated.size(),
                 expected_tag);
    return Status::success();
}

}  // namespace

Status parse_srtp_header(const std::uint8_t* packet,
                         std::size_t packet_size,
                         SrtpHeaderInfo& header) {
    if (packet == nullptr || packet_size < kSrtpMinimumPacketSize) {
        return Status::failure(ErrorCode::BadRtpHeader,
                               "SRTP packet is shorter than header plus HMAC-SHA1-80 tag");
    }

    const std::uint8_t first = packet[0];
    const std::uint8_t second = packet[1];
    if (static_cast<std::uint8_t>((first >> 6) & 0x03U) != 2U) {
        return Status::failure(ErrorCode::BadRtpHeader, "SRTP/RTP version is not 2");
    }

    header = SrtpHeaderInfo{};
    header.version = 2;
    header.padding = (first & 0x20U) != 0;
    header.extension = (first & 0x10U) != 0;
    header.csrc_count = static_cast<std::uint8_t>(first & 0x0FU);
    header.marker = (second & 0x80U) != 0;
    header.payload_type = static_cast<std::uint8_t>(second & 0x7FU);
    header.sequence = load_be16(packet + 2U);
    header.timestamp = load_be32(packet + 4U);
    header.ssrc = load_be32(packet + 8U);
    header.tag_offset = packet_size - kHmacSha180TagSize;
    header.authenticated_length = header.tag_offset;

    const std::size_t csrc_end = kSrtpHeaderSize +
                                 static_cast<std::size_t>(header.csrc_count) * 4U;
    if (csrc_end > header.tag_offset) {
        return Status::failure(ErrorCode::SrtpLayoutOutOfBounds,
                               "CSRC list crosses authentication tag boundary");
    }

    for (std::uint8_t index = 0; index < header.csrc_count; ++index) {
        header.csrc[index] = load_be32(packet + kSrtpHeaderSize +
                                        static_cast<std::size_t>(index) * 4U);
    }
    header.csrc_offset = kSrtpHeaderSize;
    header.rtp_header_length = csrc_end;

    if (header.extension) {
        if (csrc_end + 4U > header.tag_offset) {
            return Status::failure(ErrorCode::SrtpLayoutOutOfBounds,
                                   "RTP extension fixed header crosses tag boundary");
        }
        header.extension_offset = csrc_end;
        header.extension_length_words = load_be16(packet + csrc_end + 2U);
        header.extension_total_length =
            4U + static_cast<std::size_t>(header.extension_length_words) * 4U;
        header.rtp_header_length = csrc_end + header.extension_total_length;
        if (header.rtp_header_length > header.tag_offset) {
            return Status::failure(ErrorCode::SrtpLayoutOutOfBounds,
                                   "RTP extension length exceeds packet authentication area");
        }
    }

    return Status::success();
}

Status estimate_srtp_index(std::uint32_t roc,
                           std::uint16_t last_sequence,
                           std::uint16_t sequence,
                           std::uint64_t& packet_index) noexcept {
    const std::int32_t last = static_cast<std::int32_t>(last_sequence);
    const std::int32_t current = static_cast<std::int32_t>(sequence);
    std::uint32_t candidate_roc = roc;

    if (last < 32768) {
        if (current - last > 32768) {
            candidate_roc = roc - 1U;
        }
    } else {
        if (last - 32768 > current) {
            candidate_roc = roc + 1U;
        }
    }

    packet_index = (static_cast<std::uint64_t>(candidate_roc) << 16) |
                   static_cast<std::uint64_t>(sequence);
    return Status::success();
}

SrtpReplayGuard::SrtpReplayGuard() noexcept
    : highest_index_(0), bitmap_(0), initialized_(false) {}

bool SrtpReplayGuard::initialized() const noexcept {
    return initialized_;
}

std::uint64_t SrtpReplayGuard::highest_index() const noexcept {
    return highest_index_;
}

std::size_t SrtpReplayGuard::window_bits() const noexcept {
    return 64U;
}

Status SrtpReplayGuard::accept(std::uint64_t packet_index) {
    if (!initialized_) {
        highest_index_ = packet_index;
        bitmap_ = 1ULL;
        initialized_ = true;
        return Status::success();
    }

    if (packet_index > highest_index_) {
        const std::uint64_t advance = packet_index - highest_index_;
        if (advance >= 64U) {
            bitmap_ = 0;
        } else {
            bitmap_ = (bitmap_ << static_cast<unsigned int>(advance)) | 1ULL;
        }
        highest_index_ = packet_index;
        return Status::success();
    }

    const std::uint64_t lag = highest_index_ - packet_index;
    if (lag >= 64U) {
        return Status::failure(ErrorCode::SrtpIndexStale,
                               "SRTP index is outside the 64-packet replay window");
    }

    const std::uint64_t bit = 1ULL << static_cast<unsigned int>(lag);
    if ((bitmap_ & bit) != 0) {
        return Status::failure(ErrorCode::SrtpReplay, "duplicate SRTP packet index");
    }
    bitmap_ |= bit;
    return Status::success();
}

void SrtpReplayGuard::reset() noexcept {
    highest_index_ = 0;
    bitmap_ = 0;
    initialized_ = false;
}

Status verify_srtp_packet(const std::uint8_t* packet,
                          std::size_t packet_size,
                          const std::uint8_t* auth_key,
                          std::size_t auth_key_length,
                          std::uint32_t roc,
                          SrtpHeaderInfo* header,
                          SrtpReplayGuard* replay_guard) {
    if (auth_key == nullptr || auth_key_length == 0U) {
        return Status::failure(ErrorCode::InvalidArgument, "missing SRTP authentication key");
    }

    SrtpHeaderInfo parsed;
    const Status parse_status = parse_srtp_header(packet, packet_size, parsed);
    if (!parse_status.ok()) {
        return parse_status;
    }

    std::uint8_t expected_tag[kHmacSha180TagSize];
    const Status tag_status =
        compute_srtp_tag(packet, parsed, roc, auth_key, auth_key_length, expected_tag);
    if (!tag_status.ok()) {
        return tag_status;
    }

    const std::uint8_t* actual_tag = packet + parsed.tag_offset;
    if (!constant_time_equal(expected_tag, actual_tag, kHmacSha180TagSize)) {
        return Status::failure(ErrorCode::AuthMismatch, "SRTP HMAC-SHA1-80 mismatch");
    }

    if (replay_guard != nullptr) {
        const std::uint64_t packet_index =
            (static_cast<std::uint64_t>(roc) << 16) |
            static_cast<std::uint64_t>(parsed.sequence);
        const Status replay_status = replay_guard->accept(packet_index);
        if (!replay_status.ok()) {
            return replay_status;
        }
    }

    if (header != nullptr) {
        *header = parsed;
    }
    return Status::success();
}

SrtpSession::SrtpSession(std::uint32_t initial_roc,
                         std::uint64_t max_forward_index_advance) noexcept
    : replay_guard_(),
      roc_(initial_roc),
      last_sequence_(0),
      max_forward_index_advance_(max_forward_index_advance),
      initialized_(false) {}

Status SrtpSession::verify(const std::uint8_t* packet,
                           std::size_t packet_size,
                           const std::uint8_t* auth_key,
                           std::size_t auth_key_length,
                           SrtpHeaderInfo* header) {
    SrtpHeaderInfo parsed;
    const Status parse_status = parse_srtp_header(packet, packet_size, parsed);
    if (!parse_status.ok()) {
        return parse_status;
    }

    std::uint32_t candidate_roc = roc_;
    std::uint64_t candidate_index = 0;
    if (!initialized_) {
        candidate_index =
            (static_cast<std::uint64_t>(roc_) << 16) |
            static_cast<std::uint64_t>(parsed.sequence);
    } else {
        const Status estimate_status =
            estimate_srtp_index(roc_, last_sequence_, parsed.sequence, candidate_index);
        if (!estimate_status.ok()) {
            return estimate_status;
        }
        candidate_roc = static_cast<std::uint32_t>(candidate_index >> 16);
    }

    if (initialized_ && candidate_index > replay_guard_.highest_index()) {
        const std::uint64_t advance =
            candidate_index - replay_guard_.highest_index();
        if (advance > max_forward_index_advance_) {
            return Status::failure(ErrorCode::RocDesync,
                                   "SRTP index forward jump exceeds anti-desync policy");
        }
    }

    const Status verify_status = verify_srtp_packet(
        packet, packet_size, auth_key, auth_key_length, candidate_roc, header,
        &replay_guard_);
    if (!verify_status.ok()) {
        return verify_status;
    }

    const std::uint64_t highest = replay_guard_.highest_index();
    roc_ = static_cast<std::uint32_t>(highest >> 16);
    last_sequence_ = static_cast<std::uint16_t>(highest & 0xFFFFU);
    initialized_ = true;
    return Status::success();
}

std::uint32_t SrtpSession::roc() const noexcept {
    return roc_;
}

std::uint16_t SrtpSession::last_sequence() const noexcept {
    return last_sequence_;
}

std::uint64_t SrtpSession::highest_index() const noexcept {
    return replay_guard_.highest_index();
}

const SrtpReplayGuard& SrtpSession::replay_guard() const noexcept {
    return replay_guard_;
}

}  // namespace gsb
