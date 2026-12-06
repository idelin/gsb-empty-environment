#include "mavlink_guard/mavlink_guard.hpp"

#include <cstring>

namespace {

constexpr std::uint32_t kSha256RoundConstants[64] = {
    0x428A2F98u, 0x71374491u, 0xB5C0FBCFu, 0xE9B5DBA5u,
    0x3956C25Bu, 0x59F111F1u, 0x923F82A4u, 0xAB1C5ED5u,
    0xD807AA98u, 0x12835B01u, 0x243185BEu, 0x550C7DC3u,
    0x72BE5D74u, 0x80DEB1FEu, 0x9BDC06A7u, 0xC19BF174u,
    0xE49B69C1u, 0xEFBE4786u, 0x0FC19DC6u, 0x240CA1CCu,
    0x2DE92C6Fu, 0x4A7484AAu, 0x5CB0A9DCu, 0x76F988DAu,
    0x983E5152u, 0xA831C66Du, 0xB00327C8u, 0xBF597FC7u,
    0xC6E00BF3u, 0xD5A79147u, 0x06CA6351u, 0x14292967u,
    0x27B70A85u, 0x2E1B2138u, 0x4D2C6DFCu, 0x53380D13u,
    0x650A7354u, 0x766A0ABBu, 0x81C2C92Eu, 0x92722C85u,
    0xA2BFE8A1u, 0xA81A664Bu, 0xC24B8B70u, 0xC76C51A3u,
    0xD192E819u, 0xD6990624u, 0xF40E3585u, 0x106AA070u,
    0x19A4C116u, 0x1E376C08u, 0x2748774Cu, 0x34B0BCB5u,
    0x391C0CB3u, 0x4ED8AA4Au, 0x5B9CCA4Fu, 0x682E6FF3u,
    0x748F82EEu, 0x78A5636Fu, 0x84C87814u, 0x8CC70208u,
    0x90BEFFFAu, 0xA4506CEBu, 0xBEF9A3F7u, 0xC67178F2u,
};

constexpr std::uint32_t rotr(std::uint32_t value, unsigned amount) noexcept {
    return (value >> amount) | (value << (32u - amount));
}

void sha256_transform(std::uint32_t state[8],
                      const std::uint8_t block[64]) noexcept {
    std::uint32_t words[64];
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t offset = i * 4;
        words[i] = (static_cast<std::uint32_t>(block[offset]) << 24u) |
                   (static_cast<std::uint32_t>(block[offset + 1]) << 16u) |
                   (static_cast<std::uint32_t>(block[offset + 2]) << 8u) |
                   static_cast<std::uint32_t>(block[offset + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 = rotr(words[i - 15], 7) ^
                                 rotr(words[i - 15], 18) ^
                                 (words[i - 15] >> 3u);
        const std::uint32_t s1 = rotr(words[i - 2], 17) ^
                                 rotr(words[i - 2], 19) ^
                                 (words[i - 2] >> 10u);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    std::uint32_t a = state[0];
    std::uint32_t b = state[1];
    std::uint32_t c = state[2];
    std::uint32_t d = state[3];
    std::uint32_t e = state[4];
    std::uint32_t f = state[5];
    std::uint32_t g = state[6];
    std::uint32_t h = state[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t sum1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + sum1 + choose +
                                    kSha256RoundConstants[i] + words[i];
        const std::uint32_t sum0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = sum0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

class Sha256Context {
public:
    Sha256Context() noexcept
        : state_{0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
                 0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u} {}

    void update(const std::uint8_t* data, std::size_t size) noexcept {
        if (data == nullptr || size == 0) {
            return;
        }

        total_size_ += size;
        while (size > 0) {
            const std::size_t available = 64 - buffer_size_;
            const std::size_t take = size < available ? size : available;
            std::memcpy(buffer_ + buffer_size_, data, take);
            buffer_size_ += take;
            data += take;
            size -= take;
            if (buffer_size_ == 64) {
                sha256_transform(state_, buffer_);
                buffer_size_ = 0;
            }
        }
    }

    [[nodiscard]] mavlink_guard::Sha256Digest finish() noexcept {
        const std::uint64_t bit_size = total_size_ * 8u;
        buffer_[buffer_size_++] = 0x80u;

        if (buffer_size_ > 56) {
            while (buffer_size_ < 64) {
                buffer_[buffer_size_++] = 0;
            }
            sha256_transform(state_, buffer_);
            buffer_size_ = 0;
        }
        while (buffer_size_ < 56) {
            buffer_[buffer_size_++] = 0;
        }

        for (int shift = 56; shift >= 0; shift -= 8) {
            buffer_[buffer_size_++] = static_cast<std::uint8_t>(
                bit_size >> static_cast<unsigned>(shift));
        }
        sha256_transform(state_, buffer_);

        mavlink_guard::Sha256Digest digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            digest[i * 4] =
                static_cast<std::uint8_t>(state_[i] >> 24u);
            digest[i * 4 + 1] =
                static_cast<std::uint8_t>(state_[i] >> 16u);
            digest[i * 4 + 2] =
                static_cast<std::uint8_t>(state_[i] >> 8u);
            digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
        }
        return digest;
    }

private:
    std::uint32_t state_[8];
    std::uint64_t total_size_ = 0;
    std::uint8_t buffer_[64]{};
    std::size_t buffer_size_ = 0;
};

std::uint64_t read_le48(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 6; ++i) {
        value |= static_cast<std::uint64_t>(data[i]) << (8u * i);
    }
    return value;
}

mavlink_guard::Signature calculate_signature(
    const mavlink_guard::SecretKey& key,
    const std::uint8_t* frame_without_signature,
    std::size_t frame_without_signature_size,
    std::uint8_t link_id,
    std::uint64_t timestamp_10us) noexcept {
    Sha256Context context;
    context.update(key.data(), key.size());
    context.update(frame_without_signature, frame_without_signature_size);
    context.update(&link_id, 1);

    std::uint8_t timestamp_le[6];
    for (unsigned i = 0; i < 6; ++i) {
        timestamp_le[i] =
            static_cast<std::uint8_t>(timestamp_10us >> (8u * i));
    }
    context.update(timestamp_le, sizeof(timestamp_le));

    const mavlink_guard::Sha256Digest digest = context.finish();
    mavlink_guard::Signature signature{};
    std::memcpy(signature.data(), digest.data(), signature.size());
    return signature;
}

bool signatures_equal(const mavlink_guard::Signature& left,
                      const mavlink_guard::Signature& right) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<std::uint8_t>(difference |
                                               (left[i] ^ right[i]));
    }
    return difference == 0;
}

}  // namespace

namespace mavlink_guard {

const char* status_message(Status status) noexcept {
    switch (status) {
        case Status::ok:
            return "ok";
        case Status::null_input:
            return "null input";
        case Status::bad_magic:
            return "not a MAVLink v2 frame";
        case Status::truncated_header:
            return "truncated MAVLink v2 header";
        case Status::truncated_frame:
            return "truncated MAVLink v2 frame";
        case Status::trailing_bytes:
            return "unexpected bytes after MAVLink v2 frame";
        case Status::unsupported_incompat_flags:
            return "unsupported incompatibility flags";
        case Status::crc_extra_unknown:
            return "CRC_EXTRA is not configured for this message";
        case Status::crc_mismatch:
            return "MAVLink CRC mismatch";
        case Status::key_not_configured:
            return "signature key is not configured";
        case Status::signature_required:
            return "message requires a signed frame";
        case Status::signature_mismatch:
            return "MAVLink signature mismatch";
        case Status::timestamp_replayed:
            return "replayed or non-monotonic signed timestamp";
        case Status::timestamp_in_future:
            return "signed timestamp is too far ahead of local clock";
    }
    return "unknown validation status";
}

Sha256Digest sha256(const std::uint8_t* data, std::size_t size) noexcept {
    Sha256Context context;
    context.update(data, size);
    return context.finish();
}

std::uint16_t crc16_mavlink_accumulate(std::uint16_t crc,
                                       std::uint8_t byte) noexcept {
    std::uint8_t tmp = static_cast<std::uint8_t>(byte ^ (crc & 0xFFu));
    tmp = static_cast<std::uint8_t>(tmp ^ (tmp << 4u));
    return static_cast<std::uint16_t>(
        (crc >> 8u) ^ (static_cast<std::uint16_t>(tmp) << 8u) ^
        (static_cast<std::uint16_t>(tmp) << 3u) ^
        (static_cast<std::uint16_t>(tmp) >> 4u));
}

std::uint16_t crc16_mavlink_update(std::uint16_t crc,
                                   const std::uint8_t* data,
                                   std::size_t size) noexcept {
    if (data == nullptr) {
        return crc;
    }
    for (std::size_t i = 0; i < size; ++i) {
        crc = crc16_mavlink_accumulate(crc, data[i]);
    }
    return crc;
}

std::uint16_t crc16_mavlink(const std::uint8_t* data,
                            std::size_t size) noexcept {
    return crc16_mavlink_update(0xFFFFu, data, size);
}

std::uint16_t crc16_x25(const std::uint8_t* data, std::size_t size) noexcept {
    return static_cast<std::uint16_t>(crc16_mavlink(data, size) ^ 0xFFFFu);
}

Result parse_frame(const std::uint8_t* data, std::size_t size) noexcept {
    Result result;
    if (data == nullptr) {
        result.status = Status::null_input;
        return result;
    }
    if (size < kMavlinkV2HeaderSize) {
        result.status = Status::truncated_header;
        return result;
    }
    if (data[0] != kMavlinkV2Magic) {
        result.status = Status::bad_magic;
        return result;
    }

    Frame& frame = result.frame;
    frame.payload_len = data[1];
    frame.incompat_flags = data[2];
    frame.compat_flags = data[3];
    frame.seq = data[4];
    frame.sysid = data[5];
    frame.compid = data[6];
    frame.msgid = static_cast<std::uint32_t>(data[7]) |
                  (static_cast<std::uint32_t>(data[8]) << 8u) |
                  (static_cast<std::uint32_t>(data[9]) << 16u);

    if ((frame.incompat_flags & ~kMavlinkIflagSigned) != 0) {
        result.status = Status::unsupported_incompat_flags;
        return result;
    }

    frame.has_signature = (frame.incompat_flags & kMavlinkIflagSigned) != 0;
    frame.crc_offset = kMavlinkV2HeaderSize + frame.payload_len;
    frame.frame_size = frame.crc_offset + kMavlinkV2CrcSize +
                       (frame.has_signature ? kMavlinkV2SignatureSize : 0);

    if (size < frame.frame_size) {
        result.status = Status::truncated_frame;
        return result;
    }
    if (size > frame.frame_size) {
        result.status = Status::trailing_bytes;
        return result;
    }

    frame.checksum = static_cast<std::uint16_t>(data[frame.crc_offset]) |
                     (static_cast<std::uint16_t>(
                          data[frame.crc_offset + 1])
                      << 8u);

    if (frame.has_signature) {
        const std::size_t tail = frame.crc_offset + kMavlinkV2CrcSize;
        frame.link_id = data[tail];
        frame.timestamp_10us = read_le48(data + tail + 1);
        std::memcpy(frame.signature.data(),
                    data + tail + 1 + 6,
                    frame.signature.size());
    }

    result.status = Status::ok;
    return result;
}

Verifier::Verifier(const SecretKey& key) {
    set_secret_key(key);
}

bool Verifier::set_secret_key(const SecretKey& key) noexcept {
    key_ = key;
    has_key_ = true;
    return true;
}

bool Verifier::set_secret_key(const std::uint8_t* key,
                              std::size_t size) noexcept {
    if (key == nullptr || size != kSecretKeySize) {
        return false;
    }
    std::memcpy(key_.data(), key, key_.size());
    has_key_ = true;
    return true;
}

void Verifier::clear_secret_key() noexcept {
    key_.fill(0);
    has_key_ = false;
}

void Verifier::set_crc_extra(std::uint32_t msgid, std::uint8_t crc_extra) {
    crc_extras_[msgid] = crc_extra;
}

void Verifier::erase_crc_extra(std::uint32_t msgid) {
    crc_extras_.erase(msgid);
}

std::optional<std::uint8_t> Verifier::crc_extra(
    std::uint32_t msgid) const {
    const auto found = crc_extras_.find(msgid);
    if (found == crc_extras_.end()) {
        return std::nullopt;
    }
    return found->second;
}

void Verifier::require_signature(std::uint32_t msgid, bool required) {
    if (required) {
        signature_required_msgids_.insert(msgid);
    } else {
        signature_required_msgids_.erase(msgid);
    }
}

bool Verifier::signature_required(std::uint32_t msgid) const {
    return signature_required_msgids_.find(msgid) !=
           signature_required_msgids_.end();
}

void Verifier::set_max_future_ticks(std::uint64_t ticks) noexcept {
    max_future_ticks_ = ticks;
}

Result Verifier::verify(const std::uint8_t* data,
                        std::size_t size,
                        std::uint64_t now_ticks) {
    return verify_impl(data, size, now_ticks, std::nullopt);
}

Result Verifier::verify_with_crc_extra(const std::uint8_t* data,
                                       std::size_t size,
                                       std::uint64_t now_ticks,
                                       std::uint8_t expected_crc_extra) {
    return verify_impl(data, size, now_ticks, expected_crc_extra);
}

void Verifier::reset_link_state() noexcept {
    last_timestamps_.clear();
}

bool Verifier::reset_link(std::uint8_t link_id) noexcept {
    return last_timestamps_.erase(link_id) != 0;
}

std::optional<std::uint64_t> Verifier::last_timestamp(
    std::uint8_t link_id) const noexcept {
    const auto found = last_timestamps_.find(link_id);
    if (found == last_timestamps_.end()) {
        return std::nullopt;
    }
    return found->second;
}

Result Verifier::verify_impl(
    const std::uint8_t* data,
    std::size_t size,
    std::uint64_t now_ticks,
    std::optional<std::uint8_t> explicit_crc_extra) {
    Result result = parse_frame(data, size);
    if (!result.ok()) {
        return result;
    }

    const Frame& frame = result.frame;
    const std::optional<std::uint8_t> expected_crc_extra =
        explicit_crc_extra.has_value()
            ? explicit_crc_extra
            : crc_extra(frame.msgid);
    if (!expected_crc_extra.has_value()) {
        result.status = Status::crc_extra_unknown;
        return result;
    }

    std::uint16_t crc = crc16_mavlink(data, frame.crc_offset);
    crc = crc16_mavlink_accumulate(crc, *expected_crc_extra);
    if (crc != frame.checksum) {
        result.status = Status::crc_mismatch;
        return result;
    }

    if (signature_required(frame.msgid) && !frame.has_signature) {
        result.status = Status::signature_required;
        return result;
    }

    if (!frame.has_signature) {
        return result;
    }

    if (!has_key_) {
        result.status = Status::key_not_configured;
        return result;
    }

    const std::size_t frame_without_signature_size =
        frame.crc_offset + kMavlinkV2CrcSize;
    const Signature expected_signature =
        calculate_signature(key_,
                            data,
                            frame_without_signature_size,
                            frame.link_id,
                            frame.timestamp_10us);
    if (!signatures_equal(expected_signature, frame.signature)) {
        result.status = Status::signature_mismatch;
        return result;
    }

    const auto previous = last_timestamps_.find(frame.link_id);
    if (previous != last_timestamps_.end() &&
        frame.timestamp_10us <= previous->second) {
        result.status = Status::timestamp_replayed;
        return result;
    }

    if (frame.timestamp_10us > now_ticks &&
        frame.timestamp_10us - now_ticks > max_future_ticks_) {
        result.status = Status::timestamp_in_future;
        return result;
    }

    last_timestamps_[frame.link_id] = frame.timestamp_10us;
    return result;
}

}  // namespace mavlink_guard
