#include "pe_audit/sha256.hpp"

#include <algorithm>
#include <cstring>

namespace pe_audit {
namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
    0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
    0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
    0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
    0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U,
};

constexpr std::uint32_t RotateRight(std::uint32_t value,
                                    unsigned int count) noexcept {
    return (value >> count) | (value << (32U - count));
}

std::uint32_t ReadBigEndian32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void WriteBigEndian32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 24U);
    data[1] = static_cast<std::uint8_t>(value >> 16U);
    data[2] = static_cast<std::uint8_t>(value >> 8U);
    data[3] = static_cast<std::uint8_t>(value);
}

}  // namespace

Sha256::Sha256() noexcept
    : state_{0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
             0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U} {}

void Sha256::Transform(const std::uint8_t block[64]) noexcept {
    std::array<std::uint32_t, 64> schedule{};
    for (std::size_t index = 0; index < 16; ++index) {
        schedule[index] = ReadBigEndian32(block + index * 4U);
    }
    for (std::size_t index = 16; index < schedule.size(); ++index) {
        const std::uint32_t s0 =
            RotateRight(schedule[index - 15U], 7U) ^
            RotateRight(schedule[index - 15U], 18U) ^
            (schedule[index - 15U] >> 3U);
        const std::uint32_t s1 =
            RotateRight(schedule[index - 2U], 17U) ^
            RotateRight(schedule[index - 2U], 19U) ^
            (schedule[index - 2U] >> 10U);
        schedule[index] =
            schedule[index - 16U] + s0 + schedule[index - 7U] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t index = 0; index < schedule.size(); ++index) {
        const std::uint32_t sum1 =
            RotateRight(e, 6U) ^ RotateRight(e, 11U) ^ RotateRight(e, 25U);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 =
            h + sum1 + choose + kRoundConstants[index] + schedule[index];
        const std::uint32_t sum0 =
            RotateRight(a, 2U) ^ RotateRight(a, 13U) ^ RotateRight(a, 22U);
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

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::Update(const std::uint8_t* data, std::size_t size) noexcept {
    if (finalized_ || (data == nullptr && size != 0U)) {
        return;
    }

    bit_length_ += static_cast<std::uint64_t>(size) * 8U;
    std::size_t offset = 0;
    while (offset < size) {
        const std::size_t available = buffer_.size() - buffer_size_;
        const std::size_t remaining = size - offset;
        const std::size_t amount = std::min(available, remaining);
        std::memcpy(buffer_.data() + buffer_size_, data + offset, amount);
        buffer_size_ += amount;
        offset += amount;
        if (buffer_size_ == buffer_.size()) {
            Transform(buffer_.data());
            buffer_size_ = 0;
        }
    }
}

std::array<std::uint8_t, 32> Sha256::Final() noexcept {
    if (!finalized_) {
        buffer_[buffer_size_] = 0x80U;
        ++buffer_size_;
        if (buffer_size_ > 56U) {
            std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(buffer_size_),
                      buffer_.end(), 0U);
            Transform(buffer_.data());
            buffer_size_ = 0;
        }
        std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(buffer_size_),
                  buffer_.begin() + 56, 0U);
        for (std::size_t index = 0; index < 8; ++index) {
            const unsigned int shift =
                static_cast<unsigned int>((7U - index) * 8U);
            buffer_[56U + index] =
                static_cast<std::uint8_t>(bit_length_ >> shift);
        }
        Transform(buffer_.data());
        finalized_ = true;
    }

    std::array<std::uint8_t, 32> digest{};
    for (std::size_t index = 0; index < state_.size(); ++index) {
        WriteBigEndian32(digest.data() + index * 4U, state_[index]);
    }
    return digest;
}

std::array<std::uint8_t, 32> Sha256::Hash(const std::uint8_t* data,
                                          std::size_t size) noexcept {
    Sha256 hash;
    hash.Update(data, size);
    return hash.Final();
}

std::string ToHex(const std::array<std::uint8_t, 32>& digest) {
    constexpr char kHexDigits[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2U);
    for (const std::uint8_t byte : digest) {
        result.push_back(kHexDigits[byte >> 4U]);
        result.push_back(kHexDigits[byte & 0x0FU]);
    }
    return result;
}

}  // namespace pe_audit
