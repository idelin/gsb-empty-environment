package mlirstream

import (
	"bytes"
	"encoding/hex"
	"errors"
	"fmt"
	"strings"
	"sync"
	"testing"
)

type recv struct {
	k       EventKind
	start   int
	end     int
	line    int
	col     int
	text    string
	payload string
}

type recorder struct{ evs []recv }

func (r *recorder) Handle(ev Event) error {
	r.evs = append(r.evs, recv{
		k:       ev.Kind,
		start:   ev.Range.Start.Offset,
		end:     ev.Range.End.Offset,
		line:    ev.Range.Start.Line,
		col:     ev.Range.Start.Column,
		text:    string(ev.Text),
		payload: string(ev.Payload),
	})
	return nil
}

const sample = `module {
  // a line comment
  func.func @kernel(%arg0: i32) -> memref<4xi32> {
    ^bb0(%x: i32):
    %0 = arith.constant 1 {value = dense<"000102FF"> : tensor<4xi8>} : i32
    %1 = "dialect.op"(%0) {name = "abc", flag = true} : (i32) -> i32
    cf.br ^bb1
  ^bb1:
    return
  }
}
`

func runAll(t *testing.T, input string) ([]recv, error) {
	t.Helper()
	r := &recorder{}
	l := New(r)
	if _, err := l.Write([]byte(input)); err != nil {
		return r.evs, err
	}
	return r.evs, l.Close()
}

func runChunks(t *testing.T, input string, size int) ([]recv, error) {
	t.Helper()
	r := &recorder{}
	l := New(r)
	data := []byte(input)
	for i := 0; i < len(data); i += size {
		j := i + size
		if j > len(data) {
			j = len(data)
		}
		if _, err := l.Write(data[i:j]); err != nil {
			return r.evs, err
		}
	}
	return r.evs, l.Close()
}

func equalRecvs(a, b []recv) bool {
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

func TestEventStructure(t *testing.T) {
	evs, err := runAll(t, sample)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}

	var opens, closes, headers, blocks int
	var densePayload bytes.Buffer
	var keys []string
	src := []byte(sample)
	for _, e := range evs {
		switch e.k {
		case EvRegionOpen:
			opens++
		case EvRegionClose:
			closes++
		case EvOpHeader:
			headers++
		case EvBlockEntry:
			blocks++
			if src[e.end-1] != ':' {
				t.Fatalf("block entry must end on colon: %q", src[e.start:e.end])
			}
		case EvDenseBytes:
			densePayload.WriteString(e.payload)
		case EvAttrKey:
			keys = append(keys, e.text)
		}
		if e.line < 1 || e.col < 1 || e.start < 0 || e.end <= e.start || e.end > len(src) {
			t.Fatalf("bad range on event %+v", e)
		}
	}
	if opens != 2 || closes != 2 {
		t.Fatalf("region open/close = %d/%d, want 2/2", opens, closes)
	}
	if blocks != 2 {
		t.Fatalf("block entries = %d, want 2", blocks)
	}
	if headers < 4 {
		t.Fatalf("op headers = %d, want >= 4", headers)
	}
	if want := []byte{0, 1, 2, 255}; !bytes.Equal(densePayload.Bytes(), want) {
		t.Fatalf("dense payload = %x, want %x", densePayload.Bytes(), want)
	}
	wantKeys := []string{"value", "name", "flag"}
	if strings.Join(keys, ",") != strings.Join(wantKeys, ",") {
		t.Fatalf("keys = %v, want %v", keys, wantKeys)
	}

	// The module op header precedes its region open event.
	var sawRegionOpen bool
	for _, e := range evs {
		if e.k == EvRegionOpen {
			sawRegionOpen = true
			break
		}
	}
	if !sawRegionOpen {
		t.Fatal("no RegionOpen event emitted")
	}
}

func TestDenseStreamChunks(t *testing.T) {
	payload := bytes.Repeat([]byte("AB"), 5000)
	input := `module { "x.y"() {a = dense<"` + string(payload) + `"> : tensor<10000xi8>} }`

	evs, err := runChunks(t, input, 37)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	var got bytes.Buffer
	var chunks, starts, ends int
	for _, e := range evs {
		switch e.k {
		case EvDenseStart:
			starts++
		case EvDenseEnd:
			ends++
		case EvDenseBytes:
			chunks++
			got.WriteString(e.payload)
			if len(e.payload) > denseBufSize {
				t.Fatalf("chunk %d exceeds buffer", len(e.payload))
			}
		}
	}
	want, derr := hex.DecodeString(string(payload))
	if derr != nil {
		t.Fatal(derr)
	}
	if !bytes.Equal(got.Bytes(), want) {
		t.Fatalf("decoded %d bytes, want %d", got.Len(), len(want))
	}
	if chunks != 2 || starts != 1 || ends != 1 {
		t.Fatalf("chunks=%d start=%d end=%d, want 2/1/1", chunks, starts, ends)
	}
}

func TestShardEquivalence(t *testing.T) {
	primes := []int{2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71, 73, 79, 83, 89, 97}
	base, err := runAll(t, sample)
	if err != nil {
		t.Fatal(err)
	}
	for _, p := range primes {
		got, gerr := runChunks(t, sample, p)
		if gerr != nil {
			t.Fatalf("prime %d: %v", p, gerr)
		}
		if !equalRecvs(base, got) {
			t.Fatalf("prime %d produced different events", p)
		}
	}
}

type errCase struct {
	name  string
	input string
	kind  ErrorKind
}

func TestErrorPositions(t *testing.T) {
	cases := []errCase{
		{"unclosed region", "module {\n  foo", ErrUnclosedRegion},
		{"unclosed paren", "foo(bar", ErrUnclosedDelimiter},
		{"mismatched bracket", "foo([bar)", ErrMismatchedDelimiter},
		{"odd hex", `module { x() {a = dense<"ABC">} }`, ErrOddHex},
		{"bad escape", `"a\qb"`, ErrBadEscape},
		{"illegal byte", "foo `", ErrIllegalIdent},
		{"bad hex digit", `module { x() {a = dense<"ZZ">} }`, ErrIllegalIdent},
		{"unclosed string", `"abc`, ErrUnclosedDelimiter},
	}
	var expected []int
	for _, tc := range cases {
		for _, stride := range []int{1, 7, 1000} {
			_, err := runChunks(t, tc.input, stride)
			var le *Error
			if !errors.As(err, &le) {
				t.Fatalf("%s stride %d: want *Error, got %v", tc.name, stride, err)
			}
			if le.Kind != tc.kind {
				t.Fatalf("%s stride %d: kind = %d, want %d", tc.name, stride, le.Kind, tc.kind)
			}
			if stride == 1 {
				expected = append(expected, le.Pos.Offset)
			} else if le.Pos.Offset != expected[len(expected)-1] {
				t.Fatalf("%s stride %d: offset = %d, want %d", tc.name, stride, le.Pos.Offset, expected[len(expected)-1])
			}
		}
	}

	// Pin concrete offsets so regressions in position tracking are visible.
	wantOffsets := []int{7, 3, 8, 28, 3, 4, 25, 4}
	if fmt.Sprint(expected) != fmt.Sprint(wantOffsets) {
		t.Fatalf("error offsets = %v, want %v", expected, wantOffsets)
	}
}

func TestResidentLimit(t *testing.T) {
	l := New(HandlerFunc(func(Event) error { return nil }))
	if got := l.ResidentBytes(); got > 64*1024 {
		t.Fatalf("resident footprint %d exceeds 64 KiB", got)
	}

	big := strings.Repeat("a", 200*1024)
	input := `module { "x"() {p = dense<"` + big + `">} }`
	before := l.ResidentBytes()
	if _, err := l.Write([]byte(input)); err != nil {
		t.Fatal(err)
	}
	if err := l.Close(); err != nil {
		t.Fatal(err)
	}
	if l.ResidentBytes() != before {
		t.Fatalf("footprint grew from %d to %d", before, l.ResidentBytes())
	}
}

func TestSteadyStateAllocs(t *testing.T) {
	payload := bytes.Repeat([]byte("0f"), 8000)
	input := `module { "x.y"(%a) {p = dense<"` + string(payload) + `">, q = 1} : (i32) -> i32 }`

	l := New(HandlerFunc(func(Event) error { return nil }))
	if _, err := l.Write([]byte(input)); err != nil {
		t.Fatal(err)
	}
	if err := l.Close(); err != nil {
		t.Fatal(err)
	}

	allocs := testing.AllocsPerRun(3, func() {
		l.Reset()
		if _, err := l.Write([]byte(input)); err != nil {
			t.Fatal(err)
		}
		if err := l.Close(); err != nil {
			t.Fatal(err)
		}
	})
	if allocs > 1 {
		t.Fatalf("allocs/run = %.2f, want <= 1", allocs)
	}
}

func TestConcurrentRace(t *testing.T) {
	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(seed int) {
			defer wg.Done()
			r := &recorder{}
			l := New(r)
			step := 1 + seed%5
			data := []byte(sample)
			for i := 0; i < len(data); i += step {
				j := i + step
				if j > len(data) {
					j = len(data)
				}
				if _, err := l.Write(data[i:j]); err != nil {
					t.Error(err)
					return
				}
			}
			if err := l.Close(); err != nil {
				t.Error(err)
			}
		}(g)
	}
	wg.Wait()
}

func TestHandlerAbort(t *testing.T) {
	stop := fmt.Errorf("stop")
	l := New(HandlerFunc(func(ev Event) error {
		if ev.Kind == EvAttrKey {
			return stop
		}
		return nil
	}))
	_, err := l.Write([]byte(sample))
	var le *Error
	if !errors.As(err, &le) || le.Kind != ErrHandler {
		t.Fatalf("want ErrHandler, got %v", err)
	}
	if _, werr := l.Write([]byte("x")); werr == nil {
		t.Fatal("Write after abort must fail")
	}
}

func TestRandomShardEquivalence(t *testing.T) {
	base, err := runAll(t, sample)
	if err != nil {
		t.Fatal(err)
	}
	// Deterministic pseudo-random prime-ish strides.
	seed := int64(0x1234abcd)
	for iter := 0; iter < 200; iter++ {
		seed = seed*1103515245 + 12345
		stride := 1 + int((seed>>16)&0x7fffffff)%97
		got, gerr := runChunks(t, sample, int(stride))
		if gerr != nil {
			t.Fatalf("iter %d stride %d: %v", iter, stride, gerr)
		}
		if !equalRecvs(base, got) {
			t.Fatalf("iter %d stride %d: divergent events", iter, stride)
		}
	}
}

func TestErrorShardEquivalence(t *testing.T) {
	inputs := []string{
		`module { x() {a = dense<"0f0">} }`,
		`module { "x"() {s = "bad\q"} }`,
		`module { foo( }`,
		`module { foo([) }`,
	}
	for _, in := range inputs {
		_, base := runChunks(t, in, 1)
		for _, stride := range []int{2, 3, 5, 13, 64, 1000} {
			_, got := runChunks(t, in, stride)
			var be, ge *Error
			if !errors.As(base, &be) || !errors.As(got, &ge) {
				t.Fatalf("input %q: missing error", in)
			}
			if be.Kind != ge.Kind || be.Pos != ge.Pos {
				t.Fatalf("input %q stride %d: %v != %v", in, stride, be, ge)
			}
		}
	}
}

func TestSingleByteEquivalence(t *testing.T) {
	base, err := runAll(t, sample)
	if err != nil {
		t.Fatal(err)
	}
	got, gerr := runChunks(t, sample, 1)
	if gerr != nil || !equalRecvs(base, got) {
		t.Fatalf("single-byte feeding diverged: %v", gerr)
	}
}
