#include "gsb/srtcp.h"

#include <vector>

#include "gsb/hmac_sha1.h"

namespace gsb {

Status parse_srtcp_packet(const std::uint8_t* packet,
                          std::size_t packet_size,
                          SrtcpPacketInfo& info) {
    if (packet == nullptr || packet_size < kSrtcpMinimumPacketSize) {
        return Status::failure(ErrorCode::AuthTagTooShort,
                               "SRTCP packet must contain RTCP header, E/Index word and HMAC tag");
    }

    info = SrtcpPacketInfo{};
    info.tag_offset = packet_size - kHmacSha180TagSize;
    info.control_offset = info.tag_offset - kSrtcpControlSize;
    info.control_word = load_be32(packet + info.control_offset);
    info.encrypted = static_cast<bool>((info.control_word >> 31) & 0x01U);
    info.index = info.control_word & 0x7FFFFFFFU;
    return Status::success();
}

Status verify_srtcp_packet(const std::uint8_t* packet,
                           std::size_t packet_size,
                           const std::uint8_t* auth_key,
                           std::size_t auth_key_length,
                           SrtcpPacketInfo* info,
                           SrtcpIndexGuard* index_guard) {
    if (auth_key == nullptr || auth_key_length == 0U) {
        return Status::failure(ErrorCode::InvalidArgument, "missing SRTCP authentication key");
    }

    SrtcpPacketInfo parsed;
    const Status parse_status = parse_srtcp_packet(packet, packet_size, parsed);
    if (!parse_status.ok()) {
        return parse_status;
    }

    if (!parsed.encrypted) {
        return Status::failure(ErrorCode::SrtcpPlaintext,
                                "SRTCP E flag is zero; plaintext downgrade is forbidden");
    }

    std::vector<std::uint8_t> authenticated(packet, packet + parsed.tag_offset);
    std::uint8_t expected_tag[kHmacSha180TagSize];
    hmac_sha1_80(auth_key, auth_key_length, authenticated.data(), authenticated.size(),
                 expected_tag);

    const std::uint8_t* actual_tag = packet + parsed.tag_offset;
    if (!constant_time_equal(expected_tag, actual_tag, kHmacSha180TagSize)) {
        return Status::failure(ErrorCode::AuthMismatch, "SRTCP HMAC-SHA1-80 mismatch");
    }

    if (index_guard != nullptr) {
        const Status index_status = index_guard->accept(parsed.index);
        if (!index_status.ok()) {
            return index_status;
        }
    }

    if (info != nullptr) {
        *info = parsed;
    }
    return Status::success();
}

SrtcpIndexGuard::SrtcpIndexGuard() noexcept : last_index_(0), initialized_(false) {}

bool SrtcpIndexGuard::initialized() const noexcept {
    return initialized_;
}

std::uint32_t SrtcpIndexGuard::last_index() const noexcept {
    return last_index_;
}

Status SrtcpIndexGuard::accept(std::uint32_t index) {
    if (!initialized_) {
        last_index_ = index;
        initialized_ = true;
        return Status::success();
    }
    if (index == last_index_) {
        return Status::failure(ErrorCode::SrtcpIndexReplay, "duplicate SRTCP index");
    }
    if (index < last_index_) {
        return Status::failure(ErrorCode::SrtcpIndexStale, "SRTCP index is not monotonic");
    }
    last_index_ = index;
    return Status::success();
}

void SrtcpIndexGuard::reset() noexcept {
    last_index_ = 0;
    initialized_ = false;
}

SrtcpSession::SrtcpSession() noexcept : index_guard_() {}

Status SrtcpSession::verify(const std::uint8_t* packet,
                            std::size_t packet_size,
                            const std::uint8_t* auth_key,
                            std::size_t auth_key_length,
                            SrtcpPacketInfo* info) {
    return verify_srtcp_packet(packet, packet_size, auth_key, auth_key_length, info,
                               &index_guard_);
}

const SrtcpIndexGuard& SrtcpSession::index_guard() const noexcept {
    return index_guard_;
}

}  // namespace gsb
