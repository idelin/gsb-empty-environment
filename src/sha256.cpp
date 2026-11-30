#include "tcg_attestation/attestation_verifier.h"

#include <cstring>

namespace tcg_attestation {
namespace {

constexpr uint32_t kSha256K[64] = {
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

uint32_t rotate_right(uint32_t value, uint32_t amount) {
    return (value >> amount) | (value << (32U - amount));
}

uint32_t load_big_endian_u32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24U) |
           (static_cast<uint32_t>(data[1]) << 16U) |
           (static_cast<uint32_t>(data[2]) << 8U) |
           static_cast<uint32_t>(data[3]);
}

void store_big_endian_u32(uint32_t value, uint8_t* data) {
    data[0] = static_cast<uint8_t>(value >> 24U);
    data[1] = static_cast<uint8_t>(value >> 16U);
    data[2] = static_cast<uint8_t>(value >> 8U);
    data[3] = static_cast<uint8_t>(value);
}

class Sha256Engine {
public:
    Sha256Engine() {
        reset();
    }

    void reset() {
        state_[0] = 0x6a09e667U;
        state_[1] = 0xbb67ae85U;
        state_[2] = 0x3c6ef372U;
        state_[3] = 0xa54ff53aU;
        state_[4] = 0x510e527fU;
        state_[5] = 0x9b05688cU;
        state_[6] = 0x1f83d9abU;
        state_[7] = 0x5be0cd19U;
        bit_length_low_ = 0U;
        bit_length_high_ = 0U;
        buffer_size_ = 0U;
    }

    void update(const uint8_t* data, size_t size) {
        if (data == nullptr || size == 0U) {
            return;
        }
        const uint64_t bit_increment = static_cast<uint64_t>(size) * 8U;
        const uint32_t previous_low = bit_length_low_;
        bit_length_low_ = static_cast<uint32_t>(bit_increment & 0xffffffffULL) + previous_low;
        if (bit_length_low_ < previous_low) {
            ++bit_length_high_;
        }
        bit_length_high_ += static_cast<uint32_t>(bit_increment >> 32U);

        if (buffer_size_ != 0U) {
            const size_t needed = 64U - buffer_size_;
            const size_t copied = size < needed ? size : needed;
            std::memcpy(buffer_ + buffer_size_, data, copied);
            buffer_size_ += static_cast<uint32_t>(copied);
            data += copied;
            size -= copied;
            if (buffer_size_ == 64U) {
                process_block(buffer_);
                buffer_size_ = 0U;
            }
        }
        while (size >= 64U) {
            process_block(data);
            data += 64U;
            size -= 64U;
        }
        if (size != 0U) {
            std::memcpy(buffer_, data, size);
            buffer_size_ = static_cast<uint32_t>(size);
        }
    }

    Sha256Digest finish() {
        uint64_t bit_length = (static_cast<uint64_t>(bit_length_high_) << 32U) |
                              static_cast<uint64_t>(bit_length_low_);
        uint8_t length_bytes[8] = {};
        for (int index = 7; index >= 0; --index) {
            length_bytes[static_cast<size_t>(index)] = static_cast<uint8_t>(bit_length & 0xffU);
            bit_length >>= 8U;
        }

        const uint8_t padding_0x80 = 0x80U;
        update(&padding_0x80, 1U);
        const uint8_t zero = 0U;
        while (buffer_size_ != 56U) {
            update(&zero, 1U);
        }
        update(length_bytes, sizeof(length_bytes));

        Sha256Digest digest{};
        for (size_t index = 0U; index < state_.size(); ++index) {
            store_big_endian_u32(state_[index], digest.data() + (index * 4U));
        }
        reset();
        return digest;
    }

private:
    void process_block(const uint8_t* block) {
        uint32_t words[64] = {};
        for (size_t index = 0U; index < 16U; ++index) {
            words[index] = load_big_endian_u32(block + (index * 4U));
        }
        for (size_t index = 16U; index < 64U; ++index) {
            const uint32_t small_sigma0 = rotate_right(words[index - 15U], 7U) ^
                                          rotate_right(words[index - 15U], 18U) ^
                                          (words[index - 15U] >> 3U);
            const uint32_t small_sigma1 = rotate_right(words[index - 2U], 17U) ^
                                          rotate_right(words[index - 2U], 19U) ^
                                          (words[index - 2U] >> 10U);
            words[index] = words[index - 16U] + small_sigma0 + words[index - 7U] + small_sigma1;
        }

        uint32_t working[8] = {};
        std::memcpy(working, state_.data(), sizeof(working));
        for (size_t index = 0U; index < 64U; ++index) {
            const uint32_t big_sigma1 = rotate_right(working[4], 6U) ^
                                        rotate_right(working[4], 11U) ^
                                        rotate_right(working[4], 25U);
            const uint32_t choose = (working[4] & working[5]) ^ ((~working[4]) & working[6]);
            const uint32_t temp1 = working[7] + big_sigma1 + choose + kSha256K[index] + words[index];
            const uint32_t big_sigma0 = rotate_right(working[0], 2U) ^
                                        rotate_right(working[0], 13U) ^
                                        rotate_right(working[0], 22U);
            const uint32_t majority = (working[0] & working[1]) ^
                                      (working[0] & working[2]) ^
                                      (working[1] & working[2]);
            const uint32_t temp2 = big_sigma0 + majority;

            working[7] = working[6];
            working[6] = working[5];
            working[5] = working[4];
            working[4] = working[3] + temp1;
            working[3] = working[2];
            working[2] = working[1];
            working[1] = working[0];
            working[0] = temp1 + temp2;
        }

        for (size_t index = 0U; index < state_.size(); ++index) {
            state_[index] += working[index];
        }
    }

    std::array<uint32_t, 8> state_{};
    uint8_t buffer_[64] = {};
    uint32_t buffer_size_ = 0U;
    uint32_t bit_length_low_ = 0U;
    uint32_t bit_length_high_ = 0U;
};

}  // namespace

Sha256Digest sha256(const uint8_t* data, size_t size) {
    Sha256Engine engine;
    if (size != 0U) {
        engine.update(data, size);
    }
    return engine.finish();
}

Sha256Digest sha256(const Bytes& data) {
    static const uint8_t empty_input = 0U;
    return sha256(data.empty() ? &empty_input : data.data(), data.size());
}

}  // namespace tcg_attestation
