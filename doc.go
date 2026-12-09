// Package kdl provides a zero-dependency, push-style streaming parser for
// KDL 2.0 documents.
//
// The parser accepts arbitrary byte chunks through Parser.Feed and emits
// semantic events through a Handler. Chunk boundaries may split UTF-8 bytes,
// nested block comments, raw/multi-line strings, slashdash modifiers, and
// multi-byte delimiters. The one-shot Parse, ParseChunks, and ParseReader
// helpers cover common entry points, while EventCollector and ParseDocument
// provide event collection and rightmost-wins deduplicated tree construction.
package kdl
