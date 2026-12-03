#pragma once

#include "eap_aka_prime/eap_aka_prime.hpp"

#include <cstring>

namespace eapaka_test {

using namespace eapaka;

class Sha256 {
public:
    Sha256() {
        state_[0] = 0x6a09e667U;
        state_[1] = 0xbb67ae85U;
        state_[2] = 0x3c6ef372U;
        state_[3] = 0xa54ff53aU;
        state_[4] = 0x510e527fU;
        state_[5] = 0x9b05688cU;
        state_[6] = 0x1f83d9abU;
        state_[7] = 0x5be0cd19U;
    }

    void update(const Byte* data, std::size_t length) {
        bit_length_ += static_cast<std::uint64_t>(length) * 8U;
        for (std::size_t i = 0; i < length; ++i) {
            buffer_[buffer_length_++] = data[i];
            if (buffer_length_ == 64) {
                transform(buffer_);
                buffer_length_ = 0;
            }
        }
    }

    FixedBytes<32> finalize() {
        buffer_[buffer_length_++] = 0x80;
        if (buffer_length_ > 56) {
            while (buffer_length_ < 64) {
                buffer_[buffer_length_++] = 0;
            }
            transform(buffer_);
            buffer_length_ = 0;
        }
        while (buffer_length_ < 56) {
            buffer_[buffer_length_++] = 0;
        }
        for (int i = 7; i >= 0; --i) {
            buffer_[56 + (7 - i)] =
                static_cast<Byte>((bit_length_ >> (i * 8)) & 0xffU);
        }
        transform(buffer_);

        FixedBytes<32> digest{};
        for (int i = 0; i < 8; ++i) {
            digest[i * 4] = static_cast<Byte>(state_[i] >> 24);
            digest[i * 4 + 1] = static_cast<Byte>(state_[i] >> 16);
            digest[i * 4 + 2] = static_cast<Byte>(state_[i] >> 8);
            digest[i * 4 + 3] = static_cast<Byte>(state_[i] & 0xffU);
        }
        return digest;
    }

private:
    static std::uint32_t rotr(std::uint32_t value, unsigned bits) {
        return (value >> bits) | (value << (32U - bits));
    }

    void transform(const Byte* block) {
        static const std::uint32_t kConstants[64] = {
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

        std::uint32_t words[64]{};
        for (unsigned i = 0; i < 16; ++i) {
            words[i] = load_be32(block + i * 4);
        }
        for (unsigned i = 16; i < 64; ++i) {
            const std::uint32_t x15 = words[i - 15];
            const std::uint32_t x2 = words[i - 2];
            const std::uint32_t sigma0 = rotr(x15, 7) ^ rotr(x15, 18) ^ (x15 >> 3);
            const std::uint32_t sigma1 = rotr(x2, 17) ^ rotr(x2, 19) ^ (x2 >> 10);
            words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (unsigned i = 0; i < 64; ++i) {
            const std::uint32_t sum1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const std::uint32_t choose = (e & f) ^ (~e & g);
            const std::uint32_t temp1 = h + sum1 + choose + kConstants[i] + words[i];
            const std::uint32_t sum0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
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

    std::uint32_t state_[8];
    Byte buffer_[64]{};
    std::size_t buffer_length_ = 0;
    std::uint64_t bit_length_ = 0;
};

inline FixedBytes<32> sha256(ByteView message) {
    Sha256 hash;
    hash.update(message.data, message.size);
    return hash.finalize();
}

inline FixedBytes<32> test_hmac_sha256(ByteView key, ByteView message) {
    Byte block_key[64]{};
    if (key.size > 64) {
        FixedBytes<32> shortened = sha256(key);
        std::memcpy(block_key, shortened.data(), shortened.size());
    } else if (key.size > 0) {
        std::memcpy(block_key, key.data, key.size);
    }

    Byte inner_pad[64];
    Byte outer_pad[64];
    for (std::size_t i = 0; i < 64; ++i) {
        inner_pad[i] = static_cast<Byte>(block_key[i] ^ 0x36U);
        outer_pad[i] = static_cast<Byte>(block_key[i] ^ 0x5cU);
    }

    Sha256 inner;
    inner.update(inner_pad, sizeof(inner_pad));
    inner.update(message.data, message.size);
    const FixedBytes<32> inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(outer_pad, sizeof(outer_pad));
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

inline bool test_hmac_callback(ByteView key, ByteView message, FixedBytes<32>& digest) {
    digest = test_hmac_sha256(key, message);
    return true;
}

inline HmacSha256Fn test_hmac() {
    return HmacSha256Fn{test_hmac_callback};
}

class DeterministicMilenage {
public:
    DeterministicMilenage() {
        master_key_ = hex_decode("000102030405060708090a0b0c0d0e0f");
    }

    Status challenge(const MilenageChallengeRequest& request, ChallengeVector& output) {
        output = ChallengeVector{};
        Status ak_status = derive_ak(request.rand, output.ak);
        if (!ak_status.ok()) return ak_status;

        output.ck = digest_bytes<16>("MILENAGE-CK", ByteView{request.rand});
        output.ik = digest_bytes<16>("MILENAGE-IK", ByteView{request.rand});
        FixedBytes<8> res = digest_bytes<8>("MILENAGE-RES", request.rand);
        output.res.assign(res.begin(), res.end());

        Bytes mac_message;
        append_label(mac_message, "MILENAGE-MAC-A");
        append_fixed(mac_message, request.rand);
        FixedBytes<6> sqn_bytes{};
        encode_sqn_bytes(request.sqn48, sqn_bytes.data());
        append_fixed(mac_message, sqn_bytes);
        FixedBytes<2> amf_bytes{};
        store_be16(amf_bytes.data(), request.amf);
        append_fixed(mac_message, amf_bytes);
        output.mac_a = digest_bytes<8>("MILENAGE-MAC-A", ByteView{mac_message});
        return Status::success();
    }

    Status derive_ak(const FixedBytes<16>& rand, FixedBytes<6>& ak) {
        FixedBytes<32> digest = digest_bytes<32>("MILENAGE-AK", ByteView{rand});
        std::copy(digest.begin(), digest.begin() + 6, ak.begin());
        return Status::success();
    }

    Status verify_auts(ByteView rand, ByteView auts, AutsRecovery& recovery) {
        if (rand.size != 16 || auts.size != kAutsLength) {
            return Status::failure(Error::InvalidAuts, "bad AUTS test input");
        }
        FixedBytes<6> ak{};
        FixedBytes<16> rand_fixed{};
        std::copy(rand.data, rand.data + rand.size, rand_fixed.begin());
        Status status = derive_ak(rand_fixed, ak);
        if (!status.ok()) return status;

        FixedBytes<6> sqn_bytes{};
        for (std::size_t i = 0; i < 6; ++i) {
            sqn_bytes[i] = static_cast<Byte>(auts.data[i] ^ ak[i]);
        }
        recovery.sqn_ms = sqn_bytes;

        Bytes mac_message;
        append_label(mac_message, "MILENAGE-MAC-S");
        append_raw(mac_message, rand);
        append_fixed(mac_message, sqn_bytes);
        FixedBytes<8> expected = digest_bytes<8>("MILENAGE-MAC-S", ByteView{mac_message});
        recovery.mac_valid = constant_time_equal(expected.data(), auts.data + 6, 8);
        return Status::success();
    }

    Status generate_auts(const FixedBytes<16>& rand, std::uint64_t local_sqn,
                         FixedBytes<14>& auts) {
        FixedBytes<6> ak{};
        Status status = derive_ak(rand, ak);
        if (!status.ok()) return status;

        FixedBytes<6> sqn_bytes{};
        encode_sqn_bytes(local_sqn, sqn_bytes.data());
        for (std::size_t i = 0; i < 6; ++i) {
            auts[i] = static_cast<Byte>(sqn_bytes[i] ^ ak[i]);
        }

        Bytes mac_message;
        append_label(mac_message, "MILENAGE-MAC-S");
        append_fixed(mac_message, rand);
        append_fixed(mac_message, sqn_bytes);
        FixedBytes<8> mac_s = digest_bytes<8>("MILENAGE-MAC-S", ByteView{mac_message});
        std::copy(mac_s.begin(), mac_s.end(), auts.begin() + 6);
        return Status::success();
    }

    MilenageChallengeFn challenge_callback() {
        return [this](const MilenageChallengeRequest& request, ChallengeVector& out) {
            return challenge(request, out);
        };
    }

    MilenageAkFn ak_callback() {
        return [this](const FixedBytes<16>& rand, FixedBytes<6>& ak) {
            return derive_ak(rand, ak);
        };
    }

    MilenageResyncFn resync_callback() {
        return [this](ByteView rand, ByteView auts, AutsRecovery& recovery) {
            return verify_auts(rand, auts, recovery);
        };
    }

    MilenageAutsGeneratorFn auts_generator_callback() {
        return [this](const FixedBytes<16>& rand, std::uint64_t local_sqn,
                      FixedBytes<14>& auts) {
            return generate_auts(rand, local_sqn, auts);
        };
    }

private:
    static void append_label(Bytes& message, const char* label) {
        message.insert(message.end(), label, label + std::strlen(label));
    }

    static void append_raw(Bytes& message, ByteView value) {
        message.insert(message.end(), value.data, value.data + value.size);
    }

    template <std::size_t N>
    static void append_fixed(Bytes& message, const FixedBytes<N>& value) {
        message.insert(message.end(), value.begin(), value.end());
    }

    template <std::size_t N = 32>
    FixedBytes<N> digest_bytes(const char* label, ByteView message) {
        Bytes input;
        append_label(input, label);
        append_raw(input, message);
        FixedBytes<32> digest = test_hmac_sha256(ByteView{master_key_}, ByteView{input});
        FixedBytes<N> result{};
        std::copy(digest.begin(), digest.begin() + N, result.begin());
        return result;
    }

    Bytes master_key_;
};

}  // namespace eapaka_test
