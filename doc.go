// Package happyeyeballs implements a Happy Eyeballs v2 (RFC 8305)
// connection scheduling engine for dual-stack outbound clients and
// forward proxies.
//
// The engine coordinates three phases:
//
//  1. Resolution: A and AAAA queries are issued concurrently through an
//     injectable DNSResolver. When only IPv4 (A) records are available, the
//     engine waits at most the Resolution Delay (50ms by default) for the
//     IPv6 (AAAA) family before starting IPv4 attempts, preventing an IPv4
//     rush when AAAA answers are merely skewed.
//  2. Ordering: candidates are ranked with the RFC 6724 default policy
//     table and then reordered by address-family alternation (IPv6 first,
//     with a configurable upper bound on consecutive same-family entries).
//  3. Racing: the first candidate is dialed immediately; further attempts
//     are staggered by a fixed Connection Attempt Delay (250ms by default,
//     clamped to configurable bounds). The first successful connection
//     cancels every other in-flight attempt and reclaims their handles; an
//     explicit ECONNREFUSED advances to the next candidate immediately.
//
// Only the Go standard library is used. DNS and dial operations are
// abstracted by the DNSResolver and Dialer interfaces; NetResolver and
// NetDialer adapt net.Resolver and net.Dialer for production use.
package happyeyeballs
