package toml

import (
	"bytes"
	"fmt"
	"math"
	"reflect"
	"strings"
	"testing"
)

func TestBasicEvents(t *testing.T) {
	src := []byte("title = \"TOML\"\n[owner]\nname = \"Tom\"\n[[fruit]]\nname = \"apple\"\n[[fruit]]\nname = \"banana\"\n")
	events, err := ParseBytes(src)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := len(events), 7; got != want {
		t.Fatalf("event count = %d, want %d", got, want)
	}
	if events[0].PathString() != "title" || events[0].Value.Text != "TOML" {
		t.Fatalf("bad first event: %#v", events[0])
	}
	if events[1].Kind != EventTable || events[1].PathString() != "owner" {
		t.Fatalf("bad table event: %#v", events[1])
	}
	if events[3].Kind != EventArrayTable || events[3].PathString() != "fruit[0]" {
		t.Fatalf("bad array table event: %#v", events[3])
	}
	if events[5].Kind != EventArrayTable || events[5].PathString() != "fruit[1]" {
		t.Fatalf("bad second array table event: %#v", events[5])
	}
	if events[6].PathString() != "fruit[1].name" {
		t.Fatalf("bad array key path: %s", events[6].PathString())
	}
}

func TestChunkEquivalence(t *testing.T) {
	src := []byte(`
title = "chunked"
multi = """
first
second \
    third
"""
literal = '''
line one
line two
'''
nums = [0x1_f, 0o7_7, 0b1010, 1_000, 1.25e+2, inf, nan]
date = 1979-05-27T07:32:00.123456789-07:00
local = 1979-05-27 07:32:00.5
inline = { a.b = 1, c = { d = [1, 2,] } }

[a.b]
x = "y"
[[a.c]]
n = 1
`)
	whole, err := ParseBytes(src)
	if err != nil {
		t.Fatal(err)
	}
	if got, err := chunkedEvents(src, 1); err != nil {
		t.Fatal(err)
	} else if !reflect.DeepEqual(eventText(whole), eventText(got)) {
		t.Fatalf("one-byte chunks differ")
	}
	if got, err := chunkedEvents(src, 7); err != nil {
		t.Fatal(err)
	} else if !reflect.DeepEqual(eventText(whole), eventText(got)) {
		t.Fatalf("seven-byte chunks differ")
	}
}

func eventText(events []Event) []string {
	out := make([]string, len(events))
	for i, ev := range events {
		out[i] = ev.Kind.String() + "|" + ev.PathString() + "|" +
			ev.Position.String() + "|" + ev.ValuePosition.String() + "|" + ev.Value.String()
	}
	return out
}

func chunkedEvents(src []byte, size int) ([]Event, error) {
	p := NewParser()
	var all []Event
	for i := 0; i < len(src); i += size {
		end := i + size
		if end > len(src) {
			end = len(src)
		}
		ev, err := p.Feed(src[i:end])
		if err != nil {
			return all, err
		}
		all = append(all, ev...)
	}
	ev, err := p.Close()
	all = append(all, ev...)
	return all, err
}

func TestStringsAndQuotes(t *testing.T) {
	tests := []struct {
		src  string
		want string
	}{
		{`x = """abc"""`, "abc"},
		{"x = \"\"\"\nabc\n\"\"\"", "abc\n"},
		{`x = """abc""""`, `abc"`},
		{`x = """abc"""""`, `abc""`},
		{"x = '''abc''''", `abc'`},
		{`x = "\u0041\U0001F600"`, "A😀"},
		{"x = \"\"\"line \\\n   next\"\"\"", "line next"},
		{"x = \"\"\"line \\   \n   next\"\"\"", "line next"},
	}
	for _, tt := range tests {
		events, err := ParseBytes([]byte(tt.src))
		if err != nil {
			t.Errorf("%q: %v", tt.src, err)
			continue
		}
		if got := events[0].Value.Text; got != tt.want {
			t.Errorf("%q: got %q, want %q", tt.src, got, tt.want)
		}
	}
}

func TestNumbersAndDates(t *testing.T) {
	src := []byte(`a = 0xDEAD_BEEF
b = 0o755
c = 0b1101
d = -9223372036854775808
e = +1_000
f = 1.5
g = -2e-3
h = inf
i = -inf
j = nan
k = 1979-05-27
l = 07:32:00.999999999
m = 1979-05-27T07:32:00
n = 1979-05-27T07:32:00Z
o = 1979-05-27 07:32:00+07:30
`)
	events, err := ParseBytes(src)
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 15 {
		t.Fatalf("events = %d", len(events))
	}
	if events[0].Value.Integer != 0xDEADBEEF {
		t.Fatal("hex")
	}
	if events[3].Value.Integer != math.MinInt64 {
		t.Fatal("min int")
	}
	if !math.IsInf(events[7].Value.Float, 1) || !math.IsInf(events[8].Value.Float, -1) {
		t.Fatal("inf")
	}
	if !math.IsNaN(events[9].Value.Float) {
		t.Fatal("nan")
	}
	if events[10].Value.Date != (LocalDate{1979, 5, 27}) {
		t.Fatal("local date")
	}
	if events[12].Value.Kind != ValueLocalDateTime {
		t.Fatal("local datetime")
	}
	if events[13].Value.OffsetSeconds != 0 {
		t.Fatal("z offset")
	}
	if events[14].Value.OffsetSeconds != 7*3600+30*60 {
		t.Fatal("offset")
	}
}

func TestSemanticErrors(t *testing.T) {
	tests := []struct {
		name string
		src  string
	}{
		{"duplicate key", "a = 1\na = 2\n"},
		{"duplicate dotted key", "a.b = 1\na.b = 2\n"},
		{"duplicate table", "[a]\n[a]\n"},
		{"table conflicts with value", "a = 1\n[a]\n"},
		{"extend inline", `a = { b = 1 }` + "\na.c = 2\n"},
		{"extend inline in inline", `a = { b = { c = 1 }, b.d = 2 }` + "\n"},
		{"inline newline", "a = { b = 1,\n c = 2 }\n"},
		{"inline trailing comma", "a = { b = 1, }\n"},
		{"array table conflicts table", "[[a]]\n[a]\n"},
		{"table conflicts array table", "[a]\n[[a]]\n"},
		{"dotted table then header", "a.b = 1\n[a]\n"},
	}
	for _, tt := range tests {
		_, err := ParseBytes([]byte(tt.src))
		if err == nil {
			t.Errorf("%s: expected error", tt.name)
		}
	}
}

func TestEarlyErrors(t *testing.T) {
	tests := []struct {
		name string
		src  string
	}{
		{"surrogate", `x = "\uD800"`},
		{"too large codepoint", `x = "\U00110000"`},
		{"unclosed multiline", "x = \"\"\"abc"},
		{"newline in inline", "x = {a=1\n"},
		{"bad int underscore", "x = 1__2\n"},
		{"leading zero", "x = 01\n"},
		{"bad float", "x = 1.\n"},
		{"bad date", "x = 2019-02-29\n"},
	}
	for _, tt := range tests {
		_, err := ParseBytes([]byte(tt.src))
		if err == nil {
			t.Errorf("%s: expected error", tt.name)
		}
	}
}

func TestDecode(t *testing.T) {
	src := []byte("[a]\nb = 1\n[[c]]\nd = 2\n[[c]]\nd = 3\n")
	doc, err := DecodeBytes(src)
	if err != nil {
		t.Fatal(err)
	}
	want := map[string]any{
		"a": map[string]any{"b": int64(1)},
		"c": []map[string]any{{"d": int64(2)}, {"d": int64(3)}},
	}
	if !reflect.DeepEqual(doc, want) {
		t.Fatalf("doc = %#v, want %#v", doc, want)
	}
}

func TestReader(t *testing.T) {
	src := []byte("a.b = 1\n")
	var got []Event
	err := ParseReader(bytes.NewBuffer(src), func(ev Event) error {
		got = append(got, ev)
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 || got[0].PathString() != "a.b" || got[0].Value.Integer != 1 {
		t.Fatalf("bad reader event: %#v", got)
	}
}

func TestValueString(t *testing.T) {
	events, err := ParseBytes([]byte("a = \"a\\tb\"\nb = [1, \"x\"]\n"))
	if err != nil {
		t.Fatal(err)
	}
	if got := events[0].Value.String(); got != `"a\tb"` {
		t.Fatalf("string rendering = %s", got)
	}
	if got := events[1].Value.String(); got != `[1, "x"]` {
		t.Fatalf("array rendering = %s", got)
	}
}

func TestNoTrailingEventLeak(t *testing.T) {
	p := NewParser()
	a, err := p.Feed([]byte("a=1\n"))
	if err != nil || len(a) != 1 {
		t.Fatal(err)
	}
	saved := a[0]
	b, err := p.Feed([]byte("b=2\n"))
	if err != nil || len(b) != 1 {
		t.Fatal(err)
	}
	if saved.PathString() != "a" {
		t.Fatalf("previous event was overwritten: %#v", saved)
	}
}

func FuzzParse(f *testing.F) {
	for _, src := range []string{
		"a=1\n",
		"x = \"\"\"hello\"\"\"\n",
		"[a.b]\nc=1\n",
		"a={b=[1,2]}\n",
	} {
		f.Add([]byte(src))
	}
	f.Fuzz(func(t *testing.T, data []byte) {
		_, _ = ParseBytes(data)
	})
}

func TestUnicodeRaw(t *testing.T) {
	src := []byte("x = \"中文\"\n# 注释\n")
	events, err := ParseBytes(src)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(events[0].Value.Text, "中文") {
		t.Fatal("unicode")
	}
}

func BenchmarkParseLarge(b *testing.B) {
	var buf bytes.Buffer
	for n := 0; buf.Len() < 1024*1024; n++ {
		fmt.Fprintf(&buf, "key%d = \"a moderately sized value used by schedulers\"\nnumber%d = 1_234_567\nstamp%d = 2026-12-10T00:00:00Z\n", n, n, n)
	}
	data := buf.Bytes()
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		p := NewParser()
		p.SetEventHandler(func(*Event) error { return nil })
		if _, err := p.Feed(data); err != nil {
			b.Fatal(err)
		}
		if _, err := p.Close(); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParseArrayLarge(b *testing.B) {
	var buf bytes.Buffer
	for n := 0; buf.Len() < 1024*1024; n++ {
		fmt.Fprintf(&buf, "[[jobs]]\nid = %d\nname = \"scheduler job with a reasonably long name\"\nstamp = 2026-12-10T00:00:00Z\n", n)
	}
	data := buf.Bytes()
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		p := NewParser()
		p.SetEventHandler(func(*Event) error { return nil })
		if _, err := p.Feed(data); err != nil {
			b.Fatal(err)
		}
		if _, err := p.Close(); err != nil {
			b.Fatal(err)
		}
	}
}
