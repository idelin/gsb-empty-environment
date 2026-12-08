package streamlex

import (
	"bytes"
	"strings"
	"testing"
)

type recEvent struct {
	Kind      EventKind
	Directive Directive
	Flags     EventFlags
	Begin     Pos
	End       Pos
	Text      string
}

type recorder struct {
	events []recEvent
}

func (r *recorder) sink(ev Event) {
	r.events = append(r.events, recEvent{
		Kind:      ev.Kind,
		Directive: ev.Directive,
		Flags:     ev.Flags,
		Begin:     ev.Begin,
		End:       ev.End,
		Text:      string(ev.Text),
	})
}

func runAll(t *testing.T, src string, chunk int) ([]recEvent, *Error) {
	t.Helper()
	r := &recorder{}
	l := New(r.sink)
	data := []byte(src)
	for i := 0; i < len(data); i += chunk {
		j := i + chunk
		if j > len(data) {
			j = len(data)
		}
		if _, err := l.Write(data[i:j]); err != nil {
			return r.events, err.(*Error)
		}
	}
	if err := l.End(); err != nil {
		return r.events, err.(*Error)
	}
	return r.events, nil
}

func primes() []int {
	return []int{1, 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43}
}

func assertEquivalent(t *testing.T, src string) []recEvent {
	t.Helper()
	base, baseErr := runAll(t, src, len(src)+1)
	for _, p := range primes() {
		got, gotErr := runAll(t, src, p)
		if !equalTraces(base, got) {
			t.Fatalf("chunk=%d event mismatch\nwant: %+v\ngot:  %+v", p, base, got)
		}
		if !equalErr(baseErr, gotErr) {
			t.Fatalf("chunk=%d error mismatch want=%v got=%v", p, baseErr, gotErr)
		}
	}
	return base
}

func equalErr(a, b *Error) bool {
	if a == nil || b == nil {
		return a == nil && b == nil
	}
	return a.Pos == b.Pos && a.Msg == b.Msg
}

func equalTraces(a, b []recEvent) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func kinds(evs []recEvent) []EventKind {
	out := make([]EventKind, 0, len(evs))
	for _, e := range evs {
		out = append(out, e.Kind)
	}
	return out
}

func findText(evs []recEvent, kind EventKind) (string, bool) {
	for _, e := range evs {
		if e.Kind == kind {
			return e.Text, true
		}
	}
	return "", false
}

const goldenSrc = `# top level comment
network "edge" "shard-7" {
  // nested line comment
  region = "cn-\u4e2d\u6587"
  token  = "a\tb\x41\u00e9\U0001F600"
  pair   = "surrogate \uD83D\uDE00 done"
  names  = ["alpha", "beta"]
  policy = <<EOT
line one
  indented line
EOT
  poem = <<-EOT
    hello
      world
    EOT
  greet  = "hi ${name | upper}!"
  cond   = "%{ if active }on%{ else }off%{ endif }"
  loop   = "%{ for item in items }${item}%{ endfor }"
  trim   = "${~ padded ~}"
  esc    = "literal $${ and %%{ here"
  /* a block
     comment spanning lines */
  nested "x" {
    deep = true
  }
}
`

func TestGoldenEquivalence(t *testing.T) {
	evs := assertEquivalent(t, goldenSrc)
	has := func(k EventKind) bool {
		for _, e := range evs {
			if e.Kind == k {
				return true
			}
		}
		return false
	}
	for _, k := range []EventKind{
		EvBlockOpen, EvBlockClose, EvBlockLabel, EvKey, EvLiteral,
		EvStringOpen, EvStringClose, EvHeredocOpen, EvHeredocClose,
		EvInterpStart, EvInterpEnd, EvDirectiveStart, EvDirectiveEnd, EvComment,
	} {
		if !has(k) {
			t.Fatalf("missing event kind %s", k)
		}
	}
}

func TestDecodedLiterals(t *testing.T) {
	evs := assertEquivalent(t, goldenSrc)
	var joined strings.Builder
	for _, e := range evs {
		if e.Kind == EvLiteral {
			joined.WriteString(e.Text)
			joined.WriteString("|")
		}
	}
	all := joined.String()
	for _, want := range []string{"cn-中文", "a\tbAé😀", "surrogate 😀 done", "literal ${ and %{ here"} {
		if !strings.Contains(all, want) {
			t.Fatalf("decoded literal %q not found in %q", want, all)
		}
	}
}

func TestHeredocIndentStripping(t *testing.T) {
	src := "x = <<-EOT\n    hello\n      world\n    EOT\n"
	evs, err := runAll(t, src, 1)
	if err != nil {
		t.Fatal(err)
	}
	var body strings.Builder
	for _, e := range evs {
		if e.Kind == EvLiteral {
			body.WriteString(e.Text)
		}
	}
	got := body.String()
	want := "hello\nworld\n"
	if got != want {
		t.Fatalf("heredoc body = %q want %q", got, want)
	}
}

func TestStandardHeredocKeepsIndent(t *testing.T) {
	src := "x = <<EOT\n  keep\nEOT\n"
	evs, err := runAll(t, src, 7)
	if err != nil {
		t.Fatal(err)
	}
	var body strings.Builder
	for _, e := range evs {
		if e.Kind == EvLiteral {
			body.WriteString(e.Text)
		}
	}
	if got, want := body.String(), "  keep\n"; got != want {
		t.Fatalf("body=%q want %q", got, want)
	}
}

func TestSurrogateErrors(t *testing.T) {
	cases := map[string]int{
		`x = "bad \uD83D end"`:   -1,
		`x = "low \uDE00 x"`:     -1,
		`x = "mix \uD83D\u0041"`: -1,
	}
	for src := range cases {
		evs, err := runAll(t, src, 1)
		if err == nil {
			t.Fatalf("expected error for %s, events=%v", src, kinds(evs))
		}
		// error offset must be stable across chunking
		for _, p := range primes() {
			_, err2 := runAll(t, src, p)
			if err2 == nil || err2.Pos != err.Pos {
				t.Fatalf("src=%s chunk=%d unstable error %v vs %v", src, p, err, err2)
			}
		}
	}
}

func TestUnclosedDelimiters(t *testing.T) {
	srcs := []string{
		`x = "abc`,
		"x = <<EOT\nbody\n",
		`x = "a ${ b "`,
		`x = "%{ if a }m"`,
		"x = /* never ends",
		"block n {\n  a = 1\n",
	}
	for _, src := range srcs {
		_, err := runAll(t, src, 1)
		if err == nil {
			t.Fatalf("expected error for %q", src)
		}
		for _, p := range primes() {
			_, err2 := runAll(t, src, p)
			if err2 == nil || err2.Pos.Offset != err.Pos.Offset {
				t.Fatalf("%q chunk=%d offset drift %d vs %d", src, p, err2.Pos.Offset, err.Pos.Offset)
			}
		}
	}
}

func TestDirectiveMismatch(t *testing.T) {
	src := `x = "%{ endif }"`
	_, err := runAll(t, src, 1)
	if err == nil {
		t.Fatal("expected endif without if to fail")
	}
	for _, p := range primes() {
		_, err2 := runAll(t, src, p)
		if err2 == nil || err2.Pos != err.Pos {
			t.Fatalf("chunk=%d mismatch", p)
		}
	}
}

func TestPositionsOneBased(t *testing.T) {
	src := "ab = \"xy\"\n"
	evs, err := runAll(t, src, 1)
	if err != nil {
		t.Fatal(err)
	}
	var key, lit recEvent
	for _, e := range evs {
		if e.Kind == EvKey {
			key = e
		}
		if e.Kind == EvLiteral {
			lit = e
		}
	}
	if key.Begin.Line != 1 || key.Begin.Column != 1 || key.End.Offset != 2 {
		t.Fatalf("bad key pos %+v", key)
	}
	if lit.Begin.Line != 1 || lit.Begin.Column != 7 || lit.Text != "xy" {
		t.Fatalf("bad literal pos %+v", lit)
	}
}

func TestBlockLabels(t *testing.T) {
	src := "resource \"vpc\" net {\n}\n"
	evs, err := runAll(t, src, 3)
	if err != nil {
		t.Fatal(err)
	}
	var labels []string
	var name string
	for _, e := range evs {
		if e.Kind == EvBlockLabel {
			labels = append(labels, e.Text)
		}
		if e.Kind == EvBlockOpen {
			name = e.Text
		}
	}
	if name != "resource" || strings.Join(labels, ",") != "vpc,net" {
		t.Fatalf("name=%q labels=%v", name, labels)
	}
}

func TestSteadyStateAllocs(t *testing.T) {
	data := bytes.Repeat([]byte(goldenSrc), 4)
	count := 0
	l := New(func(Event) { count++ })
	// warm up
	if _, err := l.Write(data[:7]); err != nil {
		t.Fatal(err)
	}
	allocs := testing.AllocsPerRun(3, func() {
		l.Reset()
		count = 0
		if _, err := l.Write(data); err != nil {
			t.Fatal(err)
		}
		if err := l.End(); err != nil {
			t.Fatal(err)
		}
	})
	t.Logf("steady-state allocs per full document = %.2f", allocs)
	if allocs > 1 {
		t.Fatalf("expected ~0 steady-state allocations, got %.2f", allocs)
	}
}

func TestCRLFEquivalence(t *testing.T) {
	lf := "a = 1\nblock n {\n  b = 2\n}\n"
	crlf := strings.ReplaceAll(lf, "\n", "\r\n")
	a, errA := runAll(t, lf, 1)
	b, errB := runAll(t, crlf, 1)
	if errA != nil || errB != nil {
		t.Fatalf("errA=%v errB=%v", errA, errB)
	}
	if !equalTraces(a, b) {
		t.Fatalf("CRLF mismatch\n%+v\n%+v", a, b)
	}
}
