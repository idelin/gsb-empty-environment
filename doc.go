// Package jsonstream provides an importable, byte-at-a-time extraction state
// machine for JSON function-argument streams.
//
// Register path expressions with Extractor.OnString and Extractor.OnScalar,
// then feed arbitrary chunks with Extractor.Feed. String callbacks receive one
// complete decoded UTF-8 rune at a time; split escape sequences, surrogate
// pairs, and multi-byte UTF-8 sequences are held in bounded pending state until
// complete. Parse failures are returned as *ParseError with a zero-based byte
// offset.
//
// The package uses only the Go standard library and does not rescan prior
// prefixes.
package jsonstream
