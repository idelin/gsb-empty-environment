#pragma once

#include "tcp_ao/address.hpp"
#include "tcp_ao/byte_span.hpp"
#include "tcp_ao/crypto.hpp"
#include "tcp_ao/mkt.hpp"
#include "tcp_ao/packet.hpp"
#include "tcp_ao/session.hpp"
#include "tcp_ao/sne.hpp"

// Embeddable, standard-library-only C++17 implementation of TCP-AO
// (RFC 5925) with RFC 5926 HMAC-SHA-1-96 / AES-128-CMAC-96 key derivation
// and MAC algorithms.
namespace tcp_ao {

inline constexpr const char* library_version() {
    return "1.0.0";
}

} // namespace tcp_ao
