// Package evpn implements a zero-dependency BGP EVPN (RFC 7432 / RFC 9136)
// route-control and forwarding-plane compiler for VXLAN data centers.
//
// It decodes and encodes EVPN NLRI for Ethernet A-D (type 1), MAC/IP
// Advertisement (type 2), Inclusive Multicast Ethernet Tag (type 3), and IP
// Prefix (type 5) routes, including MAC Mobility extended communities. The
// ControlPlane maintains a multi-VTEP RIB, arbitrates MAC ownership across
// VTEPs and Ethernet Segments, detects duplicate/flapping MACs, elects a
// per-VLAN Designated Forwarder with HRW or modulo hashing, and compiles each
// VTEP's L2 FDB, BUM replication table, and symmetric IRB routing table.
//
// # MAC ownership
//
// A type-2 advertisement is active when it wins arbitration:
//
//   - A sticky route always beats a non-sticky route. Two different VTEPs
//     advertising the same MAC as sticky produce a conflict event.
//   - Across different ESIs the highest sequence number wins; equal sequence
//     numbers are broken by the numerically lowest sender IP.
//   - Advertisements from the same non-zero ESI are all-active partners. They
//     are kept together as ECMP next hops and never increment the sequence.
//   - A superseded cross-ESI path is withdrawn from the RIB, and the result's
//     Withdrawn slice contains the route the old VTEP must take down.
//
// More than N cross-VTEP migrations inside a window of M seconds freezes the
// MAC. A frozen MAC is removed from every FDB and suppressed from the local
// advertisement set until Unfreeze is called.
//
// # Forwarding compilation
//
// Compile returns a ForwardingState per VTEP. The FDB contains an ECMP
// next-hop list for all-active MACs. The BUM table includes only remote PEs
// that advertised the type-3 route, excludes the ingress VTEP, applies
// split-horizon for the ingress ESI, and includes only the elected DF for
// each multihomed ESI. Type-5 routes become a symmetric IRB table with the
// remote VTEP and its L3 VNI.
package evpn
