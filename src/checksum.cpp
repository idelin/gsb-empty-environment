#include "internal.h"

#include <algorithm>
#include <cstring>

namespace vdev_audit {
namespace {

constexpr std::array<std::uint32_t, 64> kSha256K = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

constexpr std::uint32_t rotate_right(std::uint32_t value,
                                     unsigned int bits) noexcept {
    return (value >> bits) | (value << (32U - bits));
}

class Sha256State {
public:
    void update(const std::uint8_t* data, std::size_t size) noexcept {
        for (std::size_t i = 0; i < size; ++i) {
            buffer_[buffer_size_] = data[i];
            ++buffer_size_;
            if (buffer_size_ == buffer_.size()) {
                transform(buffer_.data());
                buffer_size_ = 0;
            }
        }
        total_bytes_ += size;
    }

    [[nodiscard]] std::array<std::uint8_t, 32> finish() noexcept {
        const std::uint64_t bit_length = total_bytes_ * 8ULL;
        buffer_[buffer_size_] = 0x80U;
        ++buffer_size_;
        if (buffer_size_ > 56U) {
            while (buffer_size_ < 64U) {
                buffer_[buffer_size_] = 0U;
                ++buffer_size_;
            }
            transform(buffer_.data());
            buffer_size_ = 0U;
        }
        while (buffer_size_ < 56U) {
            buffer_[buffer_size_] = 0U;
            ++buffer_size_;
        }
        for (unsigned int i = 0; i < 8U; ++i) {
            const unsigned int shift = 56U - i * 8U;
            buffer_[56U + i] =
                static_cast<std::uint8_t>((bit_length >> shift) & 0xffU);
        }
        transform(buffer_.data());

        std::array<std::uint8_t, 32> digest{};
        for (std::size_t i = 0; i < state_.size(); ++i) {
            digest[i * 4U] =
                static_cast<std::uint8_t>((state_[i] >> 24U) & 0xffU);
            digest[i * 4U + 1U] =
                static_cast<std::uint8_t>((state_[i] >> 16U) & 0xffU);
            digest[i * 4U + 2U] =
                static_cast<std::uint8_t>((state_[i] >> 8U) & 0xffU);
            digest[i * 4U + 3U] =
                static_cast<std::uint8_t>(state_[i] & 0xffU);
        }
        return digest;
    }

private:
    void transform(const std::uint8_t* block) noexcept {
        std::array<std::uint32_t, 64> schedule{};
        for (std::size_t i = 0; i < 16U; ++i) {
            const std::size_t offset = i * 4U;
            schedule[i] =
                (static_cast<std::uint32_t>(block[offset]) << 24U) |
                (static_cast<std::uint32_t>(block[offset + 1U]) << 16U) |
                (static_cast<std::uint32_t>(block[offset + 2U]) << 8U) |
                static_cast<std::uint32_t>(block[offset + 3U]);
        }
        for (std::size_t i = 16U; i < schedule.size(); ++i) {
            const std::uint32_t s0 =
                rotate_right(schedule[i - 15U], 7U) ^
                rotate_right(schedule[i - 15U], 18U) ^
                (schedule[i - 15U] >> 3U);
            const std::uint32_t s1 =
                rotate_right(schedule[i - 2U], 17U) ^
                rotate_right(schedule[i - 2U], 19U) ^
                (schedule[i - 2U] >> 10U);
            schedule[i] = schedule[i - 16U] + s0 +
                          schedule[i - 7U] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t i = 0; i < schedule.size(); ++i) {
            const std::uint32_t sigma1 =
                rotate_right(e, 6U) ^ rotate_right(e, 11U) ^
                rotate_right(e, 25U);
            const std::uint32_t choice = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + sigma1 + choice + kSha256K[i] + schedule[i];
            const std::uint32_t sigma0 =
                rotate_right(a, 2U) ^ rotate_right(a, 13U) ^
                rotate_right(a, 22U);
            const std::uint32_t majority =
                (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sigma0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_ = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_size_ = 0;
    std::uint64_t total_bytes_ = 0;
};

}  // namespace

std::array<std::uint8_t, 32> sha256(const void* data,
                                    std::size_t size) noexcept {
    Sha256State state;
    if (size != 0U) {
        state.update(static_cast<const std::uint8_t*>(data), size);
    }
    return state.finish();
}

std::array<std::uint64_t, 4> fletcher4(
    const void* data, std::size_t size, ByteOrder byte_order) noexcept {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::uint64_t c = 0;
    std::uint64_t d = 0;

    std::size_t offset = 0;
    while (size - offset >= 4U) {
        std::uint32_t word = 0;
        if (byte_order == ByteOrder::Little) {
            word = static_cast<std::uint32_t>(bytes[offset]) |
                   (static_cast<std::uint32_t>(bytes[offset + 1U]) << 8U) |
                   (static_cast<std::uint32_t>(bytes[offset + 2U]) << 16U) |
                   (static_cast<std::uint32_t>(bytes[offset + 3U]) << 24U);
        } else {
            word = (static_cast<std::uint32_t>(bytes[offset]) << 24U) |
                   (static_cast<std::uint32_t>(bytes[offset + 1U]) << 16U) |
                   (static_cast<std::uint32_t>(bytes[offset + 2U]) << 8U) |
                   static_cast<std::uint32_t>(bytes[offset + 3U]);
        }
        a += word;
        b += a;
        c += b;
        d += c;
        offset += 4U;
    }

    if (offset < size) {
        std::uint32_t word = 0;
        const std::size_t remaining = size - offset;
        if (byte_order == ByteOrder::Little) {
            for (std::size_t i = 0; i < remaining; ++i) {
                word |= static_cast<std::uint32_t>(bytes[offset + i])
                        << static_cast<unsigned int>(i * 8U);
            }
        } else {
            for (std::size_t i = 0; i < remaining; ++i) {
                word |= static_cast<std::uint32_t>(bytes[offset + i])
                        << static_cast<unsigned int>((3U - i) * 8U);
            }
        }
        a += word;
        b += a;
        c += b;
        d += c;
    }

    return {a, b, c, d};
}

namespace internal {

std::uint16_t read_u16(const std::uint8_t* data,
                       ByteOrder order) noexcept {
    if (order == ByteOrder::Little) {
        return static_cast<std::uint16_t>(data[0]) |
               static_cast<std::uint16_t>(
                   static_cast<std::uint16_t>(data[1]) << 8U);
    }
    return static_cast<std::uint16_t>(
               static_cast<std::uint16_t>(data[0]) << 8U) |
           static_cast<std::uint16_t>(data[1]);
}

std::uint32_t read_u32(const std::uint8_t* data,
                       ByteOrder order) noexcept {
    if (order == ByteOrder::Little) {
        return static_cast<std::uint32_t>(data[0]) |
               (static_cast<std::uint32_t>(data[1]) << 8U) |
               (static_cast<std::uint32_t>(data[2]) << 16U) |
               (static_cast<std::uint32_t>(data[3]) << 24U);
    }
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t read_u64(const std::uint8_t* data,
                       ByteOrder order) noexcept {
    if (order == ByteOrder::Little) {
        std::uint64_t value = 0;
        for (unsigned int i = 0; i < 8U; ++i) {
            value |= static_cast<std::uint64_t>(data[i])
                     << (i * 8U);
        }
        return value;
    }
    std::uint64_t value = 0;
    for (unsigned int i = 0; i < 8U; ++i) {
        value = (value << 8U) | static_cast<std::uint64_t>(data[i]);
    }
    return value;
}

void write_u16(std::uint8_t* data, std::uint16_t value,
               ByteOrder order) noexcept {
    if (order == ByteOrder::Little) {
        data[0] = static_cast<std::uint8_t>(value & 0xffU);
        data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    } else {
        data[0] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
        data[1] = static_cast<std::uint8_t>(value & 0xffU);
    }
}

void write_u32(std::uint8_t* data, std::uint32_t value,
               ByteOrder order) noexcept {
    if (order == ByteOrder::Little) {
        for (unsigned int i = 0; i < 4U; ++i) {
            data[i] = static_cast<std::uint8_t>(
                (value >> (i * 8U)) & 0xffU);
        }
    } else {
        for (unsigned int i = 0; i < 4U; ++i) {
            data[i] = static_cast<std::uint8_t>(
                (value >> ((3U - i) * 8U)) & 0xffU);
        }
    }
}

void write_u64(std::uint8_t* data, std::uint64_t value,
               ByteOrder order) noexcept {
    if (order == ByteOrder::Little) {
        for (unsigned int i = 0; i < 8U; ++i) {
            data[i] = static_cast<std::uint8_t>(
                (value >> (i * 8U)) & 0xffU);
        }
    } else {
        for (unsigned int i = 0; i < 8U; ++i) {
            data[i] = static_cast<std::uint8_t>(
                (value >> ((7U - i) * 8U)) & 0xffU);
        }
    }
}

std::array<std::uint8_t, 32> checksum_to_bytes(
    const std::array<std::uint64_t, 4>& words,
    ByteOrder byte_order) noexcept {
    std::array<std::uint8_t, 32> result{};
    for (std::size_t i = 0; i < words.size(); ++i) {
        write_u64(result.data() + i * 8U, words[i], byte_order);
    }
    return result;
}

std::array<std::uint8_t, 32> digest_to_word_order(
    const std::array<std::uint8_t, 32>& digest,
    ByteOrder byte_order) noexcept {
    if (byte_order == ByteOrder::Little) {
        return digest;
    }
    std::array<std::uint8_t, 32> result = digest;
    for (std::size_t word = 0; word < 4U; ++word) {
        std::reverse(result.begin() + static_cast<std::ptrdiff_t>(word * 8U),
                     result.begin() +
                         static_cast<std::ptrdiff_t>((word + 1U) * 8U));
    }
    return result;
}

Checksum256 compute_checksum(const void* data, std::size_t size,
                             ChecksumAlgorithm algorithm,
                             ByteOrder byte_order) {
    Checksum256 result;
    result.algorithm = algorithm;
    if (algorithm == ChecksumAlgorithm::Sha256) {
        result.bytes = sha256(data, size);
    } else if (algorithm == ChecksumAlgorithm::Fletcher4) {
        result.bytes = checksum_to_bytes(
            fletcher4(data, size, byte_order), byte_order);
    }
    return result;
}

bool checksum_equals(const std::array<std::uint8_t, 32>& computed,
                     const std::array<std::uint8_t, 32>& stored,
                     ChecksumAlgorithm algorithm,
                     ByteOrder byte_order) noexcept {
    if (algorithm == ChecksumAlgorithm::None) {
        return false;
    }
    if (computed == stored) {
        return true;
    }
    if (algorithm == ChecksumAlgorithm::Fletcher4) {
        std::array<std::uint64_t, 4> words{};
        for (std::size_t i = 0; i < words.size(); ++i) {
            words[i] = read_u64(computed.data() + i * 8U, byte_order);
        }
        const ByteOrder opposite =
            byte_order == ByteOrder::Little ? ByteOrder::Big
                                            : ByteOrder::Little;
        return checksum_to_bytes(words, opposite) == stored;
    }
    return digest_to_word_order(computed, byte_order) == stored;
}

RangeSet::Conflict RangeSet::find_conflict(std::uint64_t start,
                                           std::uint64_t end) const {
    Conflict result;
    const auto next = ranges_.lower_bound(start);
    if (next != ranges_.end() && next->second.start < end) {
        result.found = true;
        result.exact_match =
            next->second.start == start && next->second.end == end;
        result.existing = next->second;
        return result;
    }
    if (next != ranges_.begin()) {
        const auto previous = std::prev(next);
        if (previous->second.end > start) {
            result.found = true;
            result.exact_match =
                previous->second.start == start &&
                previous->second.end == end;
            result.existing = previous->second;
        }
    }
    return result;
}

void RangeSet::add(std::uint64_t start, std::uint64_t end,
                   std::uint64_t owner) {
    ranges_.emplace(start, Range{start, end, owner});
}

std::size_t RangeSet::size() const noexcept {
    return ranges_.size();
}

}  // namespace internal
}  // namespace vdev_audit
