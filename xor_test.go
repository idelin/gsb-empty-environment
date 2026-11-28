package tsdb

import (
	"bytes"
	"math"
	"math/rand"
	"testing"
)

func appendSamples(t *testing.T, samples []Sample) *XORChunk {
	t.Helper()
	c := NewXORChunk()
	app, err := c.Appender()
	if err != nil {
		t.Fatalf("Appender: %v", err)
	}
	for _, s := range samples {
		app.Append(s.T, s.V)
	}
	if c.NumSamples() != len(samples) {
		t.Fatalf("NumSamples = %d, want %d", c.NumSamples(), len(samples))
	}
	return c
}

func collectChunk(t *testing.T, c *XORChunk) []Sample {
	t.Helper()
	got, err := Collect(c.Iterator())
	if err != nil {
		t.Fatalf("Collect: %v", err)
	}
	return got
}

func assertSamplesEqual(t *testing.T, want, got []Sample) {
	t.Helper()
	if len(want) != len(got) {
		t.Fatalf("got %d samples, want %d", len(got), len(want))
	}
	for i := range want {
		if want[i].T != got[i].T {
			t.Fatalf("sample %d: t = %d, want %d", i, got[i].T, want[i].T)
		}
		if math.Float64bits(want[i].V) != math.Float64bits(got[i].V) {
			t.Fatalf("sample %d: v bits = %#016x, want %#016x",
				i, math.Float64bits(got[i].V), math.Float64bits(want[i].V))
		}
	}
}

// TestXORChunkExactEncoding verifies the bit-level layout against a
// hand-computed Prometheus Gorilla encoding of three samples.
func TestXORChunkExactEncoding(t *testing.T) {
	c := appendSamples(t, []Sample{
		{T: 0, V: 1.0},
		{T: 1000, V: 1.0},
		{T: 2000, V: 2.0},
	})
	want := []byte{
		0x00, 0x03, // 3 samples
		0x00,                                           // varint t=0
		0x3f, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // float64 1.0
		0xe8, 0x07, // uvarint delta=1000, value bit 0 follows
		0x30, // value bit 0, dod bit 0, value bit 1, new-window bit 1, leading 00001 (first 4 bits)
		0x97, // last leading bit 1, sigbits 001011 (11), first significant bit 1
		0xff, // next 8 significant bits
		0xc0, // last 2 significant bits
	}
	if !bytes.Equal(c.Bytes(), want) {
		t.Fatalf("encoded bytes:\n got %x\nwant %x", c.Bytes(), want)
	}
	assertSamplesEqual(t, []Sample{
		{T: 0, V: 1.0},
		{T: 1000, V: 1.0},
		{T: 2000, V: 2.0},
	}, collectChunk(t, c))
}

func TestXORChunkRoundTrip(t *testing.T) {
	stale := math.Float64frombits(StaleNaN)
	cases := map[string][]Sample{
		"empty":  {},
		"single": {{T: -123456789, V: 3.14}},
		"constant delta": {
			{T: 0, V: 1}, {T: 100, V: 2}, {T: 200, V: 2}, {T: 300, V: 3},
		},
		// dod tier boundaries: 14-bit [-8191, 8192], 17-bit
		// [-65535, 65536], 20-bit [-524287, 524288], else 64-bit.
		"dod tiers": func() []Sample {
			deltas := []int64{
				100000, 100000, // dod 0
				108192,         // dod +8192 (14-bit max)
				100001,         // dod -8191 (14-bit min)
				108194,         // dod +8193 (17-bit)
				42659,          // dod -65535 (17-bit min)
				108195,         // dod +65536 (17-bit max)
				632483,         // dod +524288 (20-bit max)
				108196,         // dod -524287 (20-bit min)
				632485,         // dod +524289 (64-bit)
				632485 + 1<<40, // huge dod (64-bit)
			}
			s := []Sample{{T: 1_000_000, V: 0}}
			for i, d := range deltas {
				s = append(s, Sample{
					T: s[len(s)-1].T + d,
					V: float64(i) * 1.5,
				})
			}
			return s
		}(),
		"special values": {
			{T: 0, V: 0},
			{T: 10, V: math.Copysign(0, -1)},
			{T: 20, V: 1},
			{T: 30, V: -1},
			{T: 40, V: math.Inf(1)},
			{T: 50, V: math.Inf(-1)},
			{T: 60, V: math.NaN()},
			{T: 70, V: stale},
			{T: 80, V: stale},
			{T: 90, V: 5e-324}, // smallest denormal
			{T: 100, V: 1e300},
			{T: 110, V: -1e-300},
			{T: 120, V: stale},
			{T: 130, V: 42.5},
		},
	}
	for name, samples := range cases {
		t.Run(name, func(t *testing.T) {
			c := appendSamples(t, samples)
			assertSamplesEqual(t, samples, collectChunk(t, c))
			// Round-trip through raw bytes as well.
			raw := make([]byte, len(c.Bytes()))
			copy(raw, c.Bytes())
			c2, err := XORChunkFromBytes(raw)
			if err != nil {
				t.Fatalf("XORChunkFromBytes: %v", err)
			}
			assertSamplesEqual(t, samples, collectChunk(t, c2))
		})
	}
}

func TestXORChunkRandomRoundTrip(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	var samples []Sample
	ts := int64(-5000)
	for i := 0; i < 2000; i++ {
		ts += 1 + rng.Int63n(1<<21)
		samples = append(samples, Sample{
			T: ts,
			V: math.Float64frombits(rng.Uint64()),
		})
	}
	c := appendSamples(t, samples)
	assertSamplesEqual(t, samples, collectChunk(t, c))
}

func TestStaleNaN(t *testing.T) {
	stale := math.Float64frombits(StaleNaN)
	if !IsStaleNaN(stale) {
		t.Fatal("IsStaleNaN(StaleNaN) = false")
	}
	if IsStaleNaN(math.NaN()) {
		t.Fatal("IsStaleNaN(NaN) = true")
	}
	if IsStaleNaN(math.Float64frombits(0x7ff0000000000001)) {
		t.Fatal("IsStaleNaN(0x7ff0000000000001) = true")
	}
	if IsStaleNaN(0) || IsStaleNaN(math.Inf(1)) {
		t.Fatal("IsStaleNaN true for non-NaN")
	}
	// Bit-exact round trip of the stale marker through the chunk.
	c := appendSamples(t, []Sample{
		{T: 1, V: stale},
		{T: 2, V: 1.5},
		{T: 3, V: stale},
		{T: 4, V: stale},
	})
	got := collectChunk(t, c)
	for _, s := range got {
		if s.T == 1 || s.T == 3 || s.T == 4 {
			if math.Float64bits(s.V) != StaleNaN {
				t.Fatalf("t=%d: bits = %#016x, want %#016x",
					s.T, math.Float64bits(s.V), StaleNaN)
			}
		}
	}
}

func TestXORChunkCorrupt(t *testing.T) {
	c := appendSamples(t, []Sample{
		{T: 0, V: 1}, {T: 100, V: 2}, {T: 200, V: 3}, {T: 250, V: 4},
	})
	raw := c.Bytes()
	truncated, err := XORChunkFromBytes(raw[:len(raw)-2])
	if err != nil {
		t.Fatalf("XORChunkFromBytes: %v", err)
	}
	it := truncated.Iterator()
	for it.Next() {
	}
	if it.Err() == nil {
		t.Fatal("expected error iterating truncated chunk")
	}
	if _, err := XORChunkFromBytes([]byte{0x01}); err == nil {
		t.Fatal("expected error for short chunk")
	}
	if _, err := c.Appender(); err != ErrNonEmptyChunk {
		t.Fatalf("Appender on non-empty chunk: %v", err)
	}
}
