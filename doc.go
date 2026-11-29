// Package ospfv3 implements the intra-area link state database and two-stage
// shortest path first calculation defined by RFC 5340 for OSPFv3.
//
// The package has no dependencies outside the Go standard library.
//
// # Link state database
//
// An LSA is represented by LSA, with the common 20-byte header and a raw
// type-specific body.  ParseLSA decodes a complete LSA, while RouterBody,
// NetworkBody and IntraAreaPrefixBody decode the three LSA types used for
// intra-area routing.  The builders NewRouterLSA, NewNetworkLSA and
// NewIntraAreaPrefixLSA create checksummed LSAs.
//
// LSDB installs LSAs using the RFC 2328 section 13.1 recency ordering:
// signed 32-bit sequence number, then Fletcher checksum, then LS Age with
// MaxAge and MaxAgeDiff rules.  Age advances LS Age and flushes LSAs that
// reach MaxAge; AdvanceAge retains them at MaxAge for flooding, and
// PurgeMaxAge removes retained MaxAge entries.  MaxAge LSAs are ignored by
// SPF.
//
// # Topology SPF
//
// ComputeSPF builds a graph containing only Router and Network vertices.
// All Router-LSA fragments with the same Advertising Router are aggregated
// into one router vertex; their Link State IDs only distinguish fragments.
// Point-to-point and virtual links are installed only when the reverse link
// exists with matching interface identifiers.  A transit network is a
// virtual vertex whose outgoing edges cost zero.  All equal-cost first hops
// are collected, so the result can be used for ECMP forwarding.
//
// # Prefixes
//
// Routes attaches Intra-Area-Prefix-LSAs to vertices present in the SPF
// tree.  Prefixes with the NU bit are skipped; the LA bit makes the prefix
// metric zero.  When several LSAs announce the same IPv6 prefix, the lowest
// total cost wins and equal-cost next-hop sets are merged.
//
// A typical calculation is:
//
//	tree, err := ospfv3.ComputeSPF(db, root)
//	if err != nil {
//		// handle missing root LSA
//	}
//	routes, err := tree.Routes(db)
package ospfv3
