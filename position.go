package sparql

import "fmt"

// Position is a byte-accurate source position.
//
// Offset is the zero-based byte offset from the beginning of the complete
// script. Line is one-based. Column is one-based and counts bytes rather than
// decoded runes. Positions are therefore independent of how Write calls split
// the input.
type Position struct {
	Offset int64 `json:"offset"`
	Line   int   `json:"line"`
	Column int   `json:"column"`
}

// Span is a half-open byte range. End is the position immediately after the
// final source byte belonging to the lexical construct.
type Span struct {
	Start Position `json:"start"`
	End   Position `json:"end"`
}

func (p Position) String() string {
	return fmt.Sprintf("line %d, column %d (byte %d)", p.Line, p.Column, p.Offset)
}

func (s Span) String() string {
	return fmt.Sprintf("%s-%s", s.Start, s.End)
}

// advance moves a position past one raw source byte.
func (p *Position) advance(b byte) {
	p.Offset++
	if b == '\n' {
		p.Line++
		p.Column = 1
		return
	}
	p.Column++
}

func (p *Position) advanceBytes(b []byte) {
	for _, c := range b {
		p.advance(c)
	}
}

func positionAt(start Position, delta int) Position {
	p := start
	p.Offset += int64(delta)
	p.Column += delta
	return p
}
