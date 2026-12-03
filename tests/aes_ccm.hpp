#pragma once

#include "matter_case/bytes.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

namespace matter_case::test_support {

class Aes128Ccm {
public:
    static void encryptBlock(const uint8_t input[16], uint8_t output[16],
                             const uint8_t round_keys[176]) {
        uint8_t state[16];
        std::memcpy(state, input, 16);
        addRoundKey(state, round_keys);

        for (int round = 1; round < 10; ++round) {
            subBytes(state);
            shiftRows(state);
            mixColumns(state);
            addRoundKey(state, round_keys + round * 16);
        }
        subBytes(state);
        shiftRows(state);
        addRoundKey(state, round_keys + 160);
        std::memcpy(output, state, 16);
    }

    static Bytes encryptBlockWithKey(ByteView key, ByteView input) {
        uint8_t round_keys[176];
        expandKey(key, round_keys);
        uint8_t output[16];
        encryptBlock(input.data, output, round_keys);
        return bytesFrom(output, sizeof(output));
    }

    static Bytes seal(ByteView key, ByteView nonce, ByteView aad, ByteView plaintext,
                      size_t tag_length = 16) {
        if (key.size != 16 || nonce.size < 7 || nonce.size > 13 || tag_length != 16)
            return {};

        uint8_t round_keys[176];
        expandKey(key, round_keys);
        const size_t length_field_size = 15 - nonce.size;

        uint8_t b0[16] = {};
        b0[0] = static_cast<uint8_t>((aad.size > 0 ? 0x40 : 0x00) |
                                    (((tag_length - 2) / 2) << 3) |
                                    (length_field_size - 1));
        std::memcpy(b0 + 1, nonce.data, nonce.size);
        encodeLength(b0 + 16 - length_field_size, length_field_size, plaintext.size);

        uint8_t mac[16];
        encryptBlock(b0, mac, round_keys);
        updateCbcMac(mac, round_keys, buildAadBlob(aad));
        updateCbcMac(mac, round_keys, ByteView(plaintext.data, plaintext.size));

        Bytes tag_zero_counter = counterBlock(nonce, length_field_size, 0);
        uint8_t tag_mask[16];
        encryptBlock(tag_zero_counter.data(), tag_mask, round_keys);
        Bytes tag(tag_length);
        for (size_t i = 0; i < tag_length; ++i) tag[i] = mac[i] ^ tag_mask[i];

        Bytes ciphertext(plaintext.size);
        size_t offset = 0;
        uint64_t counter = 1;
        while (offset < plaintext.size) {
            Bytes counter_block = counterBlock(nonce, length_field_size, counter++);
            uint8_t keystream[16];
            encryptBlock(counter_block.data(), keystream, round_keys);
            size_t take = std::min<size_t>(16, plaintext.size - offset);
            for (size_t i = 0; i < take; ++i)
                ciphertext[offset + i] = plaintext.data[offset + i] ^ keystream[i];
            offset += take;
        }

        Bytes sealed = ciphertext;
        sealed.insert(sealed.end(), tag.begin(), tag.end());
        return sealed;
    }

    static std::optional<Bytes> open(ByteView key, ByteView nonce, ByteView aad,
                                     ByteView sealed, size_t tag_length = 16) {
        if (key.size != 16 || nonce.size < 7 || nonce.size > 13 || sealed.size < tag_length ||
            tag_length != 16)
            return std::nullopt;

        uint8_t round_keys[176];
        expandKey(key, round_keys);
        const size_t length_field_size = 15 - nonce.size;
        const size_t ciphertext_length = sealed.size - tag_length;
        ByteView ciphertext(sealed.data, ciphertext_length);
        ByteView received_tag(sealed.data + ciphertext_length, tag_length);

        Bytes plaintext(ciphertext_length);
        size_t offset = 0;
        uint64_t counter = 1;
        while (offset < ciphertext_length) {
            Bytes counter_block = counterBlock(nonce, length_field_size, counter++);
            uint8_t keystream[16];
            encryptBlock(counter_block.data(), keystream, round_keys);
            size_t take = std::min<size_t>(16, ciphertext_length - offset);
            for (size_t i = 0; i < take; ++i)
                plaintext[offset + i] = ciphertext.data[offset + i] ^ keystream[i];
            offset += take;
        }

        uint8_t b0[16] = {};
        b0[0] = static_cast<uint8_t>((aad.size > 0 ? 0x40 : 0x00) |
                                    (((tag_length - 2) / 2) << 3) |
                                    (length_field_size - 1));
        std::memcpy(b0 + 1, nonce.data, nonce.size);
        encodeLength(b0 + 16 - length_field_size, length_field_size, ciphertext_length);

        uint8_t mac[16];
        encryptBlock(b0, mac, round_keys);
        updateCbcMac(mac, round_keys, buildAadBlob(aad));
        updateCbcMac(mac, round_keys, ByteView(plaintext.data(), plaintext.size()));

        Bytes tag_zero_counter = counterBlock(nonce, length_field_size, 0);
        uint8_t tag_mask[16];
        encryptBlock(tag_zero_counter.data(), tag_mask, round_keys);

        uint8_t expected_tag[16];
        for (size_t i = 0; i < tag_length; ++i) expected_tag[i] = mac[i] ^ tag_mask[i];
        if (!constantTimeEqual(ByteView(expected_tag, tag_length), received_tag))
            return std::nullopt;
        return plaintext;
    }

private:
    static const uint8_t sbox_[256];
    static const uint8_t rcon_[11];

    static uint8_t xtime(uint8_t value) {
        return static_cast<uint8_t>((value << 1) ^ ((value & 0x80) ? 0x1b : 0x00));
    }

    static void addRoundKey(uint8_t state[16], const uint8_t round_key[16]) {
        for (size_t i = 0; i < 16; ++i) state[i] ^= round_key[i];
    }

    static void subBytes(uint8_t state[16]) {
        for (size_t i = 0; i < 16; ++i) state[i] = sbox_[state[i]];
    }

    static void shiftRows(uint8_t state[16]) {
        uint8_t next[16];
        for (uint8_t row = 0; row < 4; ++row) {
            for (uint8_t column = 0; column < 4; ++column) {
                uint8_t source_column = static_cast<uint8_t>((column + row) % 4);
                next[row + 4 * column] = state[row + 4 * source_column];
            }
        }
        std::memcpy(state, next, 16);
    }

    static void mixColumns(uint8_t state[16]) {
        uint8_t next[16];
        for (uint8_t column = 0; column < 4; ++column) {
            uint8_t a0 = state[0 + 4 * column];
            uint8_t a1 = state[1 + 4 * column];
            uint8_t a2 = state[2 + 4 * column];
            uint8_t a3 = state[3 + 4 * column];
            next[0 + 4 * column] = static_cast<uint8_t>(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
            next[1 + 4 * column] = static_cast<uint8_t>(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
            next[2 + 4 * column] = static_cast<uint8_t>(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
            next[3 + 4 * column] = static_cast<uint8_t>((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
        }
        std::memcpy(state, next, 16);
    }

    static void expandKey(ByteView key, uint8_t round_keys[176]) {
        std::memcpy(round_keys, key.data, 16);
        for (int word = 4; word < 44; ++word) {
            uint8_t temp[4] = {round_keys[(word - 1) * 4], round_keys[(word - 1) * 4 + 1],
                               round_keys[(word - 1) * 4 + 2], round_keys[(word - 1) * 4 + 3]};
            if (word % 4 == 0) {
                uint8_t rotated = temp[0];
                temp[0] = sbox_[temp[1]];
                temp[1] = sbox_[temp[2]];
                temp[2] = sbox_[temp[3]];
                temp[3] = sbox_[rotated];
                temp[0] ^= rcon_[word / 4];
            }
            for (size_t i = 0; i < 4; ++i)
                round_keys[word * 4 + i] = round_keys[(word - 4) * 4 + i] ^ temp[i];
        }
    }

    static void encodeLength(uint8_t* output, size_t length_bytes, uint64_t value) {
        for (size_t i = 0; i < length_bytes; ++i)
            output[i] = static_cast<uint8_t>((value >> (8 * (length_bytes - 1 - i))) & 0xff);
    }

    static Bytes counterBlock(ByteView nonce, size_t length_field_size, uint64_t counter) {
        Bytes block(16, 0);
        block[0] = static_cast<uint8_t>(length_field_size - 1);
        std::memcpy(block.data() + 1, nonce.data, nonce.size);
        encodeLength(block.data() + 16 - length_field_size, length_field_size, counter);
        return block;
    }

    static Bytes buildAadBlob(ByteView aad) {
        if (aad.size == 0) return {};
        Bytes blob;
        if (aad.size < 0xff00) {
            blob.push_back(static_cast<uint8_t>((aad.size >> 8) & 0xff));
            blob.push_back(static_cast<uint8_t>(aad.size & 0xff));
        } else if (aad.size < 0x100000000ULL) {
            blob.push_back(0xff);
            blob.push_back(0xfe);
            uint8_t length_bytes[4];
            encodeLength(length_bytes, sizeof(length_bytes), aad.size);
            blob.insert(blob.end(), length_bytes, length_bytes + sizeof(length_bytes));
        } else {
            blob.push_back(0xff);
            blob.push_back(0xff);
            uint8_t length_bytes[8];
            encodeLength(length_bytes, sizeof(length_bytes), aad.size);
            blob.insert(blob.end(), length_bytes, length_bytes + sizeof(length_bytes));
        }
        blob.insert(blob.end(), aad.data, aad.data + aad.size);
        return blob;
    }

    static void updateCbcMac(uint8_t mac[16], const uint8_t round_keys[176], ByteView data) {
        size_t offset = 0;
        while (data.size - offset >= 16) {
            for (size_t i = 0; i < 16; ++i) mac[i] ^= data.data[offset + i];
            encryptBlock(mac, mac, round_keys);
            offset += 16;
        }
        if (offset < data.size) {
            uint8_t block[16] = {};
            size_t remaining = data.size - offset;
            std::memcpy(block, data.data + offset, remaining);
            for (size_t i = 0; i < 16; ++i) mac[i] ^= block[i];
            encryptBlock(mac, mac, round_keys);
        }
    }
};

const uint8_t Aes128Ccm::sbox_[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7,
    0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf,
    0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5,
    0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
    0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e,
    0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef,
    0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff,
    0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d,
    0x64, 0x5d, 0x19, 0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee,
    0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5,
    0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e,
    0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e,
    0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55,
    0x28, 0xdf, 0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16};

const uint8_t Aes128Ccm::rcon_[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10,
                                      0x20, 0x40, 0x80, 0x1b, 0x36};

}  // namespace matter_case::test_support
