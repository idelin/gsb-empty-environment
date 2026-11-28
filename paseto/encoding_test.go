package paseto

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"strings"
	"testing"
)

func TestPAEStructure(t *testing.T) {
	// PAE([]) must be exactly le64(0).
	got := PAE(nil)
	want := make([]byte, 8)
	if !bytes.Equal(got, want) {
		t.Fatalf("PAE(empty) = %x, want eight zero bytes", got)
	}

	// PAE(["a","bc"]) = le64(2) || le64(1)||"a" || le64(2)||"bc".
	got = PAE([][]byte{[]byte("a"), []byte("bc")})
	var expected bytes.Buffer
	var buf [8]byte
	binary.LittleEndian.PutUint64(buf[:], 2)
	expected.Write(buf[:])
	binary.LittleEndian.PutUint64(buf[:], 1)
	expected.Write(buf[:])
	expected.WriteString("a")
	binary.LittleEndian.PutUint64(buf[:], 2)
	expected.Write(buf[:])
	expected.WriteString("bc")
	if !bytes.Equal(got, expected.Bytes()) {
		t.Fatalf("PAE structure mismatch\ngot:  %x\nwant: %x", got, expected.Bytes())
	}
}

// TestPAENoBoundaryCollision is the core security property: distinct piece
// segmentations of the same concatenated bytes must never share a PAE output,
// because every piece count and length is encoded explicitly.
func TestPAENoBoundaryCollision(t *testing.T) {
	one := PAE([][]byte{[]byte("abcdef")})
	two := PAE([][]byte{[]byte("abc"), []byte("def")})
	three := PAE([][]byte{[]byte("ab"), []byte("cd"), []byte("ef")})
	if bytes.Equal(one, two) || bytes.Equal(two, three) || bytes.Equal(one, three) {
		t.Fatal("PAE boundary collision across different segmentations")
	}

	// Embedded length-like content cannot be confused with a real boundary.
	tricky := PAE([][]byte{encodeLE64(1), []byte("x")})
	plain := PAE([][]byte{append(encodeLE64(1), 'x')})
	if bytes.Equal(tricky, plain) {
		t.Fatal("PAE cannot distinguish forged length prefix from genuine boundary")
	}

	// Empty pieces are still length-prefixed and remain distinguishable.
	e1 := PAE([][]byte{[]byte(""), []byte("a")})
	e2 := PAE([][]byte{[]byte("a"), []byte("")})
	if bytes.Equal(e1, e2) {
		t.Fatal("PAE collapsed different empty-piece orderings")
	}
}

func encodeLE64(n uint64) []byte {
	b := make([]byte, 8)
	binary.LittleEndian.PutUint64(b, n)
	return b
}

func TestBase64URLRoundTrip(t *testing.T) {
	for n := 0; n <= 200; n++ {
		buf := make([]byte, n)
		for i := range buf {
			buf[i] = byte((i*31 + 7) % 256)
		}
		encoded := base64URLEncode(buf)
		if strings.Contains(encoded, "=") {
			t.Fatalf("n=%d encoder emitted padding", n)
		}
		if n == 0 {
			continue
		}
		decoded, err := base64URLDecode([]byte(encoded))
		if err != nil {
			t.Fatalf("n=%d unexpected decode error: %v", n, err)
		}
		if !bytes.Equal(decoded, buf) {
			t.Fatalf("n=%d round trip mismatch", n)
		}
	}
}

// TestBase64URLRejectsSmuggling enumerates the malformed encodings that the
// strict decoder must refuse, including padding, whitespace and non-canonical
// trailing bits.
func TestBase64URLRejectsSmuggling(t *testing.T) {
	bad := []string{
		"",
		"=",
		"AA==",
		"QUI=",    // padded form of "AB"
		"QU\nJD",  // newline
		"QU JD",   // space
		"QU\tJD",  // tab
		"QUJD\r",  // carriage return
		"QUJD/AA", // standard-alphabet '/' is not base64url
		"QUJD+AA", // standard-alphabet '+' is not base64url
		"A",       // length mod 4 == 1 is impossible
		"###",     // alphabet violation
		"YWJjAA*", // illegal character
	}
	for _, in := range bad {
		if _, err := base64URLDecode([]byte(in)); err == nil {
			t.Fatalf("decoder accepted malformed input %q", in)
		}
	}

	// Non-canonical trailing bits: "AB" canonical is "QUI". The low four bits
	// of the final symbol must be zero, so symbols 0x0f and 0x0e are rejected.
	nonCanonical := []string{"QUJ", "QUK"}
	for _, in := range nonCanonical {
		if _, err := base64URLDecode([]byte(in)); err == nil {
			t.Fatalf("decoder accepted non-canonical trailing bits %q", in)
		}
	}
	// The canonical two-symbol and three-symbol forms must decode.
	if _, err := base64URLDecode([]byte("QUI")); err != nil {
		t.Fatalf("canonical 3-symbol input rejected: %v", err)
	}
	if _, err := base64URLDecode([]byte("QUJD")); err != nil {
		t.Fatalf("canonical 4-symbol input rejected: %v", err)
	}
}

func TestBase64URLKnownEncoding(t *testing.T) {
	if got := base64URLEncode([]byte{0x66, 0x6f, 0x6f, 0x62, 0x61, 0x72}); got != "Zm9vYmFy" {
		t.Fatalf("unexpected encoding %q", got)
	}
	dec, err := base64URLDecode([]byte("Zm9vYmFy"))
	if err != nil || hex.EncodeToString(dec) != "666f6f626172" {
		t.Fatalf("known decode failed: %v %x", err, dec)
	}
}
