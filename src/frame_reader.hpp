#pragma once

#include "u2f/bytes.hpp"
#include "u2f/der.hpp"
#include "u2f/error.hpp"

#include <cstddef>
#include <cstdint>

namespace u2f::internal {

// Bounds-checked forward cursor over a raw APDU response frame. Every read
// advances the cursor only on success; callers map short reads to
// Error::TruncatedFrame.
class FrameReader {
public:
    explicit FrameReader(Bytes frame) : frame_(frame) {}

    std::size_t position() const noexcept { return position_; }
    std::size_t size() const noexcept { return frame_.size(); }
    std::size_t remaining() const noexcept { return frame_.size() - position_; }

    bool has(std::size_t count) const noexcept {
        return count <= frame_.size() - position_;
    }

    bool read_u8(uint8_t& value, Error& error) {
        if (!has(1)) {
            error = Error::TruncatedFrame;
            return false;
        }
        value = frame_[position_];
        ++position_;
        return true;
    }

    bool read_be32(uint32_t& value, Error& error) {
        if (!has(4)) {
            error = Error::TruncatedFrame;
            return false;
        }
        value = der::read_be32(frame_.data() + position_);
        position_ += 4;
        return true;
    }

    // Return a view of the next `count` bytes and advance.
    bool take(std::size_t count, Bytes& view, Error& error) {
        if (!has(count)) {
            error = Error::TruncatedFrame;
            return false;
        }
        view = frame_.subspan_view(position_, count);
        position_ += count;
        return true;
    }

    // Read a DER TLV at the current cursor and advance past its total bytes.
    bool read_der_tlv(der::Tlv& tlv, Error& error) {
        if (!der::read_tlv(frame_, position_, tlv, error)) {
            return false;
        }
        position_ += tlv.total_size;
        return true;
    }

private:
    Bytes frame_;
    std::size_t position_ = 0;
};

} // namespace u2f::internal
