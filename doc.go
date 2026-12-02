// Package woff2guard provides dependency-free static validation for WOFF2
// container structure and decompressed WOFF2 glyf transformation streams.
//
// Inspection is deliberately conservative: malformed or reserved encodings,
// impossible directory sizes, overlapping auxiliary blocks, and impossible
// glyph substreams are reported as fatal defects rather than repaired.
package woff2guard
