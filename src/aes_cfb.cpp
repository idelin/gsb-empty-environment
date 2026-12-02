#include "zrtp/aes_cfb.hpp"

#include <algorithm>

namespace zrtp {

namespace {

constexpr std::uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67,
    0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59,
    0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7,
    0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1,
    0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05,
    0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83,
    0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29,
    0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef, 0xaa,
    0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c,
    0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc,
    0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19,
    0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee,
    0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49,
    0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4,
    0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6,
    0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70,
    0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9,
    0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e,
    0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1,
    0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0,
    0x54, 0xbb, 0x16};

constexpr std::uint8_t kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08,
                                    0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

std::uint8_t xtime(std::uint8_t value) noexcept {
    return static_cast<std::uint8_t>((value << 1) ^
                                     ((value & 0x80u) ? 0x1Bu : 0u));
}

std::uint8_t multiply(std::uint8_t lhs, std::uint8_t rhs) noexcept {
    std::uint8_t result = 0;
    while (rhs != 0) {
        if (rhs & 1u) result ^= lhs;
        lhs = xtime(lhs);
        rhs >>= 1;
    }
    return result;
}

class AesKeySchedule {
public:
    explicit AesKeySchedule(ByteView key) {
        if (key.size() == 16) {
            nk_ = 4;
            rounds_ = 10;
        } else if (key.size() == 32) {
            nk_ = 8;
            rounds_ = 14;
        } else {
            valid_ = false;
            return;
        }
        const std::size_t total_words = 4 * (rounds_ + 1);
        words_.resize(total_words);
        for (std::size_t i = 0; i < nk_; ++i) {
            words_[i] = (static_cast<std::uint32_t>(key[4 * i]) << 24) |
                        (static_cast<std::uint32_t>(key[4 * i + 1]) << 16) |
                        (static_cast<std::uint32_t>(key[4 * i + 2]) << 8) |
                        static_cast<std::uint32_t>(key[4 * i + 3]);
        }
        for (std::size_t i = nk_; i < total_words; ++i) {
            std::uint32_t temp = words_[i - 1];
            if (i % nk_ == 0) {
                temp = sub_word(rotate_word(temp)) ^
                       (static_cast<std::uint32_t>(kRcon[i / nk_]) << 24);
            } else if (nk_ > 6 && i % nk_ == 4) {
                temp = sub_word(temp);
            }
            words_[i] = words_[i - nk_] ^ temp;
        }
        valid_ = true;
    }

    bool valid() const noexcept { return valid_; }
    std::size_t rounds() const noexcept { return rounds_; }
    std::uint32_t word(std::size_t index) const noexcept {
        return words_[index];
    }

private:
    static std::uint32_t rotate_word(std::uint32_t value) noexcept {
        return (value << 8) | (value >> 24);
    }
    static std::uint32_t sub_word(std::uint32_t value) noexcept {
        const std::uint8_t a = kSbox[(value >> 24) & 0xFFu];
        const std::uint8_t b = kSbox[(value >> 16) & 0xFFu];
        const std::uint8_t c = kSbox[(value >> 8) & 0xFFu];
        const std::uint8_t d = kSbox[value & 0xFFu];
        return (static_cast<std::uint32_t>(a) << 24) |
               (static_cast<std::uint32_t>(b) << 16) |
               (static_cast<std::uint32_t>(c) << 8) |
               static_cast<std::uint32_t>(d);
    }

    std::size_t nk_ = 0;
    std::size_t rounds_ = 0;
    bool valid_ = false;
    std::vector<std::uint32_t> words_;
};

void add_round_key(std::array<std::uint8_t, 16>& state,
                   const AesKeySchedule& schedule, std::size_t round) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        const std::uint32_t word = schedule.word(round * 4 + column);
        state[4 * column] ^= static_cast<std::uint8_t>(word >> 24);
        state[4 * column + 1] ^= static_cast<std::uint8_t>(word >> 16);
        state[4 * column + 2] ^= static_cast<std::uint8_t>(word >> 8);
        state[4 * column + 3] ^= static_cast<std::uint8_t>(word);
    }
}

void sub_bytes(std::array<std::uint8_t, 16>& state) noexcept {
    for (auto& byte : state) byte = kSbox[byte];
}

void shift_rows(std::array<std::uint8_t, 16>& state) noexcept {
    std::array<std::uint8_t, 16> copy = state;
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[4 * column + row] = copy[4 * ((column + row) & 3u) + row];
        }
    }
}

void mix_columns(std::array<std::uint8_t, 16>& state) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        const std::uint8_t* input = state.data() + 4 * column;
        const std::uint8_t a0 = input[0];
        const std::uint8_t a1 = input[1];
        const std::uint8_t a2 = input[2];
        const std::uint8_t a3 = input[3];
        state[4 * column] =
            static_cast<std::uint8_t>(multiply(a0, 2) ^ multiply(a1, 3) ^ a2 ^ a3);
        state[4 * column + 1] =
            static_cast<std::uint8_t>(a0 ^ multiply(a1, 2) ^ multiply(a2, 3) ^ a3);
        state[4 * column + 2] =
            static_cast<std::uint8_t>(a0 ^ a1 ^ multiply(a2, 2) ^ multiply(a3, 3));
        state[4 * column + 3] =
            static_cast<std::uint8_t>(multiply(a0, 3) ^ a1 ^ a2 ^ multiply(a3, 2));
    }
}

}  // namespace

Result<std::array<std::uint8_t, 16>> aes_encrypt_block(ByteView key,
                                                       ByteView block) {
    if (block.size() != 16) {
        return Result<std::array<std::uint8_t, 16>>::failure(
            ErrorCode::InvalidAlgorithm, "AES block must be 16 bytes");
    }
    AesKeySchedule schedule(key);
    if (!schedule.valid()) {
        return Result<std::array<std::uint8_t, 16>>::failure(
            ErrorCode::InvalidAlgorithm, "AES key must be 16 or 32 bytes");
    }
    std::array<std::uint8_t, 16> state{};
    std::copy(block.begin(), block.end(), state.begin());
    add_round_key(state, schedule, 0);
    for (std::size_t round = 1; round < schedule.rounds(); ++round) {
        sub_bytes(state);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, schedule, round);
    }
    sub_bytes(state);
    shift_rows(state);
    add_round_key(state, schedule, schedule.rounds());
    return Result<std::array<std::uint8_t, 16>>::success(state);
}

Result<Bytes> aes_cfb128_decrypt(ByteView key,
                                const std::array<std::uint8_t, 16>& iv,
                                ByteView ciphertext) {
    std::array<std::uint8_t, 16> feedback = iv;
    Bytes plaintext(ciphertext.size());
    std::size_t offset = 0;
    while (offset < ciphertext.size()) {
        auto stream = aes_encrypt_block(key, ByteView(feedback));
        if (!stream) return Result<Bytes>(stream.error());
        const std::size_t chunk =
            std::min<std::size_t>(16, ciphertext.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            plaintext[offset + i] =
                static_cast<std::uint8_t>(ciphertext[offset + i] ^
                                          stream.value()[i]);
        }
        if (chunk == 16) {
            std::copy(ciphertext.begin() + static_cast<std::ptrdiff_t>(offset),
                      ciphertext.begin() +
                          static_cast<std::ptrdiff_t>(offset + 16),
                      feedback.begin());
        }
        offset += chunk;
    }
    return Result<Bytes>::success(std::move(plaintext));
}

Result<Bytes> aes_cfb128_encrypt(ByteView key,
                                const std::array<std::uint8_t, 16>& iv,
                                ByteView plaintext) {
    std::array<std::uint8_t, 16> feedback = iv;
    Bytes ciphertext(plaintext.size());
    std::size_t offset = 0;
    while (offset < plaintext.size()) {
        auto stream = aes_encrypt_block(key, ByteView(feedback));
        if (!stream) return Result<Bytes>(stream.error());
        const std::size_t chunk =
            std::min<std::size_t>(16, plaintext.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            ciphertext[offset + i] =
                static_cast<std::uint8_t>(plaintext[offset + i] ^
                                          stream.value()[i]);
        }
        if (chunk == 16) {
            std::copy(ciphertext.begin() + static_cast<std::ptrdiff_t>(offset),
                      ciphertext.begin() +
                          static_cast<std::ptrdiff_t>(offset + 16),
                      feedback.begin());
        }
        offset += chunk;
    }
    return Result<Bytes>::success(std::move(ciphertext));
}

}  // namespace zrtp
