// Package qpack implements the RFC 9204 QPACK field compression format and
// its encoder/decoder control stream state machines.
//
// The package is intentionally self-contained. It exposes low-level integer,
// Huffman, dynamic table, and stream instruction primitives alongside Encoder
// and Decoder state machines suitable for an HTTP/3 edge gateway.
//
// Security-sensitive limits are enforced before mutation where possible:
// blocked streams are bounded, Required Insert Count is canonicalized and
// checked against the referenced entries, referenced dynamic entries are
// pinned until acknowledged, and decoder feedback is validated against local
// state.
package qpack
