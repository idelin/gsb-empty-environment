package aceoscore

import (
	"bytes"
	"math"
	"reflect"
	"testing"
)

func TestCBORRoundTripPrimitives(t *testing.T) {
	cases := []any{
		uint64(0), uint64(1), uint64(23), uint64(24), uint64(255),
		uint64(256), uint64(65535), uint64(65536), uint64(1 << 32), uint64(math.MaxUint64),
		int64(-1), int64(-24), int64(-25), int64(-256), int64(-100000),
		int64(math.MinInt64),
		[]byte{}, []byte{0x00, 0x01, 0x02}, bytes.Repeat([]byte{0xaa}, 1000),
		"", "hello", "temperature_h", "日本語-scope",
		true, false, nil,
		float64(1.5), float64(42.0),
	}
	for i, in := range cases {
		data, err := MarshalCBOR(in)
		if err != nil {
			t.Fatalf("case %d (%T): marshal: %v", i, in, err)
		}
		out, err := DecodeCBOR(data)
		if err != nil {
			t.Fatalf("case %d (%T): decode %x: %v", i, in, data, err)
		}
		if !reflect.DeepEqual(normalize(in), out) {
			t.Fatalf("case %d (%T): round trip mismatch\n in=%#v\nout=%#v", i, in, in, out)
		}
	}
}

// normalize makes expected values match the decoder's concrete types.
func normalize(v any) any {
	switch x := v.(type) {
	case int:
		return int64(x)
	case uint:
		return uint64(x)
	case float32:
		return float64(x)
	default:
		return v
	}
}

func TestCBORArrayAndMapRoundTrip(t *testing.T) {
	in := []any{
		uint64(1), int64(-2), "aud", []byte{0x01},
		map[any]any{uint64(3): "v", "k": uint64(4)},
	}
	data := mustEncode(t, in)
	out := mustDecode(t, data)
	arr, ok := out.([]any)
	if !ok || len(arr) != 5 {
		t.Fatalf("expected array(5), got %#v", out)
	}
	if arr[0] != uint64(1) || arr[1] != int64(-2) || arr[2] != "aud" {
		t.Fatalf("primitive elements mismatch: %#v", arr)
	}
	m := arr[4].(map[any]any)
	if m[uint64(3)] != "v" || m["k"] != uint64(4) {
		t.Fatalf("nested map mismatch: %#v", m)
	}
}

func TestCBORCanonicalIntegerMapOrder(t *testing.T) {
	// Encoding map[any]any with integer keys must emit keys ascending and be
	// deterministic across runs.
	m := map[any]any{
		uint64(9): "scope", uint64(1): "iss", uint64(8): "cnf", uint64(3): "aud",
	}
	first := mustEncode(t, m)
	second := mustEncode(t, m)
	if !bytes.Equal(first, second) {
		t.Fatal("encoding is not deterministic")
	}
	// Expected head: map(4), key 1 then 3 then 8 then 9.
	expectedPrefix := []byte{0xa4, 0x01, 0x63, 'i', 's', 's'}
	if !bytes.HasPrefix(first, expectedPrefix) {
		t.Fatalf("unexpected canonical encoding: %x", first)
	}
}

func TestCBORTagRoundTrip(t *testing.T) {
	data := mustEncode(t, CBORTag{Tag: 18, Value: []any{[]byte{0xa1}, map[any]any{}, []byte("claims"), []byte("sig")}})
	out := mustDecode(t, data)
	tag, ok := out.(CBORTag)
	if !ok || tag.Tag != 18 {
		t.Fatalf("expected CBORTag(18), got %#v", out)
	}
	arr := tag.Value.([]any)
	if len(arr) != 4 {
		t.Fatalf("COSE_Sign1 array length = %d", len(arr))
	}
}

func TestCBORDecoderRejectsTrailingAndTruncation(t *testing.T) {
	if _, err := DecodeCBOR([]byte{0x01, 0x02}); err == nil {
		t.Fatal("expected trailing bytes error")
	}
	if _, err := DecodeCBOR([]byte{0x18}); err == nil { // uint with info 24 but no arg byte
		t.Fatal("expected truncation error")
	}
	if _, err := DecodeCBOR([]byte{0x9f}); err == nil { // indefinite array not supported
		t.Fatal("expected indefinite-length rejection")
	}
	if _, err := DecodeCBOR([]byte{0xff}); err == nil { // break at top level
		t.Fatal("expected error for break")
	}
}

func TestCBORCompactIntegerEncoding(t *testing.T) {
	// Small positives use the single-byte major encoding.
	if got := mustEncode(t, uint64(10)); !bytes.Equal(got, []byte{0x0a}) {
		t.Fatalf("uint 10 encoding = %x", got)
	}
	// Negative -1 encodes as 0x20 (major 1, info 0).
	if got := mustEncode(t, int64(-1)); !bytes.Equal(got, []byte{0x20}) {
		t.Fatalf("int -1 encoding = %x", got)
	}
	// uint 24 uses one argument byte.
	if got := mustEncode(t, uint64(24)); !bytes.Equal(got, []byte{0x18, 0x18}) {
		t.Fatalf("uint 24 encoding = %x", got)
	}
	// Empty byte string and text.
	if got := mustEncode(t, []byte{}); !bytes.Equal(got, []byte{0x40}) {
		t.Fatalf("empty bstr = %x", got)
	}
	if got := mustEncode(t, ""); !bytes.Equal(got, []byte{0x60}) {
		t.Fatalf("empty tstr = %x", got)
	}
}

func TestCBORFloat16Decode(t *testing.T) {
	// CBOR float16 0x3c00 = 1.0.
	out, err := NewDecoder([]byte{0xf9, 0x3c, 0x00}).Decode()
	if err != nil {
		t.Fatal(err)
	}
	f, ok := out.(float64)
	if !ok || f != 1.0 {
		t.Fatalf("float16 decode = %#v", out)
	}
}
