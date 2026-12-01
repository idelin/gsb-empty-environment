#ifndef MPGRE_MPGRE_HPP
#define MPGRE_MPGRE_HPP

// mpgre: pure C++17 raw-packet verification library for MPLS-over-GRE
// tenant-edge (PE) ingress. No external dependencies.
//
// Typical usage:
//   mpgre::Authority authority;
//   authority.addTenant(100, "tenant-a");
//   authority.addVpnLabel(100, 1001);
//   authority.addSourcePrefixV4(100, "10.0.0.0/24");
//   authority.addTunnel(0xC6336401u /*198.51.100.1*/, 0x11223344u, 100);
//   mpgre::Verifier verifier(authority);
//   mpgre::VerificationResult result = verifier.verify(packet.data(), packet.size());
//   if (!result.ok()) { /* result.error / result.message */ }

#include "mpgre/authority.hpp"
#include "mpgre/checksum.hpp"
#include "mpgre/error.hpp"
#include "mpgre/prefix.hpp"
#include "mpgre/protocol.hpp"
#include "mpgre/replay.hpp"
#include "mpgre/verifier.hpp"

#endif // MPGRE_MPGRE_HPP
