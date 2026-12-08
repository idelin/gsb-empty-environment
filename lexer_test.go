package lexer

import (
	"bytes"
	"io"
	"math/rand"
	"reflect"
	"strings"
	"testing"
)

func mustLex(t *testing.T, src string) []Token {
	t.Helper()
	toks, err := LexString(src)
	if err != nil {
		t.Fatalf("LexString(%q): %v", src, err)
	}
	return toks
}

func kinds(toks []Token) []Kind {
	out := make([]Kind, len(toks))
	for i := range toks {
		out[i] = toks[i].Kind
	}
	return out
}

func TestBasicTags(t *testing.T) {
	src := `hello {{ name }}! {% if ok %}yes{# note #}{% endif %}`
	toks := mustLex(t, src)
	wantKinds := []Kind{TokenText, TokenVariable, TokenText, TokenBlock, TokenText, TokenComment, TokenBlock}
	if got := kinds(toks); !reflect.DeepEqual(got, wantKinds) {
		t.Fatalf("kinds = %v, want %v", got, wantKinds)
	}
	for i, tok := range toks {
		if tok.Text != src[tok.Start:tok.End] {
			t.Fatalf("token %d text %q does not match span %d:%d %q", i, tok.Text, tok.Start, tok.End, src[tok.Start:tok.End])
		}
	}
	if toks[1].Value != " name " {
		t.Fatalf("variable value = %q", toks[1].Value)
	}
}

func TestWhitespaceControl(t *testing.T) {
	tests := []struct {
		src       string
		wantKinds []Kind
		wantText  []string
	}{
		{
			src:       "a  \n \t{{- x -}} \n\r\n b",
			wantKinds: []Kind{TokenText, TokenVariable, TokenText},
			wantText:  []string{"a", "{{- x -}}", "b"},
		},
		{
			src:       "a  \n {{ x }} \n b",
			wantKinds: []Kind{TokenText, TokenVariable, TokenText},
			wantText:  []string{"a  \n ", "{{ x }}", " \n b"},
		},
		{
			src:       "a  \n {{- x }} \n b",
			wantKinds: []Kind{TokenText, TokenVariable, TokenText},
			wantText:  []string{"a", "{{- x }}", " \n b"},
		},
		{
			src:       "a  \n {{ x -}} \n b",
			wantKinds: []Kind{TokenText, TokenVariable, TokenText},
			wantText:  []string{"a  \n ", "{{ x -}}", "b"},
		},
	}
	for _, tt := range tests {
		toks := mustLex(t, tt.src)
		if got := kinds(toks); !reflect.DeepEqual(got, tt.wantKinds) {
			t.Fatalf("%q: kinds = %v, want %v", tt.src, got, tt.wantKinds)
		}
		for i, want := range tt.wantText {
			if toks[i].Text != want {
				t.Fatalf("%q: token %d text = %q, want %q", tt.src, i, toks[i].Text, want)
			}
		}
	}
}

func TestQuotedCloseDelimiters(t *testing.T) {
	src := `{{ "a}}b\"c" }}|{% set x = "%} not close" %}|{# }} #}`
	toks := mustLex(t, src)
	if len(toks) != 5 {
		t.Fatalf("got %d tokens: %v", len(toks), toks)
	}
	if toks[0].Value != ` "a}}b\"c" ` {
		t.Fatalf("variable body = %q", toks[0].Value)
	}
	if toks[2].Value != ` set x = "%} not close" ` {
		t.Fatalf("block body = %q", toks[2].Value)
	}
}

func TestRawBlock(t *testing.T) {
	src := `A{% raw %}  {{ x }} {% endrawx %} {% if y %} {%- endraw -%} B`
	toks := mustLex(t, src)
	wantKinds := []Kind{TokenText, TokenBlock, TokenText, TokenBlock, TokenText}
	if got := kinds(toks); !reflect.DeepEqual(got, wantKinds) {
		t.Fatalf("kinds = %v, want %v", got, wantKinds)
	}
	if toks[0].Text != "A" {
		t.Fatalf("leading text = %q", toks[0].Text)
	}
	if toks[2].Raw != true {
		t.Fatalf("raw body token not marked Raw: %#v", toks[2])
	}
	if toks[2].Text != "  {{ x }} {% endrawx %} {% if y %}" {
		t.Fatalf("raw body = %q", toks[2].Text)
	}
	if toks[3].Name != "endraw" || !toks[3].TrimLeft || !toks[3].TrimRight {
		t.Fatalf("endraw token = %#v", toks[3])
	}
	if toks[4].Text != "B" {
		t.Fatalf("trailing text = %q", toks[4].Text)
	}
}

func TestStreamEquivalence(t *testing.T) {
	src := strings.Repeat("prefix ", 700) +
		"\n\t {{- \"quoted }}\" -}} \n" +
		"{% raw %}x {% endrawx %} y {%- endraw -%}" +
		strings.Repeat(" tail", 500)

	whole, err := LexString(src)
	if err != nil {
		t.Fatal(err)
	}

	l := NewLexer()
	var one []Token
	for i := 0; i < len(src); i++ {
		toks, err := l.FeedByte(src[i])
		if err != nil {
			t.Fatalf("feed byte %d: %v", i, err)
		}
		one = append(one, toks...)
	}
	end, err := l.Finish()
	if err != nil {
		t.Fatal(err)
	}
	one = append(one, end...)

	one = trimEOF(one)
	if !reflect.DeepEqual(whole, one) {
		t.Fatalf("whole and byte-at-a-time streams differ:\nwhole=%v\none=%v", whole, one)
	}
}

func TestReaderAndLexerEquivalent(t *testing.T) {
	src := `{{ a }}{% raw %}{{ b }}{% endraw %}{# c #}`
	whole, err := LexString(src)
	if err != nil {
		t.Fatal(err)
	}

	r := &stutteringReader{data: []byte(src), max: 1}
	got, err := LexReader(r)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(whole, got) {
		t.Fatalf("reader stream differs:\nwhole=%v\ngot=%v", whole, got)
	}
}

func TestPreloadedConstructors(t *testing.T) {
	src := "a{{ b }}"
	for _, l := range []*Lexer{NewLexerString(src), NewLexer(src), NewTemplateLexer(src), NewScanner(src)} {
		var got []Token
		for {
			tok, err := l.Next()
			if err == io.EOF {
				break
			}
			if err != nil {
				t.Fatal(err)
			}
			got = append(got, tok)
		}
		got = trimEOF(got)
		want := mustLex(t, src)
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("constructor stream = %v, want %v", got, want)
		}
	}
}

type stutteringReader struct {
	data []byte
	max  int
}

func (r *stutteringReader) Read(p []byte) (int, error) {
	if len(r.data) == 0 {
		return 0, io.EOF
	}
	n := r.max
	if n > len(r.data) {
		n = len(r.data)
	}
	if n > len(p) {
		n = len(p)
	}
	copy(p, r.data[:n])
	r.data = r.data[n:]
	return n, nil
}

func TestLargeTextIsStreamed(t *testing.T) {
	src := strings.Repeat("x", textChunkSize*3+17)
	toks := mustLex(t, src)
	if len(toks) < 4 {
		t.Fatalf("expected chunked text, got %d tokens", len(toks))
	}
	if toks[0].End != textChunkSize {
		t.Fatalf("first chunk end = %d", toks[0].End)
	}
}

func TestLargeTagIsSplitAndBounded(t *testing.T) {
	body := strings.Repeat("a", maxTagPending+textChunkSize+20)
	src := "{{" + body + "}}"
	toks := mustLex(t, src)
	if len(toks) < 3 {
		t.Fatalf("expected split tag, got %d tokens: %v", len(toks), kinds(toks))
	}
	if toks[0].Kind != TokenVariableStart || toks[len(toks)-1].Kind != TokenVariableEnd {
		t.Fatalf("unexpected split kinds: %v", kinds(toks))
	}
	var got bytes.Buffer
	for _, tok := range toks {
		got.WriteString(tok.Text)
	}
	if got.String() != src {
		t.Fatalf("split tag text mismatch")
	}
}

func TestNoWholeInputBuffering(t *testing.T) {
	l := NewLexer()
	chunk := []byte(strings.Repeat("z", 4096))
	var first []Token
	for i := 0; i < 100; i++ {
		toks, err := l.Feed(chunk)
		if err != nil {
			t.Fatal(err)
		}
		if len(toks) > 0 {
			first = toks
			break
		}
	}
	if len(first) == 0 {
		t.Fatal("no text token emitted before end of input")
	}
	if len(l.pending.buf)+len(l.textCand)+len(l.tag.body)+len(l.raw.cand) > MaxPendingBytes {
		t.Fatalf("pending state too large: %d", len(l.pending.buf)+len(l.textCand)+len(l.tag.body)+len(l.raw.cand))
	}
}

func TestRawWhitespaceControl(t *testing.T) {
	tests := []struct {
		src   string
		kinds []Kind
		texts []string
	}{
		{
			src:   "A  {%- raw -%}  B  {%- endraw %}\nC",
			kinds: []Kind{TokenText, TokenBlock, TokenText, TokenBlock, TokenText},
			texts: []string{"A", "{%- raw -%}", "B", "{%- endraw %}", "\nC"},
		},
		{
			src:   "{% raw %}  B  {% endraw -%}  C",
			kinds: []Kind{TokenBlock, TokenText, TokenBlock, TokenText},
			texts: []string{"{% raw %}", "  B  ", "{% endraw -%}", "C"},
		},
	}
	for _, tt := range tests {
		toks := mustLex(t, tt.src)
		if got := kinds(toks); !reflect.DeepEqual(got, tt.kinds) {
			t.Fatalf("%q kinds = %v", tt.src, got)
		}
		for i, want := range tt.texts {
			if toks[i].Text != want {
				t.Fatalf("%q token %d text = %q, want %q", tt.src, i, toks[i].Text, want)
			}
		}
	}
}

func TestTrimWithNoPrecedingWhitespace(t *testing.T) {
	tests := []struct {
		src   string
		kinds []Kind
		texts []string
	}{
		{
			src:   "a{{-x-}}b",
			kinds: []Kind{TokenText, TokenVariable, TokenText},
			texts: []string{"a", "{{-x-}}", "b"},
		},
		{
			src:   "{% raw %}B{%- endraw %}C",
			kinds: []Kind{TokenBlock, TokenText, TokenBlock, TokenText},
			texts: []string{"{% raw %}", "B", "{%- endraw %}", "C"},
		},
		{
			src:   "{% raw %}B {%- endraw %}C",
			kinds: []Kind{TokenBlock, TokenText, TokenBlock, TokenText},
			texts: []string{"{% raw %}", "B", "{%- endraw %}", "C"},
		},
	}
	for _, tt := range tests {
		toks := mustLex(t, tt.src)
		if got := kinds(toks); !reflect.DeepEqual(got, tt.kinds) {
			t.Fatalf("%q kinds = %v", tt.src, got)
		}
		for i, want := range tt.texts {
			if toks[i].Text != want {
				t.Fatalf("%q token %d text = %q, want %q", tt.src, i, toks[i].Text, want)
			}
		}
	}
}

func TestCrossChunkNarrowBoundaries(t *testing.T) {
	inputs := []string{
		"a{{{x}}}b",
		"a{{-x-}}b",
		"{%-if x-%}y{%endif%}",
		"{#- c -#}",
		"{% raw %}{% endrawx %}{%endraw%}",
		`{{ "}}" }}{% set x = '%}' %}`,
		strings.Repeat(" ", 9000) + "{{- z }}",
		"{% raw %}" + strings.Repeat("q", 9000) + "{% endraw %}",
		"{{" + strings.Repeat("z", maxTagPending+textChunkSize+20) + "-}}",
		"{#" + strings.Repeat("c", maxTagPending+100) + "-#}",
	}
	for _, src := range inputs {
		whole, err := LexAll([]byte(src))
		if err != nil {
			t.Fatalf("%q: %v", src, err)
		}
		for i, tok := range whole {
			if tok.End > len(src) || tok.Text != src[tok.Start:tok.End] {
				t.Fatalf("%q token %d has bad span/text: %#v", src, i, tok)
			}
		}
		for _, chunk := range []int{1, 2, 3, 4, 5, 7, 4095, 4096, 4097} {
			l := NewLexer()
			var got []Token
			for i := 0; i < len(src); i += chunk {
				j := i + chunk
				if j > len(src) {
					j = len(src)
				}
				toks, err := l.Feed([]byte(src[i:j]))
				if err != nil {
					t.Fatalf("%q chunk %d: %v", src, chunk, err)
				}
				got = append(got, toks...)
			}
			end, err := l.Finish()
			if err != nil {
				t.Fatalf("%q chunk %d finish: %v", src, chunk, err)
			}
			got = append(got, end...)
			if !reflect.DeepEqual(whole, got) {
				t.Fatalf("%q chunk size %d differs", src, chunk)
			}
		}
	}
}

func TestRandomizedChunkEquivalence(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	alphabet := []string{
		"a", "b", " ", "\n", "\t", "{", "}", "%", "#", "-", `"`, `'`, `\`,
		"{{", "}}", "{%", "%}", "{#", "#}", "{{-", "-}}", "{%-", "-%}",
		"raw", "endraw", "endrawx", "if",
	}
	for iter := 0; iter < 250; iter++ {
		var b strings.Builder
		for n := rng.Intn(80); n > 0; n-- {
			b.WriteString(alphabet[rng.Intn(len(alphabet))])
		}
		src := b.String()
		whole, wholeErr := LexAll([]byte(src))
		for _, chunk := range []int{1, 3, 11, 4096} {
			l := NewLexer()
			var got []Token
			for i := 0; i < len(src); i += chunk {
				j := i + chunk
				if j > len(src) {
					j = len(src)
				}
				toks, err := l.Feed([]byte(src[i:j]))
				got = append(got, toks...)
				if err != nil && wholeErr == nil {
					t.Fatalf("iter %d source %q chunk %d: unexpected error %v", iter, src, chunk, err)
				}
			}
			end, err := l.Finish()
			got = append(got, end...)
			if !reflect.DeepEqual(whole, got) {
				t.Fatalf("iter %d source %q chunk %d differs\nwhole=%v\ngot=%v", iter, src, chunk, whole, got)
			}
			if wholeErr != nil && err == nil {
				t.Fatalf("iter %d source %q: missing expected error %v", iter, src, wholeErr)
			}
		}
	}
}

func TestTokenSpansAndBounds(t *testing.T) {
	src := strings.Repeat(" \n", MaxPendingBytes) + "{{- x -}}" + strings.Repeat(" y", 4000)
	toks := mustLex(t, src)
	prev := 0
	for i, tok := range toks {
		if tok.Start < prev || tok.End < tok.Start {
			t.Fatalf("token %d has non-monotonic span %d:%d after %d", i, tok.Start, tok.End, prev)
		}
		if tok.End > len(src) {
			t.Fatalf("token %d end beyond source: %d", i, tok.End)
		}
		if tok.Text != src[tok.Start:tok.End] {
			t.Fatalf("token %d text mismatch: %q vs %q", i, tok.Text, src[tok.Start:tok.End])
		}
		prev = tok.End
	}

	l := NewLexer()
	for i := 0; i < len(src); i++ {
		_, _ = l.FeedByte(src[i])
		if got := len(l.pending.buf) + len(l.textCand) + len(l.tag.body) + len(l.tag.streamBuf) + len(l.raw.cand); got > MaxPendingBytes {
			t.Fatalf("at byte %d state is %d bytes", i, got)
		}
	}
}

func TestOverflowWhitespaceRetroactiveTrim(t *testing.T) {
	src := "A" + strings.Repeat(" \n", MaxPendingBytes) + "{{- x }}B"
	toks := mustLex(t, src)
	var sawEligible bool
	for _, tok := range toks {
		if tok.TrimEligible {
			sawEligible = true
		}
		if tok.Kind == TokenVariable {
			if !tok.TrimLeft || tok.TrimStart != 1 {
				t.Fatalf("variable trim metadata = %#v", tok)
			}
		}
	}
	if !sawEligible {
		t.Fatal("expected overflow whitespace token to be trim-eligible")
	}
	if got := LiteralText(toks); got != "AB" {
		t.Fatalf("literal text = %q, want %q", got, "AB")
	}
}

func TestIncompleteInputErrors(t *testing.T) {
	tests := []string{"a{{", "a{%", "a{#", "a{% raw %}x", `a{{ "unterminated`}
	for _, src := range tests {
		toks, err := LexString(src)
		if err == nil {
			t.Fatalf("%q: expected an error, got tokens %v", src, toks)
		}
		for _, tok := range toks {
			if tok.Text != src[tok.Start:tok.End] {
				t.Fatalf("%q: bad partial token %#v", src, tok)
			}
		}
	}
	for _, src := range []string{"", "a{", "{", "{{ x }}"} {
		if _, err := LexString(src); err != nil {
			t.Fatalf("%q: unexpected error %v", src, err)
		}
	}
}
