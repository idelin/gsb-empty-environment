// Package bgp provides a zero-dependency BGP-4 UPDATE codec, RFC 6793
// four-octet AS path reconstruction, deterministic best-path selection, and
// an ADD-PATH-aware Adj-RIB-In.
//
// UPDATE bodies are encoded and decoded with Update.MarshalBinary and
// Update.UnmarshalBinary. AddPathConfig independently enables the four-octet
// path identifier before every withdrawn route and reachable NLRI, matching
// the direction negotiated by RFC 7911. Complete BGP messages, including the
// 19-octet header, are handled by MarshalMessage and UnmarshalMessage.
//
// ParseAttributes interprets known attributes. Attributes.MergeAS4 applies the
// RFC 6793 section 4.2.3 merge, consumes AS4_PATH and AS4_AGGREGATOR according
// to the AS_TRANS rules, and returns ErrASLoop when the local AS occurs in the
// effective path. BuildPath combines those steps with session metadata.
//
// SelectBest uses a stable elimination process. With AlwaysCompareMED false,
// MED is filtered per first-hop-AS group before the remaining criteria, so the
// result does not depend on input order or a non-transitive pairwise comparator.
//
// AdjRIBIn stores entries by the exact (Prefix, PathID) pair. A withdrawal or
// replacement affects only that pair; other ADD-PATH paths for the same prefix
// remain installed. An AdjRIBIn represents a single peer.
//
// The base UPDATE NLRI and withdrawn-routes fields are IPv4, as defined by
// BGP-4. Multiprotocol extensions are intentionally outside this package.
package bgp
