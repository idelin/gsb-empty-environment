package kdl

import (
	"errors"
	"strings"
	"testing"
)

func parseChunkError(t *testing.T, src string, size int) *ParseError {
	t.Helper()
	parser := NewParser(func(Event) {})
	var err error
	for _, chunk := range fixedChunks(src, size) {
		if feedErr := parser.Feed(chunk); feedErr != nil {
			err = feedErr
			break
		}
	}
	if err == nil {
		err = parser.Close()
	}
	var parseErr *ParseError
	if !errors.As(err, &parseErr) {
		t.Fatalf("expected *ParseError, got %T: %v", err, err)
	}
	return parseErr
}

func TestRequiredMalformedPositions(t *testing.T) {
	badIndent := "node \"\"\"\n  ok\n bad\n  \"\"\""
	xIndex := strings.Index("node foo \\x", "x")
	tests := []struct {
		name       string
		src        string
		kind       string
		wantOffset int
		wantLine   int
		wantColumn int
	}{
		{
			name:       "insufficient multiline indent",
			src:        badIndent,
			kind:       "bad-indent",
			wantOffset: strings.Index(badIndent, "bad"),
			wantLine:   3,
			wantColumn: 2,
		},
		{
			name:       "unclosed nested comment",
			src:        "/* /* */",
			kind:       "unclosed-comment",
			wantOffset: len("/* /* */"),
			wantLine:   1,
			wantColumn: 9,
		},
		{
			name:       "illegal continuation byte",
			src:        "node foo \\x",
			kind:       "bad-line-continuation",
			wantOffset: xIndex,
			wantLine:   1,
			wantColumn: xIndex + 1,
		},
		{
			name:       "dangling slashdash newline",
			src:        "node /-\n",
			kind:       "dangling-slashdash",
			wantOffset: strings.Index("node /-\n", "/-"),
			wantLine:   1,
			wantColumn: 6,
		},
		{
			name:       "dangling slashdash EOF",
			src:        "node /-",
			kind:       "dangling-slashdash",
			wantOffset: strings.Index("node /-", "/-"),
			wantLine:   1,
			wantColumn: 6,
		},
		{
			name:       "unterminated string",
			src:        `node "abc`,
			kind:       "unterminated-string",
			wantOffset: len(`node "abc`),
			wantLine:   1,
			wantColumn: len(`node "abc`) + 1,
		},
		{
			name:       "unclosed children block",
			src:        "parent { child",
			kind:       "unclosed-children",
			wantOffset: len("parent { child"),
			wantLine:   1,
			wantColumn: len("parent { child") + 1,
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := parseChunkError(t, tc.src, len(tc.src))
			if got.Kind != tc.kind {
				t.Fatalf("kind = %q, want %q (%v)", got.Kind, tc.kind, got)
			}
			if got.Position.Offset != tc.wantOffset || got.Position.Line != tc.wantLine ||
				got.Position.Column != tc.wantColumn {
				t.Fatalf("position = %+v, want offset=%d line=%d column=%d; error=%v",
					got.Position, tc.wantOffset, tc.wantLine, tc.wantColumn, got)
			}
		})
	}
}

func TestMalformedErrorStableAcrossChunks(t *testing.T) {
	sources := []string{
		"node \"\"\"\n  ok\n bad\n  \"\"\"",
		"/* /* */",
		"node foo \\x",
		"node /-\n",
		"node /-",
		`node "abc`,
		"parent { child",
		"node foo \\\n", // valid continuation only if followed? Backslash newline at EOF after newline? Actually source ends LF and continuation consumes it, parser Close complete node? pending foo flush at Close maybe valid. Remove? We'll see.
	}
	for _, src := range sources[:len(sources)-1] {
		baseline := parseChunkError(t, src, 1)
		for size := 2; size <= len(src)+1; size++ {
			got := parseChunkError(t, src, size)
			if got.Kind != baseline.Kind || got.Position != baseline.Position {
				t.Fatalf("src=%q size=%d error=%+v position=%+v; baseline=%+v",
					src, size, got, got.Position, baseline)
			}
		}
	}
}
