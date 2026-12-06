#pragma once

#include <array>
#include <cstdint>

#include "hdcp23/bytes.hpp"

namespace hdcp23 {

constexpr std::size_t kReceiverIdLength = 5;
constexpr std::size_t kCapsLength = 3;
constexpr std::size_t kRandom64Length = 8;
constexpr std::size_t kMasterKeyLength = 16;
constexpr std::size_t kSessionKeyLength = 16;
constexpr std::size_t kHPrimeLength = 32;
constexpr std::size_t kLPrimeLength = 32;
constexpr std::size_t kKdLength = 32;
constexpr std::size_t kDkeyLength = 16;

using ReceiverId = std::array<std::uint8_t, kReceiverIdLength>;
using Capabilities = std::array<std::uint8_t, kCapsLength>;
using Random64 = std::array<std::uint8_t, kRandom64Length>;
using Key128 = std::array<std::uint8_t, kMasterKeyLength>;
using Hmac256 = std::array<std::uint8_t, kHPrimeLength>;

ReceiverId receiver_id_from_u64(std::uint64_t value);
std::uint64_t receiver_id_to_u64(const ReceiverId& id);
Random64 random64_from_u64(std::uint64_t value);
std::uint64_t random64_to_u64(const Random64& value);

struct DeviceCertificate {
    ByteVector tbs;
    ByteVector signature;

    ByteVector encode() const;
    static DeviceCertificate decode(const ByteVector& bytes);
};

struct AkeInit {
    std::uint64_t r_tx = 0;
    Capabilities tx_caps{};

    ByteVector encode() const;
    static AkeInit decode(const ByteVector& bytes);
};

struct AkeSendCert {
    ReceiverId receiver_id{};
    DeviceCertificate certificate;
    std::uint64_t r_rx = 0;
    Capabilities rx_caps{};

    ByteVector encode() const;
    static AkeSendCert decode(const ByteVector& bytes);
};

struct AkeNoStoredKm {
    ByteVector encrypted_km;

    ByteVector encode() const;
    static AkeNoStoredKm decode(const ByteVector& bytes);
};

struct AkeStoredKm {
    Key128 e_kh_km{};
    Key128 m{};

    ByteVector encode() const;
    static AkeStoredKm decode(const ByteVector& bytes);
};

struct AkeSendHPrime {
    Hmac256 h_prime{};

    ByteVector encode() const;
    static AkeSendHPrime decode(const ByteVector& bytes);
};

struct LcInit {
    std::uint64_t r_n = 0;

    ByteVector encode() const;
    static LcInit decode(const ByteVector& bytes);
};

struct LcSendLPrime {
    Hmac256 l_prime{};

    ByteVector encode() const;
    static LcSendLPrime decode(const ByteVector& bytes);
};

struct SkeSendEks {
    Key128 e_ks{};
    std::uint64_t r_iv = 0;

    ByteVector encode() const;
    static SkeSendEks decode(const ByteVector& bytes);
};

}  // namespace hdcp23
