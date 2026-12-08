// Package streamlex is a streaming lexer and structural state machine for a
// declarative, HCL-like configuration language with nested templates.
//
// The lexer consumes configuration bytes incrementally through [Lexer.Write]
// (one byte, arbitrary chunks, or the whole document are all equivalent) and
// dispatches [Event] values to a user callback while parsing. Every event and
// every error carries the exact byte offset and a 1-based line/column position
// of the offending token.
//
// # Supported syntax
//
//   - Labeled, nestable blocks: name "label" "label" { ... }.
//   - Attributes: key = value, where values are strings, heredocs, bare words,
//     numbers and bracket-delimited composite values.
//   - Line comments (// and #) and block comments (/* ... */, spanning lines).
//   - Double quoted strings with escapes: \n \t \r \\ \" \a \b \f \v \0,
//     \xHH, \uHHHH and \UHHHHHHHH. \u surrogate halves are validated: a high
//     surrogate must be immediately followed by a low surrogate, anything else
//     (lone highs, stray lows, out of range code points) is a hard error.
//   - Standard heredocs (<<MARK) and indent-stripped heredocs (<<-MARK) with
//     dynamic, user-chosen marker identifiers and whole-line end detection.
//     For <<- every body line's leading indentation is stripped and the closing
//     marker is recognized with or without leading indentation; this streaming
//     rule removes the need to buffer the document until the closing marker is
//     seen. Standard <<MARK keeps body indentation verbatim and requires the
//     marker at column 1.
//   - Template interpolation ${ expr } and directives %{ if expr }~,
//     %{ else }~, %{ else if expr }~, %{ endif }~, %{ for ... }~ and
//     %{ endfor }~, recursively nested inside both strings and heredocs, with
//     ~ trim markers on either side and escaped literals $${ and %%{.
//
// # Streaming and memory
//
// The full input is never retained. All resident state (context stack, block
// stack, directive stack, work buffer and single-line scratch buffers) lives
// inside [Lexer], whose size is compile-time checked against 64 KiB. A single
// fixed work buffer accumulates the current token only; it is flushed at every
// token boundary, so at most one line of a heredoc or one literal segment is
// ever held. Tokens longer than the work buffer produce an explicit error
// instead of growing the heap. After construction the hot path performs no
// heap allocations; allocation only occurs when constructing a returned error.
//
// Event byte slices reference the lexer's internal buffer and are only valid
// for the duration of the callback. Copy them with the standard library if the
// bytes must outlive the callback.
package streamlex
