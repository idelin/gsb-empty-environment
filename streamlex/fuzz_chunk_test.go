package streamlex

import (
	"math/rand"
	"testing"
)

// TestRandomChunking compares randomized variable-size chunk feeds against the
// whole-document baseline, exercising arbitrary byte cut points.
func TestRandomChunking(t *testing.T) {
	base, baseErr := runAll(t, goldenSrc, len(goldenSrc)+1)
	rng := rand.New(rand.NewSource(20261209))
	for iter := 0; iter < 200; iter++ {
		r := &recorder{}
		l := New(r.sink)
		var gotErr *Error
		i := 0
		data := []byte(goldenSrc)
		for i < len(data) {
			n := 1 + rng.Intn(37)
			j := i + n
			if j > len(data) {
				j = len(data)
			}
			if _, err := l.Write(data[i:j]); err != nil {
				gotErr = err.(*Error)
				break
			}
			i = j
		}
		if gotErr == nil {
			if err := l.End(); err != nil {
				gotErr = err.(*Error)
			}
		}
		if !equalTraces(base, r.events) || !equalErr(baseErr, gotErr) {
			t.Fatalf("iter=%d random chunk mismatch", iter)
		}
	}
}

func TestNestedInterpolation(t *testing.T) {
	src := "x = \"a ${ upper(\"${inner}\") } b\"\n"
	evs := assertEquivalent(t, src)
	depth := 0
	maxDepth := 0
	for _, e := range evs {
		if e.Kind == EvInterpStart {
			depth++
			if depth > maxDepth {
				maxDepth = depth
			}
		}
		if e.Kind == EvInterpEnd {
			depth--
		}
	}
	if maxDepth < 2 || depth != 0 {
		t.Fatalf("nested interp depth=%d final=%d", maxDepth, depth)
	}
}

func TestTrimFlags(t *testing.T) {
	src := "x = \"${~ a ~}\"\n"
	evs, err := runAll(t, src, 1)
	if err != nil {
		t.Fatal(err)
	}
	var sawStart, sawEnd bool
	for _, e := range evs {
		if e.Kind == EvInterpStart && e.Flags&FlagTrimLeft != 0 {
			sawStart = true
		}
		if e.Kind == EvInterpEnd && e.Flags&FlagTrimRight != 0 {
			sawEnd = true
		}
	}
	if !sawStart || !sawEnd {
		t.Fatalf("trim flags missing start=%v end=%v", sawStart, sawEnd)
	}
}

func TestErrorOffsetPointsAtOpener(t *testing.T) {
	src := "abc = \"unterminated"
	_, err := runAll(t, src, 1)
	if err == nil {
		t.Fatal("expected error")
	}
	// opener quote is at offset 6
	if err.Pos.Offset != 6 {
		t.Fatalf("error offset=%d want 6", err.Pos.Offset)
	}
	if err.Pos.Line != 1 || err.Pos.Column != 7 {
		t.Fatalf("error pos=%+v", err.Pos)
	}
}

func TestForDirectiveNesting(t *testing.T) {
	src := "x = \"%{ for n in ns }%{ if n }y%{ endif }%{ endfor }\"\n"
	evs := assertEquivalent(t, src)
	var starts, ends int
	for _, e := range evs {
		if e.Kind == EvDirectiveStart {
			starts++
		}
		if e.Kind == EvDirectiveEnd {
			ends++
		}
	}
	if starts != 4 || ends != 2 {
		t.Fatalf("directive starts=%d ends=%d", starts, ends)
	}
}
