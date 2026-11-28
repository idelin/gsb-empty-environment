#ifndef QUIC_GATEWAY_CRYPTO_HPP
#define QUIC_GATEWAY_CRYPTO_HPP

#include "quic_gateway/common.hpp"

#include <array>

namespace quic_gateway {

using Sha256Digest = std::array<Byte, 32>;

Sha256Digest sha256(ByteView message) noexcept;
Sha256Digest hmac_sha256(ByteView key, ByteView message) noexcept;

bool constant_time_equal(ByteView lhs, ByteView rhs) noexcept;

}  // namespace quic_gateway

#endif
