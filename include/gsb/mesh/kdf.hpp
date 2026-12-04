#pragma once

#include "gsb/mesh/aes_cmac.hpp"

namespace gsb::mesh {

struct NetKeyMaterial {
    Byte nid = 0;          // Lower 7 bits of derived stream[0]
    AesKey encryption_key{};
    AesKey privacy_key{};
};

// Bluetooth Mesh k2(NetKey, P), with P normally the single octet 0x00 for
// managed flooding security material. The generic PRF chain is:
//   SALT = s1("smk2"), T = CMAC(SALT, N)
//   T1 = CMAC(T, P || 0x01), T2 = CMAC(T, T1 || P || 0x02),
//   T3 = CMAC(T, T2 || P || 0x03)
//   NID || EncKey || PrivKey = first 33 octets of T1 || T2 || T3.
MeshStatus derive_k2(const AesEcbCallback& aes,
                     const AesKey& net_key,
                     ByteSpan p,
                     NetKeyMaterial& material);

// Convenience for k2(NetKey, 0x00), the primary subnet key material.
MeshStatus derive_primary_network_material(const AesEcbCallback& aes,
                                           const AesKey& net_key,
                                           NetKeyMaterial& material);

// Bluetooth Mesh k4(AppKey): nested CMAC over the "smk4" s1 salt and the
// fixed "id6" || 0x01 label; AID is the low six bits of the first MAC byte.
MeshStatus derive_k4_aid(const AesEcbCallback& aes,
                         const AesKey& app_key,
                         Byte& aid);

} // namespace gsb::mesh
