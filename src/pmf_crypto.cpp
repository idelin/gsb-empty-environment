#include "pmf/pmf_engine.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace pmf {

namespace {

constexpr byte kAesSBox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
    0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
    0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
    0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
    0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
    0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
    0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
    0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
    0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
    0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

constexpr byte kRcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

constexpr byte kCcmCounterFlagsL2 = 0x01;
constexpr byte kCcmB0FlagsWithAadTag8L2 = 0x59;

byte xtime(byte value) {
    return static_cast<byte>((value << 1) ^ ((value & 0x80u) != 0 ? 0x1bu : 0x00u));
}

void xor_block(std::array<byte, 16>& state, const byte* block) {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] ^= block[i];
    }
}

void left_shift_block(const byte input[16], byte output[16]) {
    byte carry = 0;
    for (std::size_t i = 16; i > 0; --i) {
        const std::size_t index = i - 1;
        const byte next_carry = static_cast<byte>((input[index] >> 7) & 0x01u);
        output[index] = static_cast<byte>((input[index] << 1) | carry);
        carry = next_carry;
    }
    if (carry != 0) {
        output[15] ^= 0x87u;
    }
}

void write_be16(byte* value, std::uint16_t number) {
    value[0] = static_cast<byte>((number >> 8) & 0xffu);
    value[1] = static_cast<byte>(number & 0xffu);
}

void fill_counter_block(ccm_nonce nonce, std::uint16_t counter, std::array<byte, 16>& block) {
    block.fill(0);
    block[0] = kCcmCounterFlagsL2;
    std::copy(nonce.begin(), nonce.end(), block.begin() + 1);
    write_be16(block.data() + 14, counter);
}

} // namespace

Aes128::Aes128(const aes_key& key) {
    std::copy(key.begin(), key.end(), round_keys_.begin());

    for (std::size_t offset = 16; offset < round_keys_.size(); offset += 4) {
        byte temp[4] = {
            round_keys_[offset - 4],
            round_keys_[offset - 3],
            round_keys_[offset - 2],
            round_keys_[offset - 1]
        };

        if ((offset % 16) == 0) {
            const byte rotated = temp[0];
            temp[0] = kAesSBox[temp[1]];
            temp[1] = kAesSBox[temp[2]];
            temp[2] = kAesSBox[temp[3]];
            temp[3] = kAesSBox[rotated];
            temp[0] ^= kRcon[offset / 16];
        }

        for (std::size_t i = 0; i < 4; ++i) {
            round_keys_[offset + i] = round_keys_[offset - 16 + i] ^ temp[i];
        }
    }
}

void Aes128::encrypt_block(const byte input[16], byte output[16]) const {
    std::array<byte, 16> state{};
    std::copy(input, input + 16, state.begin());

    xor_block(state, round_keys_.data());

    for (int round = 1; round <= 10; ++round) {
        for (byte& value : state) {
            value = kAesSBox[value];
        }

        std::array<byte, 16> shifted{};
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                const int source_column = (column + row) % 4;
                shifted[static_cast<std::size_t>(row + 4 * column)] =
                    state[static_cast<std::size_t>(row + 4 * source_column)];
            }
        }
        state = shifted;

        if (round != 10) {
            std::array<byte, 16> mixed{};
            for (int column = 0; column < 4; ++column) {
                const byte a0 = state[4 * column];
                const byte a1 = state[4 * column + 1];
                const byte a2 = state[4 * column + 2];
                const byte a3 = state[4 * column + 3];
                mixed[4 * column] = static_cast<byte>(xtime(a0) ^ xtime(a1) ^ a1 ^ a2 ^ a3);
                mixed[4 * column + 1] = static_cast<byte>(a0 ^ xtime(a1) ^ xtime(a2) ^ a2 ^ a3);
                mixed[4 * column + 2] = static_cast<byte>(a0 ^ a1 ^ xtime(a2) ^ xtime(a3) ^ a3);
                mixed[4 * column + 3] = static_cast<byte>(xtime(a0) ^ a0 ^ a1 ^ a2 ^ xtime(a3));
            }
            state = mixed;
        }

        xor_block(state, round_keys_.data() + 16 * static_cast<std::size_t>(round));
    }

    std::copy(state.begin(), state.end(), output);
}

bytes aes_cmac_128(const aes_key& key, const byte* data, std::size_t length) {
    const Aes128 aes(key);

    std::array<byte, 16> zero_block{};
    std::array<byte, 16> zero_encrypted{};
    aes.encrypt_block(zero_block.data(), zero_encrypted.data());

    std::array<byte, 16> subkey1{};
    std::array<byte, 16> subkey2{};
    left_shift_block(zero_encrypted.data(), subkey1.data());
    left_shift_block(subkey1.data(), subkey2.data());

    std::array<byte, 16> mac{};
    const std::size_t full_blocks = length / 16;
    const std::size_t remainder = length % 16;

    auto process_block = [&](const byte* block) {
        std::array<byte, 16> input{};
        for (std::size_t i = 0; i < 16; ++i) {
            input[i] = mac[i] ^ block[i];
        }
        aes.encrypt_block(input.data(), mac.data());
    };

    if (length == 0) {
        for (std::size_t i = 0; i < 16; ++i) {
            mac[i] ^= subkey2[i];
        }
        aes.encrypt_block(mac.data(), mac.data());
        return bytes(mac.begin(), mac.end());
    }

    const std::size_t regular_blocks = (remainder == 0) ? full_blocks - 1 : full_blocks;
    for (std::size_t block = 0; block < regular_blocks; ++block) {
        process_block(data + block * 16);
    }

    std::array<byte, 16> last_block{};
    if (remainder == 0) {
        std::copy(data + (full_blocks - 1) * 16, data + full_blocks * 16, last_block.begin());
        for (std::size_t i = 0; i < 16; ++i) {
            last_block[i] ^= subkey1[i];
        }
    } else {
        std::copy(data + full_blocks * 16, data + length, last_block.begin());
        last_block[remainder] = 0x80;
        for (std::size_t i = 0; i < 16; ++i) {
            last_block[i] ^= subkey2[i];
        }
    }

    for (std::size_t i = 0; i < 16; ++i) {
        last_block[i] ^= mac[i];
    }
    aes.encrypt_block(last_block.data(), mac.data());

    return bytes(mac.begin(), mac.end());
}

bytes aes_cmac_128(const aes_key& key, const bytes& data) {
    return aes_cmac_128(key, data.empty() ? nullptr : data.data(), data.size());
}

bool constant_time_equal(const byte* left, const byte* right, std::size_t length) {
    byte difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<byte>(difference ^ static_cast<byte>(left[i] ^ right[i]));
    }
    return difference == 0;
}

namespace {

bytes ccm_cbc_mac(const Aes128& aes,
                  const ccm_nonce& nonce,
                  const bytes& aad,
                  const bytes& plaintext) {
    if (aad.size() >= 65280u || plaintext.size() > kMax48BitSequence >> 16) {
        return {};
    }

    std::array<byte, 16> b0{};
    b0[0] = kCcmB0FlagsWithAadTag8L2;
    std::copy(nonce.begin(), nonce.end(), b0.begin() + 1);
    write_be16(b0.data() + 14, static_cast<std::uint16_t>(plaintext.size()));

    bytes mac(16, 0);
    auto process = [&](const byte* block) {
        std::array<byte, 16> input{};
        for (std::size_t i = 0; i < 16; ++i) {
            input[i] = mac[i] ^ block[i];
        }
        aes.encrypt_block(input.data(), mac.data());
    };

    process(b0.data());

    bytes authenticated_data;
    if (!aad.empty()) {
        authenticated_data.push_back(0x00);
        authenticated_data.push_back(static_cast<byte>(aad.size() & 0xffu));
        authenticated_data.insert(authenticated_data.end(), aad.begin(), aad.end());
        while (authenticated_data.size() % 16 != 0) {
            authenticated_data.push_back(0);
        }
        for (std::size_t offset = 0; offset < authenticated_data.size(); offset += 16) {
            process(authenticated_data.data() + offset);
        }
    }

    bytes padded_plaintext = plaintext;
    while (padded_plaintext.size() % 16 != 0) {
        padded_plaintext.push_back(0);
    }
    for (std::size_t offset = 0; offset < padded_plaintext.size(); offset += 16) {
        process(padded_plaintext.data() + offset);
    }

    return mac;
}

bytes ccm_keystream(const Aes128& aes, const ccm_nonce& nonce, std::size_t length) {
    bytes stream;
    stream.reserve(length);
    std::array<byte, 16> block{};
    std::array<byte, 16> encrypted{};
    for (std::uint16_t counter = 1; stream.size() < length; ++counter) {
        fill_counter_block(nonce, counter, block);
        aes.encrypt_block(block.data(), encrypted.data());
        const std::size_t take = std::min<std::size_t>(16, length - stream.size());
        stream.insert(stream.end(), encrypted.begin(), encrypted.begin() + static_cast<std::ptrdiff_t>(take));
    }
    return stream;
}

} // namespace

bool ccm_seal_128(const aes_key& key,
                  const ccm_nonce& nonce,
                  const bytes& aad,
                  const bytes& plaintext,
                  bytes& ciphertext,
                  bytes& encrypted_tag) {
    const Aes128 aes(key);
    const bytes mac = ccm_cbc_mac(aes, nonce, aad, plaintext);
    if (mac.size() != 16) {
        return false;
    }

    ciphertext.resize(plaintext.size());
    const bytes keystream = ccm_keystream(aes, nonce, plaintext.size());
    for (std::size_t i = 0; i < plaintext.size(); ++i) {
        ciphertext[i] = static_cast<byte>(plaintext[i] ^ keystream[i]);
    }

    std::array<byte, 16> counter_zero{};
    std::array<byte, 16> s0{};
    fill_counter_block(nonce, 0, counter_zero);
    aes.encrypt_block(counter_zero.data(), s0.data());

    encrypted_tag.resize(kCcmpMicSize);
    for (std::size_t i = 0; i < kCcmpMicSize; ++i) {
        encrypted_tag[i] = static_cast<byte>(mac[i] ^ s0[i]);
    }
    return true;
}

bool ccm_open_128(const aes_key& key,
                  const ccm_nonce& nonce,
                  const bytes& aad,
                  const bytes& ciphertext,
                  const bytes& encrypted_tag,
                  bytes& plaintext) {
    if (encrypted_tag.size() != kCcmpMicSize) {
        return false;
    }

    const Aes128 aes(key);
    const bytes keystream = ccm_keystream(aes, nonce, ciphertext.size());
    bytes candidate_plaintext(ciphertext.size());
    for (std::size_t i = 0; i < ciphertext.size(); ++i) {
        candidate_plaintext[i] = static_cast<byte>(ciphertext[i] ^ keystream[i]);
    }

    const bytes mac = ccm_cbc_mac(aes, nonce, aad, candidate_plaintext);
    if (mac.size() != 16) {
        return false;
    }

    std::array<byte, 16> counter_zero{};
    std::array<byte, 16> s0{};
    fill_counter_block(nonce, 0, counter_zero);
    aes.encrypt_block(counter_zero.data(), s0.data());

    byte expected_tag[kCcmpMicSize];
    for (std::size_t i = 0; i < kCcmpMicSize; ++i) {
        expected_tag[i] = static_cast<byte>(mac[i] ^ s0[i]);
    }

    if (!constant_time_equal(expected_tag, encrypted_tag.data(), kCcmpMicSize)) {
        return false;
    }

    plaintext = std::move(candidate_plaintext);
    return true;
}

} // namespace pmf
