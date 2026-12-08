// Package indentlex implements a standard-library-only, incremental lexer for
// indentation-sensitive configuration scripts.
//
// The lexer is a byte-at-a-time state machine. It never buffers source text.
// Callers may split input at arbitrary byte boundaries, including inside
// UTF-8 sequences, indentation prefixes, escape sequences, triple-quoted
// strings and bracketed continuations. Feed order and chunk boundaries do not
// affect the emitted event stream.
//
// Layout rules:
//
//   - Indentation is measured with tab stops every eight columns.
//   - A line that mixes spaces and tabs in its indentation prefix is rejected
//     as soon as the second whitespace kind is observed.
//   - Blank lines and comment-only lines (# comments) never push or pop the
//     indentation stack.
//   - Newlines inside (), [], {}, and after a physical backslash-newline do
//     not emit a logical Newline event and do not affect indentation.
//   - A triple-quoted string is one Literal event. Its contents, including
//     interpolation braces, nested brackets and format specifiers, do not
//     affect bracket or layout state.
//   - At end of input, a final logical line without a physical newline gets a
//     zero-width Newline event, then every remaining indentation level is
//     closed with a zero-width Dedent event.
//
// Events carry one-based line numbers and byte columns. Byte offsets are
// absolute and half-open: [Start, End).
package indentlex
