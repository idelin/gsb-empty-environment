#include "snapshot_scan/sha256.hpp"

#include <array>
#include <cstring>

namespace ss {

namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

std::uint32_t rotateRight(std::uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32U - bits));
}

std::uint32_t loadBe32(const std::uint8_t* pointer) {
    return (static_cast<std::uint32_t>(pointer[0]) << 24) |
           (static_cast<std::uint32_t>(pointer[1]) << 16) |
           (static_cast<std::uint32_t>(pointer[2]) << 8) |
           static_cast<std::uint32_t>(pointer[3]);
}

void storeBe32(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
    pointer[2] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    pointer[3] = static_cast<std::uint8_t>(value & 0xffU);
}

} // namespace

Sha256::Sha256() {
    state_[0] = 0x6a09e667U;
    state_[1] = 0xbb67ae85U;
    state_[2] = 0x3c6ef372U;
    state_[3] = 0xa54ff53aU;
    state_[4] = 0x510e527fU;
    state_[5] = 0x9b05688cU;
    state_[6] = 0x1f83d9abU;
    state_[7] = 0x5be0cd19U;
}

void Sha256::update(const std::uint8_t* data, std::size_t length) {
    if (data == nullptr || length == 0U) {
        return;
    }
    bit_length_ += static_cast<std::uint64_t>(length) * 8U;

    std::size_t offset = 0U;
    if (buffer_length_ != 0U) {
        const std::size_t needed = kBlockSize - buffer_length_;
        const std::size_t copied = (length < needed) ? length : needed;
        std::memcpy(buffer_ + buffer_length_, data + offset, copied);
        buffer_length_ += copied;
        offset += copied;
        if (buffer_length_ == kBlockSize) {
            processBlock(buffer_);
            buffer_length_ = 0U;
        }
    }

    while (offset + kBlockSize <= length) {
        processBlock(data + offset);
        offset += kBlockSize;
    }

    if (offset < length) {
        const std::size_t remaining = length - offset;
        std::memcpy(buffer_, data + offset, remaining);
        buffer_length_ = remaining;
    }
}

void Sha256::update(std::string_view data) {
    update(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

void Sha256::update(const std::vector<std::uint8_t>& data) {
    update(data.data(), data.size());
}

void Sha256::processBlock(const std::uint8_t* block) {
    std::uint32_t words[64]{};
    for (unsigned int i = 0; i < 16U; ++i) {
        words[i] = loadBe32(block + static_cast<std::size_t>(i) * 4U);
    }
    for (unsigned int i = 16U; i < 64U; ++i) {
        const std::uint32_t w15 = words[i - 15U];
        const std::uint32_t w2 = words[i - 2U];
        const std::uint32_t s0 = rotateRight(w15, 7U) ^ rotateRight(w15, 18U) ^ (w15 >> 3);
        const std::uint32_t s1 = rotateRight(w2, 17U) ^ rotateRight(w2, 19U) ^ (w2 >> 10);
        words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (unsigned int i = 0; i < 64U; ++i) {
        const std::uint32_t sum1 = rotateRight(e, 6U) ^ rotateRight(e, 11U) ^ rotateRight(e, 25U);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + sum1 + choose + kRoundConstants[i] + words[i];
        const std::uint32_t sum0 = rotateRight(a, 2U) ^ rotateRight(a, 13U) ^ rotateRight(a, 22U);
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

std::vector<std::uint8_t> Sha256::digest() {
    const std::uint64_t total_bits = bit_length_;

    buffer_[buffer_length_] = static_cast<std::uint8_t>(0x80U);
    buffer_length_ += 1U;

    if (buffer_length_ > 56U) {
        while (buffer_length_ < kBlockSize) {
            buffer_[buffer_length_] = 0U;
            buffer_length_ += 1U;
        }
        processBlock(buffer_);
        buffer_length_ = 0U;
    }
    while (buffer_length_ < 56U) {
        buffer_[buffer_length_] = 0U;
        buffer_length_ += 1U;
    }

    for (unsigned int i = 0; i < 8U; ++i) {
        const unsigned int shift = 56U - i * 8U;
        buffer_[56U + i] = static_cast<std::uint8_t>((total_bits >> shift) & 0xffU);
    }
    processBlock(buffer_);

    std::vector<std::uint8_t> result(kDigestSize);
    for (unsigned int i = 0; i < 8U; ++i) {
        storeBe32(result.data() + static_cast<std::size_t>(i) * 4U, state_[i]);
    }

    Sha256 fresh;
    *this = fresh;
    return result;
}

std::string Sha256::hexDigest(const std::vector<std::uint8_t>& digest) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(digest.size() * 2U);
    for (std::size_t i = 0; i < digest.size(); ++i) {
        result[i * 2U] = kHex[(digest[i] >> 4) & 0x0fU];
        result[i * 2U + 1U] = kHex[digest[i] & 0x0fU];
    }
    return result;
}

std::string Sha256::hex(std::string_view data) {
    Sha256 hasher;
    hasher.update(data);
    return hexDigest(hasher.digest());
}

std::string Sha256::hex(const std::vector<std::uint8_t>& data) {
    Sha256 hasher;
    hasher.update(data);
    return hexDigest(hasher.digest());
}

} // namespace ss
