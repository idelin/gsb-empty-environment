// Package dnsupdate is a standard-library-only RFC 2136 dynamic UPDATE
// transaction engine for an in-memory authoritative DNS zone.
//
// # Wire model
//
// OPCODE=5 UPDATE messages carry four sections (RFC 2136 section 2):
//
//   - Zone: exactly one SOA-typed question naming the target zone.
//   - Prerequisite: RRs encoding the five section 3.2 compare forms.
//   - Update: add/delete RRs encoding the four section 3.4 operations.
//   - Additional: parsed but ignored (no TSIG).
//
// The five prerequisite forms are:
//
//  1. CLASS=ANY, TYPE!=ANY, RDLENGTH=0       RRset exists (any value)
//  2. CLASS=zone class, RDLENGTH>0           RRset equals this exact set
//  3. CLASS=NONE, TYPE!=ANY, RDLENGTH=0      RRset does not exist
//  4. CLASS=ANY, TYPE=ANY, RDLENGTH=0        owner name is in use
//  5. CLASS=NONE, TYPE=ANY, RDLENGTH=0       owner name is not in use
//
// Failures map to NXRRSET, YXRRSET, NXDOMAIN and YXDOMAIN respectively;
// malformed forms return FORMERR and out-of-zone names return NOTZONE.
//
// # Transaction semantics
//
// Zone.Apply evaluates prerequisites and the section 3.5 prescan against a
// private deep-copied snapshot. The update section is only applied once both
// stages pass, and the published zone is swapped in a single step, so any
// failure leaves the zone byte-for-byte unchanged (all-or-nothing). A single
// RWMutex serializes writers while readers may query concurrently.
//
// Update operations honor:
//
//   - CNAME exclusivity (section 3.4.2.2): conflicting adds are ignored
//     rather than destroying existing zone content.
//   - SOA serial monotonicity (section 3.4.2.3) with RFC 1982 arithmetic.
//   - Duplicate-RR suppression on adds.
//   - Apex protection: the SOA and the last NS record can never be deleted.
//
// Every committed change increments the apex SOA serial by one and records
// an RFC 1995 IXFR change set retrievable through Zone.IXFRHistory or
// marshaled with IXFR.Marshal. Zone.Process is the wire-level entry point.
package dnsupdate
