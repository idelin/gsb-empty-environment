#include "gsb/sha1.h"

#include <cstring>

namespace gsb {
namespace {

constexpr std::uint32_t kSha1InitialState[5] = {
    0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};

std::uint32_t rotate_left(std::uint32_t value, unsigned int shift) noexcept {
    return (value << shift) | (value >> (32U - shift));
}

void store_be64(std::uint8_t* data, std::uint64_t value) noexcept {
    for (unsigned int index = 0; index < 8U; ++index) {
        const unsigned int shift = 56U - index * 8U;
        data[index] = static_cast<std::uint8_t>((value >> shift) & 0xFFULL);
    }
}

}  // namespace

Sha1::Sha1() noexcept {
    reset();
}

void Sha1::reset() noexcept {
    for (std::size_t index = 0; index < 5; ++index) {
        state_[index] = kSha1InitialState[index];
    }
    bit_length_ = 0;
    buffer_length_ = 0;
    finalized_ = false;
}

void Sha1::transform(const std::uint8_t block[64]) noexcept {
    std::uint32_t words[80];
    for (unsigned int index = 0; index < 16; ++index) {
        const std::size_t offset = static_cast<std::size_t>(index) * 4U;
        words[index] = load_be32(block + offset);
    }
    for (unsigned int index = 16; index < 80; ++index) {
        words[index] = rotate_left(
            words[index - 3] ^ words[index - 8] ^ words[index - 14] ^ words[index - 16],
            1U);
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];

    for (unsigned int index = 0; index < 80; ++index) {
        std::uint32_t function = 0;
        std::uint32_t constant = 0;

        if (index < 20) {
            function = (b & c) | ((~b) & d);
            constant = 0x5A827999U;
        } else if (index < 40) {
            function = b ^ c ^ d;
            constant = 0x6ED9EBA1U;
        } else if (index < 60) {
            function = (b & c) | (b & d) | (c & d);
            constant = 0x8F1BBCDCU;
        } else {
            function = b ^ c ^ d;
            constant = 0xCA62C1D6U;
        }

        const std::uint32_t temporary =
            rotate_left(a, 5U) + e + function + constant + words[index];
        e = d;
        d = c;
        c = rotate_left(b, 30U);
        b = a;
        a = temporary;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
}

void Sha1::update(const std::uint8_t* data, std::size_t length) noexcept {
    if (data == nullptr || length == 0 || finalized_) {
        return;
    }

    bit_length_ += static_cast<std::uint64_t>(length) * 8ULL;

    if (buffer_length_ != 0) {
        const std::size_t needed = 64U - buffer_length_;
        const std::size_t copied = length < needed ? length : needed;
        std::memcpy(buffer_ + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        length -= copied;

        if (buffer_length_ == 64U) {
            transform(buffer_);
            buffer_length_ = 0;
        }
    }

    while (length >= 64U) {
        transform(data);
        data += 64U;
        length -= 64U;
    }

    if (length != 0) {
        std::memcpy(buffer_ + buffer_length_, data, length);
        buffer_length_ += length;
    }
}

void Sha1::finalize(std::uint8_t digest[kSha1DigestSize]) noexcept {
    if (digest == nullptr) {
        return;
    }
    if (finalized_) {
        for (std::size_t index = 0; index < 5; ++index) {
            store_be32(digest + index * 4U, state_[index]);
        }
        return;
    }

    const std::uint64_t message_bit_length = bit_length_;

    buffer_[buffer_length_] = 0x80U;
    ++buffer_length_;

    if (buffer_length_ > 56U) {
        while (buffer_length_ < 64U) {
            buffer_[buffer_length_] = 0;
            ++buffer_length_;
        }
        transform(buffer_);
        buffer_length_ = 0;
    }

    while (buffer_length_ < 56U) {
        buffer_[buffer_length_] = 0;
        ++buffer_length_;
    }

    store_be64(buffer_ + 56U, message_bit_length);
    transform(buffer_);
    buffer_length_ = 64U;
    finalized_ = true;

    for (std::size_t index = 0; index < 5; ++index) {
        store_be32(digest + index * 4U, state_[index]);
    }
}

void sha1(const std::uint8_t* data,
          std::size_t length,
          std::uint8_t digest[kSha1DigestSize]) noexcept {
    Sha1 hasher;
    hasher.update(data, length);
    hasher.finalize(digest);
}

}  // namespace gsb
