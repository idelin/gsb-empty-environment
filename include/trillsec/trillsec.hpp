#pragma once

// trillsec: embeddable, zero-dependency C++17 TRILL (RFC 6325 / RFC 7172 /
// RFC 7179) receive-path security verification library.
//
// Typical usage:
//
//   trillsec::VerificationEngine engine(/*localNickname=*/0x3001);
//   engine.adjacency().addInterface("eth0", MacAddress(...));
//   engine.adjacency().addAdjacency("eth0", peerMac, peerNickname);
//   engine.topology().addUpstreamIngress("eth0", ingressNickname);
//   engine.trees().authorizeRoot(treeRoot);
//   engine.trees().addRpfEntry(treeRoot, ingressNickname, "eth0");
//   engine.tenants().authorizeVlan(ingressNickname, 100);
//   auto result = engine.verify(frame.data(), frame.size(), "eth0");
//   if (!result.ok()) { /* drop + log result.errorName()/message */ }

#include "trillsec/adjacency_table.hpp"
#include "trillsec/distribution_tree.hpp"
#include "trillsec/fgl_policy.hpp"
#include "trillsec/frame_decoder.hpp"
#include "trillsec/frame_verifier.hpp"
#include "trillsec/option_capabilities.hpp"
#include "trillsec/result.hpp"
#include "trillsec/topology_table.hpp"
#include "trillsec/types.hpp"
#include "trillsec/error.hpp"
