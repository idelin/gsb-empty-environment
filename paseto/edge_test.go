package paseto

import (
	"errors"
	"strings"
	"testing"
	"time"
)

func TestInspectHeaderAndDowngrade(t *testing.T) {
	v, p, err := InspectHeader("v4.public.abc")
	if err != nil || v != "v4" || p != "public" {
		t.Fatalf("InspectHeader failed: %v %s %s", err, v, p)
	}
	if _, _, err := InspectHeader("garbage"); !errors.Is(err, ErrMalformedToken) {
		t.Fatalf("expected malformed, got %v", err)
	}

	// Version and purpose downgrades are rejected by the structural parser.
	downgrades := []string{
		"v3.public." + base64URLEncode(make([]byte, 64)),
		"v4.foo.abc",
		"v2.local." + base64URLEncode(make([]byte, 96)),
		"v4.public",       // too few segments
		"v4.public.a.b.c", // too many segments
	}
	for _, tok := range downgrades {
		if _, err := parseToken(tok); err == nil {
			t.Fatalf("downgrade/malformed token accepted: %q", tok)
		}
	}
}

func TestOversizedFooterRejected(t *testing.T) {
	key := testLocalKey(t)
	big := []byte(`{"x":"` + strings.Repeat("A", MaxFooterLength) + `"}`)
	if _, err := Encrypt(key, []byte("x"), &Options{Footer: big}); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("expected ErrInvalidFooter for oversized footer, got %v", err)
	}
}

func TestNilClaimsAndBadJSON(t *testing.T) {
	if _, err := SignClaims(nil, nil, nil); err == nil {
		t.Fatal("nil claims must be rejected")
	}
	var c Claims
	if err := decodeJSONClaims([]byte("not-json"), &c); err == nil {
		t.Fatal("invalid JSON payload must be rejected")
	}
	if err := decodeJSONClaims([]byte(`{"exp":"string-instead-of-number"}`), &c); err == nil {
		t.Fatal("string exp must be rejected")
	}
	// Trailing tokens after a valid object are refused.
	if err := decodeJSONClaims([]byte(`{"a":1}{"b":2}`), &c); err == nil {
		t.Fatal("trailing JSON token must be rejected")
	}
}

func TestNumericDateMarshalRoundTrip(t *testing.T) {
	withFraction := time.Unix(1_700_000_000, 500_000_000).UTC()
	n := NumericDate{Time: withFraction}
	data, err := n.MarshalJSON()
	if err != nil {
		t.Fatal(err)
	}
	var back NumericDate
	if err := back.UnmarshalJSON(data); err != nil {
		t.Fatal(err)
	}
	if !back.Time.Equal(withFraction) {
		t.Fatalf("fractional date round trip lost precision: %v vs %v", back.Time, withFraction)
	}

	whole := NumericDate{Time: time.Unix(1_700_000_000, 0).UTC()}
	d2, _ := whole.MarshalJSON()
	if string(d2) != "1700000000" {
		t.Fatalf("whole-second encoding = %s", d2)
	}
}

func TestAudienceMarshalShapes(t *testing.T) {
	single := Audience{}
	if err := single.UnmarshalJSON([]byte(`"one"`)); err != nil {
		t.Fatal(err)
	}
	out, _ := single.MarshalJSON()
	if string(out) != `"one"` {
		t.Fatalf("single audience marshal = %s", out)
	}
	multi := Audience{}
	if err := multi.UnmarshalJSON([]byte(`["a","b"]`)); err != nil {
		t.Fatal(err)
	}
	out2, _ := multi.MarshalJSON()
	if string(out2) != `["a","b"]` {
		t.Fatalf("multi audience marshal = %s", out2)
	}
	if err := (&Audience{}).UnmarshalJSON([]byte(`[]`)); err == nil {
		t.Fatal("empty audience array must be rejected")
	}
	if err := (&Audience{}).UnmarshalJSON([]byte(`123`)); err == nil {
		t.Fatal("numeric audience must be rejected")
	}
}

func TestLocalDeterministicNonceOption(t *testing.T) {
	key := testLocalKey(t)
	nonce := make([]byte, 32)
	for i := range nonce {
		nonce[i] = byte(0xA0 + i)
	}
	opts := (&Options{}).WithNonce(nonce)
	t1, err := Encrypt(key, []byte("fixed"), &opts)
	if err != nil {
		t.Fatal(err)
	}
	t2, _ := Encrypt(key, []byte("fixed"), &opts)
	if t1 != t2 {
		t.Fatal("fixed nonce must produce a deterministic token")
	}
	// A wrong-length injected nonce is rejected.
	bad := (&Options{}).WithNonce(make([]byte, 31))
	if _, err := Encrypt(key, []byte("fixed"), &bad); err == nil {
		t.Fatal("31-byte nonce must be rejected")
	}
}
