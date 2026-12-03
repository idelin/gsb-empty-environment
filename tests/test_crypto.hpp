#pragma once

#include "aes_ccm.hpp"
#include "matter_case/crypto.hpp"

#include <array>
#include <cstring>
#include <optional>

namespace matter_case::test_support {

class Sha256 {
public:
    static Bytes hash(ByteView input) {
        Sha256 hasher;
        hasher.update(input.data, input.size);
        Bytes digest(32);
        hasher.final(digest.data());
        return digest;
    }

    void update(const uint8_t* data, size_t length) {
        for (size_t i = 0; i < length; ++i) {
            buffer_[buffer_length_++] = data[i];
            if (buffer_length_ == 64) {
                transform(buffer_.data());
                bit_length_ += 512;
                buffer_length_ = 0;
            }
        }
    }

    void final(uint8_t output[32]) {
        uint64_t total_bits = bit_length_ + static_cast<uint64_t>(buffer_length_) * 8;
        buffer_[buffer_length_++] = 0x80;
        if (buffer_length_ > 56) {
            while (buffer_length_ < 64) buffer_[buffer_length_++] = 0;
            transform(buffer_.data());
            buffer_length_ = 0;
        }
        while (buffer_length_ < 56) buffer_[buffer_length_++] = 0;
        for (int i = 7; i >= 0; --i)
            buffer_[buffer_length_++] = static_cast<uint8_t>((total_bits >> (8 * i)) & 0xff);
        transform(buffer_.data());
        for (size_t i = 0; i < 8; ++i) {
            writeBe32(output + i * 4, state_[i]);
        }
    }

private:
    static uint32_t rotr(uint32_t value, uint32_t amount) {
        return (value >> amount) | (value << (32 - amount));
    }

    static void writeBe32(uint8_t* output, uint32_t value) {
        output[0] = static_cast<uint8_t>((value >> 24) & 0xff);
        output[1] = static_cast<uint8_t>((value >> 16) & 0xff);
        output[2] = static_cast<uint8_t>((value >> 8) & 0xff);
        output[3] = static_cast<uint8_t>(value & 0xff);
    }

    void transform(const uint8_t block[64]) {
        static const uint32_t kConstants[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
            0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
            0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
            0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
            0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
            0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
            0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
            0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
            0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

        uint32_t words[64];
        for (size_t i = 0; i < 16; ++i)
            words[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                       (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<uint32_t>(block[i * 4 + 3]);
        for (size_t i = 16; i < 64; ++i) {
            uint32_t x = words[i - 2];
            uint32_t s0 = rotr(x, 17) ^ rotr(x, 19) ^ (x >> 10);
            uint32_t y = words[i - 15];
            uint32_t s1 = rotr(y, 7) ^ rotr(y, 18) ^ (y >> 3);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }

        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (size_t i = 0; i < 64; ++i) {
            uint32_t sum1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t choose = (e & f) ^ ((~e) & g);
            uint32_t temp1 = h + sum1 + choose + kConstants[i] + words[i];
            uint32_t sum0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = sum0 + majority;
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

    std::array<uint32_t, 8> state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<uint8_t, 64> buffer_{};
    size_t buffer_length_ = 0;
    uint64_t bit_length_ = 0;
};

class MockCrypto {
public:
    CryptoCallbacks callbacks() {
        CryptoCallbacks callbacks;
        callbacks.random_bytes = [this](uint8_t* output, size_t length) {
            return randomBytes(output, length);
        };
        callbacks.sha256 = [](ByteView data) { return Sha256::hash(data); };
        callbacks.hmac_sha256 = [this](ByteView key, const std::vector<ByteView>& parts) {
            return hmacSha256(key, parts);
        };
        callbacks.hkdf_sha256 = [this](ByteView ikm, ByteView salt, ByteView info,
                                       size_t length) {
            return hkdfSha256(ikm, salt, info, length);
        };
        callbacks.generate_p256_keypair = [this]() -> Result<EcdhKeyPair> {
            EcdhKeyPair pair;
            pair.private_key.resize(kP256PrivateKeyLength);
            if (!randomBytes(pair.private_key.data(), pair.private_key.size()))
                return Result<EcdhKeyPair>(ErrorCode::CryptoFailed);
            pair.public_key = mockPublicKey(pair.private_key);
            return pair;
        };
        callbacks.ecdh_p256 = [this](ByteView private_key, ByteView peer_public) {
            return mockEcdh(private_key, peer_public);
        };
        callbacks.ecdsa_p256_sha256_sign = [this](ByteView private_key, ByteView message) {
            Bytes public_key = mockPublicKey(
                Bytes(private_key.data, private_key.data + private_key.size));
            return hmacSha256(ByteView(public_key), {message});
        };
        callbacks.ecdsa_p256_sha256_verify = [this](ByteView public_key, ByteView message,
                                                     ByteView signature) {
            Bytes expected = hmacSha256(public_key, {message});
            return constantTimeEqual(ByteView(expected), signature);
        };
        callbacks.aes_128_ccm_seal = [](ByteView key, ByteView nonce, ByteView aad,
                                             ByteView plaintext) {
            return Aes128Ccm::seal(key, nonce, aad, plaintext);
        };
        callbacks.aes_128_ccm_open = [](ByteView key, ByteView nonce, ByteView aad,
                                             ByteView sealed) {
            return Aes128Ccm::open(key, nonce, aad, sealed);
        };
        return callbacks;
    }

    bool randomBytes(uint8_t* output, size_t length) {
        size_t offset = 0;
        while (offset < length) {
            uint64_t value = nextRandomWord();
            for (size_t i = 0; i < 8 && offset < length; ++i) {
                output[offset++] = static_cast<uint8_t>(value & 0xff);
                value >>= 8;
            }
        }
        return true;
    }

    Bytes hmacSha256(ByteView key, const std::vector<ByteView>& parts) const {
        Bytes normalized_key(64, 0);
        if (key.size > 64) {
            Bytes digest = Sha256::hash(key);
            std::copy(digest.begin(), digest.end(), normalized_key.begin());
        } else if (key.data != nullptr && key.size != 0) {
            std::copy(key.data, key.data + key.size, normalized_key.begin());
        }

        Bytes inner_padding(64), outer_padding(64);
        for (size_t i = 0; i < 64; ++i) {
            inner_padding[i] = normalized_key[i] ^ 0x36;
            outer_padding[i] = normalized_key[i] ^ 0x5c;
        }

        Sha256 inner;
        inner.update(inner_padding.data(), inner_padding.size());
        for (const ByteView& part : parts) inner.update(part.data, part.size);
        Bytes inner_digest(32);
        inner.final(inner_digest.data());

        Sha256 outer;
        outer.update(outer_padding.data(), outer_padding.size());
        outer.update(inner_digest.data(), inner_digest.size());
        Bytes mac(32);
        outer.final(mac.data());
        return mac;
    }

    Bytes hkdfSha256(ByteView ikm, ByteView salt, ByteView info, size_t length) const {
        Bytes salt_bytes;
        if (salt.size == 0) salt_bytes.assign(32, 0);
        else salt_bytes = Bytes(salt.data, salt.data + salt.size);
        Bytes prk = hmacSha256(ByteView(salt_bytes), {ikm});

        Bytes output;
        Bytes previous;
        uint8_t counter = 1;
        while (output.size() < length) {
            Bytes block = hmacSha256(ByteView(prk),
                                     {ByteView(previous), info, ByteView(&counter, 1)});
            output.insert(output.end(), block.begin(), block.end());
            previous = std::move(block);
            ++counter;
        }
        output.resize(length);
        return output;
    }

    static Bytes mockPublicKey(const Bytes& private_key) {
        Bytes x = Sha256::hash(concatBytes(
            {ByteView("mock-p256-public-x-v1"), ByteView(private_key), ByteView("x")}));
        Bytes y = Sha256::hash(concatBytes(
            {ByteView("mock-p256-public-y-v1"), ByteView(private_key), ByteView("y")}));
        Bytes public_key;
        public_key.reserve(65);
        public_key.push_back(0x04);
        public_key.insert(public_key.end(), x.begin(), x.end());
        public_key.insert(public_key.end(), y.begin(), y.end());
        return public_key;
    }

    Bytes mockEcdh(ByteView private_key, ByteView peer_public) const {
        Bytes local_public = mockPublicKey(
            Bytes(private_key.data, private_key.data + private_key.size));
        Bytes remote_public(peer_public.data, peer_public.data + peer_public.size);
        const Bytes& first = local_public < remote_public ? local_public : remote_public;
        const Bytes& second = local_public < remote_public ? remote_public : local_public;
        return Sha256::hash(
            concatBytes({ByteView("mock-ecdh-p256-v1"), ByteView(first), ByteView(second)}));
    }

private:
    uint64_t nextRandomWord() {
        uint64_t x = random_state_;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        random_state_ = x;
        return x;
    }

    uint64_t random_state_ = 0x123456789abcdef0ULL;
};

}  // namespace matter_case::test_support
