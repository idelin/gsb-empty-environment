package streamlex

import "testing"

func TestErrorStabilityAcrossChunks(t *testing.T) {
	srcs := []string{
		`x = "bad \q escape"`,
		`x = "hex \xZZ"`,
		`x = "big \U0011FFFF"`,
		`x = "lone high \uD83D end"`,
		`x = "stray low \uDEAD"`,
		`x = "mismatch \uD83D\u0041"`,
		"x = <<MARK\nbody no close\n",
		`x = "interp ${ a "`,
		`x = "%{ for x } body %{ endif }"`,
		`x = "%{ bogus }"`,
		`x = "a /* unterminated`,
		"block n {\n  a = 1\n",
		`x = [1, 2`,
		`x = (1 + 2]`,
		`block n {`,
	}
	for _, src := range srcs {
		_, ref := runAll(t, src, 1)
		if ref == nil {
			t.Fatalf("expected error for %q", src)
		}
		for _, p := range primes() {
			_, got := runAll(t, src, p)
			if got == nil {
				t.Fatalf("src=%q chunk=%d expected error", src, p)
			}
			if got.Pos.Offset != ref.Pos.Offset {
				t.Fatalf("src=%q chunk=%d offset drift ref=%d got=%d",
					src, p, ref.Pos.Offset, got.Pos.Offset)
			}
			if got.Pos.Line != ref.Pos.Line || got.Pos.Column != ref.Pos.Column {
				t.Fatalf("src=%q chunk=%d line/col drift ref=%+v got=%+v",
					src, p, ref.Pos, got.Pos)
			}
		}
	}
}

func TestBlockCommentAcrossLines(t *testing.T) {
	src := "a = 1 /* one\ntwo\nthree */ b = 2\n"
	evs := assertEquivalent(t, src)
	found := false
	for _, e := range evs {
		if e.Kind == EvComment {
			found = true
			if e.Begin.Line != 1 || e.End.Line != 3 {
				t.Fatalf("comment span %+v..%+v", e.Begin, e.End)
			}
		}
	}
	if !found {
		t.Fatal("block comment not emitted")
	}
}

func TestHashComment(t *testing.T) {
	src := "# hash comment\na = 1\n"
	evs := assertEquivalent(t, src)
	if len(evs) < 2 || evs[0].Kind != EvComment {
		t.Fatalf("expected leading comment, got %+v", evs)
	}
}

func TestNestedHeredocAndInterp(t *testing.T) {
	src := "x = <<EOT\n${name} line\n%{ if ok }yes%{ endif }\nEOT\n"
	evs := assertEquivalent(t, src)
	var kinds []EventKind
	for _, e := range evs {
		kinds = append(kinds, e.Kind)
	}
	has := func(want EventKind) bool {
		for _, k := range kinds {
			if k == want {
				return true
			}
		}
		return false
	}
	if !has(EvHeredocOpen) || !has(EvHeredocClose) ||
		!has(EvInterpStart) || !has(EvDirectiveStart) {
		t.Fatalf("missing expected events: %v", kinds)
	}
}

func TestEscapedLiteralsOnly(t *testing.T) {
	src := "x = \"$${%%{\"\n"
	evs, err := runAll(t, src, 1)
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range evs {
		if e.Kind == EvInterpStart || e.Kind == EvDirectiveStart {
			t.Fatalf("escaped sequence produced a template event: %+v", e)
		}
	}
}

func TestBareCRNormalization(t *testing.T) {
	lf := "a = 1\nb = 2\n"
	cr := "a = 1\rb = 2\r"
	a, errA := runAll(t, lf, 1)
	b, errB := runAll(t, cr, 1)
	if errA != nil || errB != nil {
		t.Fatalf("errA=%v errB=%v", errA, errB)
	}
	if !equalTraces(a, b) {
		t.Fatalf("bare CR mismatch\n%+v\n%+v", a, b)
	}
}

func TestWriteAfterEnd(t *testing.T) {
	l := New(func(Event) {})
	if _, err := l.Write([]byte("a = 1\n")); err != nil {
		t.Fatal(err)
	}
	if err := l.End(); err != nil {
		t.Fatal(err)
	}
	if _, err := l.Write([]byte("b = 2\n")); err == nil {
		t.Fatal("expected error on write after End")
	}
}

func TestResetReuse(t *testing.T) {
	l := New(func(Event) {})
	for i := 0; i < 5; i++ {
		l.Reset()
		if _, err := l.Write([]byte("a = 1\nblock n {\n}\n")); err != nil {
			t.Fatal(err)
		}
		if err := l.End(); err != nil {
			t.Fatal(err)
		}
	}
}
