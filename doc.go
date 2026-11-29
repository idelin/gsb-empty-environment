// Package dhcpv6 provides a zero-dependency RFC 8415 DHCPv6 lease engine for
// address assignment (IA_NA) and delegated-prefix assignment (IA_PD).
//
// The package contains three layers:
//
//   - Binary codecs for DHCPv6 messages and the ClientID, ServerID, IA_NA,
//     IA_PD, IAAddr, IAPrefix, StatusCode, and RapidCommit options.
//   - An IPv6 address pool with decline quarantine, and a variable-length
//     prefix pool with buddy-prefix merging.
//   - A stateful server implementing Solicit, Request, Renew, Rebind, Release,
//     Decline, and Confirm, with explicit (DUID, IAID) lease ownership.
//
// The server enforces Server Identifier matching, preferred_lifetime <=
// valid_lifetime, T1 < T2 <= preferred_lifetime, non-overlapping prefix
// delegation, zero-lifetime deprecation when a lease leaves its current pool or
// link, Decline quarantine, and read-only Confirm link checks.
package dhcpv6
