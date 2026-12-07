#include <cstring>

#include "sscp/sscp.h"
#include "sscp_internal.h"

namespace sscp {

StreamDecoder::StreamDecoder(std::uint16_t max_payload_length)
    : max_payload_(max_payload_length) {}

void StreamDecoder::reset() {
    buf_.clear();
}

Status StreamDecoder::feed(
    const std::uint8_t* data, std::size_t n,
    const std::function<void(const std::uint8_t*, std::size_t)>& cb) {
    if (data == nullptr) {
        return Status::BAD_ARGUMENT;
    }
    buf_.insert(buf_.end(), data, data + n);

    std::size_t pos = 0;
    while (true) {
        // Locate the sync word, discarding leading garbage one byte at a time.
        while (pos + 1 < buf_.size()) {
            if (load_be16(buf_.data() + pos) == SYNC_WORD) {
                break;
            }
            ++pos;
        }
        if (pos + 1 >= buf_.size()) {
            break;
        }
        if (buf_.size() - pos < HEADER_SIZE) {
            break; // wait for the full header
        }

        std::uint16_t payload_len = load_be16(buf_.data() + pos + 12);
        if (payload_len > max_payload_) {
            // Length field itself is hostile; resync past this sync word.
            pos += 2;
            continue;
        }
        std::size_t frame_len = HEADER_SIZE + payload_len;
        if (buf_.size() - pos < frame_len) {
            break; // wait for the complete payload
        }

        const std::uint8_t* frame = buf_.data() + pos;
        // Emit; the Session performs full strict validation.
        cb(frame, frame_len);
        pos += frame_len;
    }

    if (pos > 0) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<long>(pos));
    }
    // Defensive cap: a stream of partial-header garbage cannot grow forever.
    if (buf_.size() > HEADER_SIZE + max_payload_) {
        buf_.clear();
        return Status::BAD_TRUNCATED_FRAME;
    }
    return Status::OK;
}

} // namespace sscp
