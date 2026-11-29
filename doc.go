// Package cilium provides a zero-dependency, Cilium-style security identity
// and policy compilation engine for a cloud-native data plane.
//
// The engine has four layers:
//
//   - Label sets are mapped to unique 24-bit security identities by
//     IdentityAllocator. Identities are reference counted and reclaimed.
//   - CIDRSelector values are reduced with exact CIDR subtraction, producing a
//     minimal disjoint prefix cover with an independent identity per prefix.
//   - IPCache implements IPv4 and IPv6 longest-prefix-match identity lookup.
//   - Engine compiles CiliumNetworkPolicy objects into per-endpoint policy maps
//     keyed by (Identity, Protocol, PortRange) with explicit allow/deny
//     verdicts, then publishes immutable snapshots under a monotonic
//     PolicyRevision.
//
// Deny always wins over allow. A policy direction that is present but empty
// activates default deny for that direction only. Policy changes recompile only
// endpoints selected by the old or new policy, and the previous snapshot stays
// fully effective until the new one is atomically published.
package cilium
