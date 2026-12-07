#pragma once

#include "test_framework.hpp"

#include <cstdint>
#include <stdexcept>

namespace nfctest {

// Test-only key exchange double: a small genuine Diffie-Hellman group over
// the Mersenne prime 2^61-1 with generator 2. It exercises the injected
// KEX callback contract (opaque public blobs carried in ACT frames and a
// shared secret fed to the HKDF) without pulling in a real ECDH stack.
class FakeDhKex : public nfcsec::IKeyExchange {
public:
    static constexpr std::uint64_t kPrime = (1ULL << 61) - 1;

    explicit FakeDhKex(std::uint64_t private_scalar) : private_(private_scalar) {
        public_ = encode_u64_be(pow_mod(2, private_, kPrime));
    }

    nfcsec::Bytes local_public() override { return public_; }

    nfcsec::Bytes shared_secret(const nfcsec::Bytes& peer_public) override {
        if (peer_public.size() != 8) {
            throw std::runtime_error("FakeDhKex expects an 8-byte public blob");
        }
        std::uint64_t peer = read_u64_be(peer_public.data());
        std::uint64_t z = pow_mod(peer, private_, kPrime);
        // Derive a full-length ECDH-style shared secret from the DH scalar.
        return nfcsec::sha256(encode_u64_be(z));
    }

    static std::uint64_t mul_mod(std::uint64_t a, std::uint64_t b,
                                 std::uint64_t mod) {
        return static_cast<std::uint64_t>(
            (static_cast<__uint128_t>(a) * b) % mod);
    }

    static std::uint64_t pow_mod(std::uint64_t base, std::uint64_t exponent,
                                 std::uint64_t mod) {
        std::uint64_t result = 1;
        base %= mod;
        while (exponent != 0) {
            if (exponent & 1U) result = mul_mod(result, base, mod);
            base = mul_mod(base, base, mod);
            exponent >>= 1;
        }
        return result;
    }

    static nfcsec::Bytes encode_u64_be(std::uint64_t value) {
        nfcsec::Bytes out(8);
        for (int i = 0; i < 8; ++i) {
            out[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFF);
        }
        return out;
    }

    static std::uint64_t read_u64_be(const std::uint8_t* p) {
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) value = (value << 8) | p[i];
        return value;
    }

private:
    std::uint64_t private_;
    nfcsec::Bytes public_;
};

// Deterministic xorshift RNG so challenge bytes are reproducible while
// remaining distinct across endpoints/seeds.
inline nfcsec::RandomFn deterministic_rng(std::uint64_t seed) {
    return [seed](std::size_t length) -> nfcsec::Bytes {
        nfcsec::Bytes out(length);
        std::uint64_t state = 0x9E3779B97F4A7C15ULL ^ (seed * 0xBF58476D1CE4E5B9ULL);
        for (std::size_t i = 0; i < length; ++i) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            out[i] = static_cast<std::uint8_t>((state >> ((i * 5) & 56)) & 0xFF);
        }
        return out;
    };
}

struct HandshakeFrames {
    nfcsec::Bytes act_req;
    nfcsec::Bytes act_res;
    nfcsec::Bytes vfy_req;
    nfcsec::Bytes vfy_res;
};

// A matched initiator/responder pair with independent deterministic KEX and
// RNG state. `seed` differentiates independent sessions (used by replay
// tests).
struct TestPair {
    FakeDhKex kex_initiator;
    FakeDhKex kex_responder;
    nfcsec::SecureChannel initiator;
    nfcsec::SecureChannel responder;

    explicit TestPair(std::uint64_t seed = 1)
        : kex_initiator(0x1000000000000000ULL ^ (seed * 0x9E3779B97F4A7C15ULL)),
          kex_responder(0x2000000000000000ULL ^ (seed * 0xD1B54A32D192ED03ULL)),
          initiator(make_config(nfcsec::Role::Initiator, kex_initiator, seed)),
          responder(make_config(nfcsec::Role::Responder, kex_responder,
                                seed ^ 0x5A5A5A5AULL)) {}

    static nfcsec::SessionConfig make_config(nfcsec::Role role,
                                             FakeDhKex& kex,
                                             std::uint64_t seed) {
        nfcsec::SessionConfig config;
        config.role = role;
        config.kex = nfcsec::kex_callbacks(kex);
        config.random = deterministic_rng(seed);
        return config;
    }
};

// Runs the complete ACT -> VFY handshake using the granular API and returns
// every wire frame for attack/replay tests.
inline HandshakeFrames run_handshake(nfcsec::SecureChannel& initiator,
                                    nfcsec::SecureChannel& responder) {
    HandshakeFrames frames;
    frames.act_req = initiator.start_activation();
    frames.act_res = responder.handle_act_request(frames.act_req);
    frames.vfy_req = initiator.handle_act_response(frames.act_res);
    frames.vfy_res = responder.handle_vfy_request(frames.vfy_req);
    initiator.handle_vfy_response(frames.vfy_res);
    return frames;
}

inline nfcsec::Bytes as_bytes(const std::string& text) {
    return nfcsec::Bytes(text.begin(), text.end());
}

}  // namespace nfctest
