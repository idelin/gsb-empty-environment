#pragma once

#include "gsb/mesh/ccm.hpp"
#include "gsb/mesh/kdf.hpp"
#include "gsb/mesh/monitor.hpp"
#include "gsb/mesh/network.hpp"
#include "gsb/mesh/replay.hpp"
#include "gsb/mesh/transport.hpp"

// GSB Bluetooth Mesh offline verification library.
//
// The library implements AES-CMAC, k2/k4, AES-CCM verification, network
// de-obfuscation/authentication, transport reassembly and replay arbitration.
// AES-128-ECB is supplied by the host through gsb::mesh::AesEcbCallback so the
// core remains dependency-free and can be adapted to an existing crypto
// provider.

namespace gsb::mesh {

constexpr const char* library_version() noexcept {
    return "1.0.0";
}

} // namespace gsb::mesh
