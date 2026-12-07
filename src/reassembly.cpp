#include "reassembly.h"

#include <cstring>

namespace sscp {

Reassembler::Reassembler(std::size_t max_message_size,
                         std::size_t max_fragments,
                         std::uint32_t timeout_ms, const IClock* /*clock*/)
    : max_message_(max_message_size),
      max_fragments_(max_fragments),
      timeout_ms_(timeout_ms) {}

void Reassembler::reset() {
    secure_zero(buffer_.data(), buffer_.size());
    buffer_.clear();
    filled_.clear();
    total_ = 0;
    filled_count_ = 0;
    fragment_count_ = 0;
    start_ms_ = 0;
}

Status Reassembler::insert(const std::uint8_t* payload, std::size_t n,
                           std::uint64_t now_ms, Bytes& out) {
    if (n < FRAG_HDR_SIZE) {
        return Status::BAD_LENGTH;
    }
    std::uint16_t total = load_be16(payload + 0);
    std::uint16_t offset = load_be16(payload + 2);
    std::uint16_t flen = load_be16(payload + 4);

    if (static_cast<std::size_t>(FRAG_HDR_SIZE) + flen != n) {
        return Status::BAD_LENGTH;
    }
    if (total == 0 || total > max_message_) {
        return Status::BAD_PAYLOAD_TOO_LARGE; // fragment bomb guard
    }
    std::uint32_t end = static_cast<std::uint32_t>(offset) + flen;
    if (end > total || flen == 0) {
        return Status::BAD_FRAGMENT_RANGE;
    }

    // A fragment starting at zero begins a fresh message.
    if (offset == 0) {
        reset();
        total_ = total;
        buffer_.assign(total_, 0);
        filled_.assign(total_, false);
        start_ms_ = now_ms;
    } else {
        if (!active()) {
            return Status::BAD_STATE;
        }
        if (total_ != total) {
            return Status::BAD_FRAGMENT_RANGE;
        }
        std::uint64_t elapsed = now_ms - start_ms_;
        if (elapsed > timeout_ms_) {
            reset();
            return Status::REASSEMBLY_TIMEOUT;
        }
    }

    if (fragment_count_ >= max_fragments_) {
        reset();
        return Status::BAD_PAYLOAD_TOO_LARGE;
    }
    ++fragment_count_;

    const std::uint8_t* data = payload + FRAG_HDR_SIZE;
    for (std::uint16_t i = 0; i < flen; ++i) {
        std::size_t pos = offset + i;
        if (filled_[pos]) {
            // Retransmission of identical bytes is harmless; conflicting
            // overlapping ranges are rejected outright.
            if (buffer_[pos] != data[i]) {
                reset();
                return Status::BAD_FRAGMENT_OVERLAP;
            }
            continue;
        }
        buffer_[pos] = data[i];
        filled_[pos] = true;
        ++filled_count_;
    }

    if (filled_count_ == total_) {
        out = std::move(buffer_);
        std::size_t done = total_;
        reset();
        if (out.size() != done) {
            return Status::INTERNAL_ERROR;
        }
        return Status::OK;
    }
    return Status::OK_FRAGMENT_PENDING;
}

} // namespace sscp
