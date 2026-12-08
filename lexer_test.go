package indentlex

import (
	"errors"
	"math/rand"
	"reflect"
	"testing"
	"unsafe"
)

func discardSink(Token) error { return nil }

func drain(t *testing.T, l *Lexer) []Token {
	t.Helper()
	var out []Token
	for {
		tok, ok := l.Next()
		if !ok {
			break
		}
		out = append(out, tok)
	}
	if err := l.Err(); err != nil {
		t.Fatalf("lexer error: %v", err)
	}
	return out
}

func lexPull(t *testing.T, src []byte, chunks []int) []Token {
	t.Helper()
	l := NewLexer()
	var out []Token
	pos := 0
	for _, n := range chunks {
		if pos >= len(src) {
			break
		}
		end := pos + n
		if end > len(src) {
			end = len(src)
		}
		if err := l.Feed(src[pos:end]); err != nil {
			t.Fatalf("Feed(%d:%d): %v", pos, end, err)
		}
		pos = end
		out = append(out, drain(t, l)...)
	}
	if pos < len(src) {
		if err := l.Feed(src[pos:]); err != nil {
			t.Fatalf("Feed(%d:): %v", pos, err)
		}
		out = append(out, drain(t, l)...)
	}
	if err := l.Finish(); err != nil {
		t.Fatalf("Finish: %v", err)
	}
	// Pull mode emits all events from Next, including EOF events.
	for {
		tok, ok := l.Next()
		if !ok {
			break
		}
		out = append(out, tok)
	}
	if err := l.Err(); err != nil {
		t.Fatalf("lexer error: %v", err)
	}
	return out
}

func lexSink(t *testing.T, src []byte, chunks []int) []Token {
	t.Helper()
	var out []Token
	l := NewLexer(func(tok Token) error {
		out = append(out, tok)
		return nil
	})
	pos := 0
	for _, n := range chunks {
		if pos >= len(src) {
			break
		}
		end := pos + n
		if end > len(src) {
			end = len(src)
		}
		if err := l.Feed(src[pos:end]); err != nil {
			t.Fatalf("Feed(%d:%d): %v", pos, end, err)
		}
		pos = end
	}
	if pos < len(src) {
		if err := l.Feed(src[pos:]); err != nil {
			t.Fatalf("Feed(%d:): %v", pos, err)
		}
	}
	if err := l.Finish(); err != nil {
		t.Fatalf("Finish: %v", err)
	}
	return out
}

func oneByteChunks(n int) []int {
	out := make([]int, n)
	for i := range out {
		out[i] = 1
	}
	return out
}

func wholeChunk(n int) []int {
	if n == 0 {
		return nil
	}
	return []int{n}
}

func randomChunks(src []byte) []int {
	if len(src) == 0 {
		return nil
	}
	rng := rand.New(rand.NewSource(0x5eed))
	var out []int
	for left := len(src); left > 0; {
		n := 1 + rng.Intn(9)
		if n > left {
			n = left
		}
		out = append(out, n)
		left -= n
	}
	return out
}

func assertPositions(t *testing.T, src []byte, tokens []Token) {
	t.Helper()
	for i, tok := range tokens {
		sl, sc := sourcePosition(src, tok.Start)
		el, ec := sourcePosition(src, tok.End)
		if tok.Line != sl || tok.Column != sc {
			t.Fatalf("token %d %s start %d: got %d:%d, want %d:%d",
				i, tok.Kind, tok.Start, tok.Line, tok.Column, sl, sc)
		}
		if tok.EndLine != el || tok.EndColumn != ec {
			t.Fatalf("token %d %s end %d: got %d:%d, want %d:%d",
				i, tok.Kind, tok.End, tok.EndLine, tok.EndColumn, el, ec)
		}
		if tok.Start < 0 || tok.End < tok.Start || tok.End > len(src) {
			t.Fatalf("token %d %s has invalid span [%d,%d) for %d bytes",
				i, tok.Kind, tok.Start, tok.End, len(src))
		}
	}
}

func sourcePosition(src []byte, offset int) (line, column int) {
	line, column = 1, 1
	for i := 0; i < offset && i < len(src); i++ {
		switch src[i] {
		case '\n':
			line++
			column = 1
		case '\r':
			if i+1 >= offset || src[i+1] != '\n' {
				line++
				column = 1
			}
		default:
			column++
		}
	}
	return line, column
}

func tokenTexts(t *testing.T, src []byte, tokens []Token) []string {
	t.Helper()
	out := make([]string, len(tokens))
	for i, tok := range tokens {
		text := string(src[tok.Start:tok.End])
		out[i] = tok.Kind.String() + ":" + text
	}
	return out
}

func checkEquivalent(t *testing.T, name string, src []byte, want []Token) {
	t.Helper()
	for _, tc := range []struct {
		name   string
		pull   bool
		chunks []int
	}{
		{"sink-whole", false, wholeChunk(len(src))},
		{"sink-byte", false, oneByteChunks(len(src))},
		{"sink-random", false, randomChunks(src)},
		{"pull-whole", true, wholeChunk(len(src))},
		{"pull-byte", true, oneByteChunks(len(src))},
		{"pull-random", true, randomChunks(src)},
	} {
		t.Run(name+"/"+tc.name, func(t *testing.T) {
			var got []Token
			if tc.pull {
				got = lexPull(t, src, tc.chunks)
			} else {
				got = lexSink(t, src, tc.chunks)
			}
			if !reflect.DeepEqual(got, want) {
				t.Fatalf("token stream mismatch\ngot:  %#v\nwant: %#v", got, want)
			}
			assertPositions(t, src, got)
		})
	}
}

func TestIndentBlankAndCommentLines(t *testing.T) {
	src := []byte("root\n    first\n    # keep\n\n    second\n        deep\nend\n")
	want := lexPull(t, src, wholeChunk(len(src)))
	checkEquivalent(t, "layout", src, want)

	var kinds []Kind
	for _, tok := range want {
		kinds = append(kinds, tok.Kind)
	}
	wantKinds := []Kind{
		Identifier, Newline,
		Indent, Identifier, Newline,
		Identifier, Newline,
		Indent, Identifier, Newline,
		Dedent, Dedent, Identifier, Newline,
	}
	if !reflect.DeepEqual(kinds, wantKinds) {
		t.Fatalf("kind stream mismatch\ngot:  %v\nwant: %v", kinds, wantKinds)
	}
}

func TestCommentAndBlankLinesDoNotPopIndent(t *testing.T) {
	src := []byte("root\n    a\n# comment at column one\n    \n")
	tokens := lexPull(t, src, wholeChunk(len(src)))
	var got []Kind
	for _, tok := range tokens {
		got = append(got, tok.Kind)
	}
	want := []Kind{
		Identifier, Newline, Indent, Identifier, Newline, Dedent,
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("dedent fired on a comment/blank line: got %v want %v", got, want)
	}
	assertPositions(t, src, tokens)
}

func TestMixedIndentFailsImmediately(t *testing.T) {
	src := []byte("root\n \tchild\n")
	var count int
	l := NewLexer(func(Token) error {
		count++
		return nil
	})
	err := l.Feed(src)
	if err == nil {
		t.Fatal("expected mixed-indentation error")
	}
	lexErr, ok := err.(*LexError)
	if !ok || lexErr.Code != ErrorMixedIndent {
		t.Fatalf("got %T %v, want mixed-indentation LexError", err, err)
	}
	if !errors.Is(err, ErrMixedIndent) {
		t.Fatalf("errors.Is(%v, ErrMixedIndent) = false", err)
	}
	if lexErr.Offset != 6 || lexErr.Line != 2 || lexErr.Column != 2 {
		t.Fatalf("error position = %d:%d offset %d, want 2:2 offset 6",
			lexErr.Line, lexErr.Column, lexErr.Offset)
	}
	if count != 2 {
		t.Fatalf("events before error = %d, want root and its newline", count)
	}
}

func TestZeroValueLexerAndNilSinkValidation(t *testing.T) {
	var l Lexer
	if err := l.Feed([]byte("root\n    child\n")); err != nil {
		t.Fatal(err)
	}
	var toks []Token
	for {
		tok, ok := l.Next()
		if !ok {
			break
		}
		toks = append(toks, tok)
	}
	if err := l.Finish(); err != nil {
		t.Fatal(err)
	}
	for {
		tok, ok := l.Next()
		if !ok {
			break
		}
		toks = append(toks, tok)
	}
	if err := l.Err(); err != nil {
		t.Fatal(err)
	}
	if len(toks) == 0 || toks[0].Line != 1 || toks[0].Column != 1 {
		t.Fatalf("zero-value lexer produced invalid positions: %#v", toks)
	}

	err := Lex([]byte("root\n \tchild\n"), nil)
	if !errors.Is(err, ErrMixedIndent) {
		t.Fatalf("Lex with nil sink returned %v, want mixed-indent error", err)
	}
}

func TestMixedIndentFailsOnBlankOrCommentLine(t *testing.T) {
	for _, src := range [][]byte{
		[]byte("root\n \t\n"),
		[]byte("root\n \t# comment\n"),
	} {
		l := NewLexer(discardSink)
		err := l.Feed(src)
		if err == nil {
			t.Fatalf("expected error for %q", src)
		}
		if lexErr := err.(*LexError); lexErr.Code != ErrorMixedIndent || lexErr.Offset != 6 {
			t.Fatalf("for %q got %v at %d, want mixed at 6", src, lexErr.Code, lexErr.Offset)
		}
	}
}

func TestMixedIndentInsideBracketIsIgnorable(t *testing.T) {
	src := []byte("x = (\n \t1\n)\n")
	tokens := lexPull(t, src, oneByteChunks(len(src)))
	assertPositions(t, src, tokens)
	for _, tok := range tokens {
		if tok.Kind == Indent || tok.Kind == Dedent {
			t.Fatalf("bracket continuation changed layout: %#v", tokens)
		}
	}
}

func TestBackslashContinuation(t *testing.T) {
	src := []byte("sum = 1 + \\\n    2\nnext\n")
	tokens := lexSink(t, src, oneByteChunks(len(src)))
	assertPositions(t, src, tokens)
	for _, tok := range tokens {
		if tok.Kind == Indent || tok.Kind == Dedent {
			t.Fatalf("backslash continuation changed layout: %#v", tokens)
		}
	}
	texts := tokenTexts(t, src, tokens)
	want := []string{
		"identifier:sum", "operator:=", "literal:1", "operator:+",
		"literal:2", "newline:\n",
		"identifier:next", "newline:\n",
	}
	if !reflect.DeepEqual(texts, want) {
		t.Fatalf("tokens = %v, want %v", texts, want)
	}
}

func TestBackslashOperatorWhenNotLineContinuation(t *testing.T) {
	src := []byte("a \\ b")
	tokens := lexPull(t, src, wholeChunk(len(src)))
	texts := tokenTexts(t, src, tokens)
	want := []string{
		"identifier:a", "operator:\\", "identifier:b", "newline:",
	}
	if !reflect.DeepEqual(texts, want) {
		t.Fatalf("tokens = %v, want %v", texts, want)
	}
}

func TestImplicitBracketContinuation(t *testing.T) {
	src := []byte("x = [\n    1,\n    # comment\n    {\n        k: 2,\n    },\n]\ny = (1 +\n     2)\n")
	tokens := lexPull(t, src, randomChunks(src))
	assertPositions(t, src, tokens)
	for _, tok := range tokens {
		if tok.Kind == Indent || tok.Kind == Dedent {
			t.Fatalf("implicit continuation changed layout: %#v", tokens)
		}
	}
}

func TestTripleQuotedInterpolationIsOpaque(t *testing.T) {
	src := []byte("x = f\"\"\"start {call({k: v})} {cfg[\"k\"]:>{w}.{p}f}\nline \"quote\" ] }\nend\"\"\"\ny\n")
	tokens := lexPull(t, src, oneByteChunks(len(src)))
	assertPositions(t, src, tokens)
	// The literal spans multiple physical lines, so compare by kind count and
	// literal boundaries instead of hand-building the multiline text.
	if len(tokens) != 6 {
		t.Fatalf("got %d tokens (%v), want 6", len(tokens), tokenTexts(t, src, tokens))
	}
	if tokens[2].Kind != Literal || tokens[2].Start != 4 || tokens[2].End != len(src)-3 {
		t.Fatalf("triple literal span = [%d,%d), want [4,%d)", tokens[2].Start, tokens[2].End, len(src)-3)
	}
	for _, tok := range tokens {
		if tok.Kind != Newline && tok.Kind != Literal && tok.Kind != Identifier && tok.Kind != Operator {
			t.Fatalf("unexpected token from inside triple string: %#v", tok)
		}
	}
}

func TestEOFClosesDedents(t *testing.T) {
	src := []byte("root\n    a\n        b")
	tokens := lexPull(t, src, byteChunksForTest(len(src)))
	var dedents []Token
	for _, tok := range tokens {
		if tok.Kind == Dedent {
			dedents = append(dedents, tok)
		}
	}
	if len(dedents) != 2 {
		t.Fatalf("got %d EOF dedents, want 2: %#v", len(dedents), tokens)
	}
	for _, tok := range dedents {
		if tok.Start != len(src) || tok.End != len(src) || tok.Line != 3 {
			t.Fatalf("EOF dedent = %#v, want zero-width at end on line 3", tok)
		}
	}
}

func byteChunksForTest(n int) []int { return oneByteChunks(n) }

func TestCRLFAndCRPositions(t *testing.T) {
	for _, src := range [][]byte{
		[]byte("root\r\n    child\r\nend\r\n"),
		[]byte("root\r    child\rend\r"),
	} {
		tokens := lexPull(t, src, oneByteChunks(len(src)))
		assertPositions(t, src, tokens)
		var got []Kind
		for _, tok := range tokens {
			got = append(got, tok.Kind)
		}
		want := []Kind{
			Identifier, Newline, Indent, Identifier, Newline,
			Dedent, Identifier, Newline,
		}
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("for %q got kinds %v, want %v", src, got, want)
		}
	}
}

func TestBracketMismatchAndUnclosed(t *testing.T) {
	cases := []struct {
		src  string
		code ErrorCode
	}{
		{"x = (]\n", ErrorBracketMismatch},
		{"x = )\n", ErrorBracketMismatch},
		{"x = (1", ErrorBrokenBracket},
		{"x = \"\"\"abc", ErrorUnterminatedString},
		{"x = 'abc\n", ErrorUnterminatedString},
	}
	for _, tc := range cases {
		t.Run(tc.src, func(t *testing.T) {
			l := NewLexer()
			if err := l.Feed([]byte(tc.src)); err != nil {
				t.Fatal(err)
			}
			drainToError(t, l)
			_ = l.Finish()
			drainToError(t, l)
			lexErr, ok := l.Err().(*LexError)
			if !ok || lexErr.Code != tc.code {
				t.Fatalf("err = %v, want code %v", l.Err(), tc.code)
			}
		})
	}
}

func drainToError(t *testing.T, l *Lexer) {
	t.Helper()
	for {
		if _, ok := l.Next(); !ok {
			return
		}
	}
}

func TestWorkingSetUnder32KB(t *testing.T) {
	size := unsafe.Sizeof(Lexer{})
	t.Logf("Lexer fixed working set: %d bytes", size)
	if size > 32*1024 {
		t.Fatalf("Lexer working set = %d bytes, want <= %d", size, 32*1024)
	}
}

func TestErrorsAreStreamingEquivalent(t *testing.T) {
	cases := [][]byte{
		[]byte("root\n \tchild\n"),
		[]byte("root\n    a\n  b\n"),
		[]byte("x = (]\n"),
		[]byte("x = [1, 2"),
		[]byte("x = \"\"\"never closes"),
		[]byte("x = 'abc\n"),
	}
	for _, src := range cases {
		whole, wholeErr := sinkLexRaw(src, len(src))
		for _, size := range []int{1, 2, 3, 7} {
			got, gotErr := sinkLexRaw(src, size)
			if !reflect.DeepEqual(got, whole) || !sameError(wholeErr, gotErr) {
				t.Fatalf("split %d differs for %q:\nwhole tokens %#v err %v\nsplit tokens %#v err %v",
					size, src, whole, wholeErr, got, gotErr)
			}
		}
	}
}

func sinkLexRaw(src []byte, chunk int) ([]Token, error) {
	if chunk <= 0 {
		chunk = 1
	}
	var out []Token
	l := NewLexer(func(tok Token) error {
		out = append(out, tok)
		return nil
	})
	for pos := 0; pos < len(src); pos += chunk {
		end := pos + chunk
		if end > len(src) {
			end = len(src)
		}
		if err := l.Feed(src[pos:end]); err != nil {
			return out, err
		}
	}
	if err := l.Finish(); err != nil {
		return out, err
	}
	return out, l.Err()
}

func sameError(a, b error) bool {
	if a == nil || b == nil {
		return a == nil && b == nil
	}
	ae, aok := a.(*LexError)
	be, bok := b.(*LexError)
	if !aok || !bok {
		return a.Error() == b.Error()
	}
	return ae.Code == be.Code &&
		ae.Offset == be.Offset &&
		ae.Line == be.Line &&
		ae.Column == be.Column
}

func FuzzChunkEquivalence(f *testing.F) {
	seeds := []string{
		"root\n    a\n# comment\n    b\nend\n",
		"x = [\n  1,\n  {\"k\": 2},\n]\n",
		"x = f\"\"\"a {call({k: v})} {x:{w}.{p}f}\nend\"\"\"\n",
		"x = 1 + \\\n    2\n",
		"root\n \tbad\n",
		"x = \"\"\"unterminated",
	}
	for _, seed := range seeds {
		f.Add([]byte(seed), uint8(1))
	}
	f.Fuzz(func(t *testing.T, src []byte, chunkSeed uint8) {
		if len(src) > 2048 {
			src = src[:2048]
		}
		whole, wholeErr := sinkLexRaw(src, len(src)+1)
		if len(src) == 0 {
			whole, wholeErr = sinkLexRaw(nil, 1)
		}
		sizes := []int{1, int(chunkSeed%31) + 1, 5, 13}
		for _, size := range sizes {
			got, gotErr := sinkLexRaw(src, size)
			if !reflect.DeepEqual(got, whole) || !sameError(wholeErr, gotErr) {
				t.Fatalf("chunk size %d differs for %q:\nwhole tokens %#v err %v\nsplit tokens %#v err %v",
					size, src, whole, wholeErr, got, gotErr)
			}
		}
	})
}

func TestSteadyDispatchIsAllocationFree(t *testing.T) {
	src := []byte("root\n    alpha = 1\n    beta = [1, 2, {\"k\": \"v\"}]\n    gamma = f\"\"\"x {call({a: b})}\"\"\"\nend\n")
	l := NewLexer(discardSink)
	allocs := testing.AllocsPerRun(1000, func() {
		l.Reset()
		if err := l.Feed(src); err != nil {
			panic(err)
		}
		if err := l.Finish(); err != nil {
			panic(err)
		}
	})
	if allocs != 0 {
		t.Fatalf("steady dispatch allocated %v times per run, want 0", allocs)
	}
}

func BenchmarkSteadyDispatch(b *testing.B) {
	src := []byte("root\n    alpha = 1\n    beta = [1, 2, {\"k\": \"v\"}]\n    gamma = f\"\"\"x {call({a: b})}\"\"\"\nend\n")
	l := NewLexer(discardSink)
	b.SetBytes(int64(len(src)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		l.Reset()
		if err := l.Feed(src); err != nil {
			b.Fatal(err)
		}
		if err := l.Finish(); err != nil {
			b.Fatal(err)
		}
	}
}
