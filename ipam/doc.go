// Package ipam implements an importable dual-stack CIDR bitmap IPAM
// allocator for CNI address management using only the Go standard library.
//
// The allocator supports:
//
//   - IPv4 and IPv6 subnets with every offset mapped through explicit
//     128-bit unsigned arithmetic and subnet mask boundary checks.
//   - Multiple non-contiguous Range slices, gateway/network/broadcast
//     reservations and overlapping Exclude Range validation.
//   - Rotating cursor allocation that prefers cold addresses over freshly
//     released ones, plus explicit static IP reservations.
//   - Lease keying on (ContainerID, IfName) for idempotent CNI ADD
//     replay, with mutex-protected test-and-set against double allocation.
//   - Timestamp-based reclamation of orphan/expired leases.
package ipam
