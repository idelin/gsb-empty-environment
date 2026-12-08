// Package blocksm implements a streaming, incremental block-level Markdown
// state machine that depends only on the Go standard library.
//
// The parser is fed arbitrary byte slices through [Parser.Write] (it also
// satisfies io.Writer). Bytes are consumed once and strictly left to right:
// finalized ("committed") blocks are emitted as an immutable event stream and
// are never retained or rescanned, while the parser keeps only the live
// container stack plus a single speculative tail block that may still be
// revised by subsequent input (for example an unfinished paragraph that might
// become a setext heading or a table, or an unclosed fenced code block).
//
// Determinism is a core guarantee: feeding a document whole, in random sized
// chunks or one byte at a time produces byte-identical event streams and
// identical block trees. All structural decisions and every buffer flush are
// driven by absolute byte positions and syntax only, never by Write boundaries.
// Incomplete UTF-8 sequences and dangling CR bytes are held back until the
// remaining bytes arrive, so runes and CRLF/CR line endings are never split
// across writes.
//
// Resident memory is bounded. The unconsumed byte buffer and any speculative
// leaf buffer are flushed at rune boundaries once they exceed FlushLimit
// (default 32 KiB); [Parser.MemoryBytes] reports the live footprint, which
// stays well under 128 KiB on multi-megabyte streams.
//
// Supported block constructs:
//   - ATX headings (# through ######) and setext headings (=== / ---)
//   - arbitrarily nested block quotes (>)
//   - arbitrarily nested ordered and unordered lists (-, +, *, 1. / 1))
//   - fenced code blocks with variable length backtick or tilde fences,
//     including a four-backtick fence wrapping a three-backtick example
//   - pipe tables with a delimiter row carrying column alignment
//   - thematic breaks (---, ***, ___) and plain paragraphs
package blocksm
