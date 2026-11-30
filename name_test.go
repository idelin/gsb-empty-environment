package dnssec

import (
	"bytes"
	"errors"
	"strings"
	"testing"
)

func TestBase32HexRFC4648Vectors(t *testing.T) {
	vectors := []struct {
		raw  string
		text string
	}{
		{"", ""},
		{"f", "CO"},
		{"fo", "CPNG"},
		{"foo", "CPNMU"},
		{"foob", "CPNMUOG"},
		{"fooba", "CPNMUOJ1"},
		{"foobar", "CPNMUOJ1E8"},
	}
	for _, tc := range vectors {
		if got := EncodeBase32Hex([]byte(tc.raw)); got != tc.text {
			t.Fatalf("EncodeBase32Hex(%q) = %q, want %q", tc.raw, got, tc.text)
		}
		got, err := DecodeBase32Hex(tc.text)
		if err != nil {
			t.Fatalf("DecodeBase32Hex(%q): %v", tc.text, err)
		}
		if string(got) != tc.raw {
			t.Fatalf("DecodeBase32Hex(%q) = %q, want %q", tc.text, got, tc.raw)
		}
	}
	for _, invalid := range []string{"A", "ABC", "A=", "CPNG="} {
		if _, err := DecodeBase32Hex(invalid); !errors.Is(err, ErrInvalidBase32Hex) {
			t.Fatalf("DecodeBase32Hex(%q) error = %v, want ErrInvalidBase32Hex", invalid, err)
		}
	}
}

func TestNameLimitsAndCanonicalSorting(t *testing.T) {
	label63 := strings.Repeat("a", 63)
	label61 := strings.Repeat("b", 61)
	maxName := strings.Join([]string{label63, label63, label63, label61}, ".")
	if _, err := ParseName(maxName); err != nil {
		t.Fatalf("255-octet name rejected: %v", err)
	}
	if _, err := ParseName(label63 + "." + label63 + "." + label63 + "." + strings.Repeat("b", 62)); !errors.Is(err, ErrNameTooLong) {
		t.Fatalf("256-octet name error = %v, want ErrNameTooLong", err)
	}
	if _, err := ParseName(strings.Repeat("a", 64) + ".example"); !errors.Is(err, ErrLabelTooLong) {
		t.Fatalf("64-octet label error = %v, want ErrLabelTooLong", err)
	}
	if _, err := ParseName("a..example"); !errors.Is(err, ErrEmptyLabel) {
		t.Fatalf("empty label error = %v, want ErrEmptyLabel", err)
	}

	names := []string{"B.Example.COM.", "example.com", "a.example.com", "example.net", "com."}
	got, err := CanonicalNames(names)
	if err != nil {
		t.Fatal(err)
	}
	want := []string{"com", "example.com", "a.example.com", "b.example.com", "example.net"}
	if !equalStrings(got, want) {
		t.Fatalf("canonical order = %v, want %v", got, want)
	}
}

func TestDecodeNameCompressionAndLimits(t *testing.T) {
	// www.example.com followed by two names that use suffix compression.
	packet := []byte{
		3, 'w', 'w', 'w',
		7, 'e', 'x', 'a', 'm', 'p', 'l', 'e',
		3, 'c', 'o', 'm',
		0,
	}
	wwwOffset := 0
	exampleOffset := 4

	name, next, err := DecodeName(packet, wwwOffset)
	if err != nil {
		t.Fatal(err)
	}
	if name != "www.example.com" || next != len(packet) {
		t.Fatalf("decoded %q next %d", name, next)
	}

	compressed := append([]byte(nil), packet...)
	compressed = append(compressed, 4, 'm', 'a', 'i', 'l', 0xc0, byte(exampleOffset))
	name, next, err = DecodeName(compressed, len(packet))
	if err != nil {
		t.Fatal(err)
	}
	if name != "mail.example.com" || next != len(compressed) {
		t.Fatalf("compressed decoded %q next %d", name, next)
	}

	if _, _, err := DecodeName([]byte{0xc0, 0x00}, 0); !errors.Is(err, ErrCompressionLoop) {
		t.Fatalf("self pointer error = %v, want ErrCompressionLoop", err)
	}
	if _, _, err := DecodeName([]byte{0xc0, 0x02, 0xc0, 0x00}, 0); !errors.Is(err, ErrCompressionLoop) {
		t.Fatalf("two-pointer cycle error = %v, want ErrCompressionLoop", err)
	}
	if _, _, err := DecodeName([]byte{0xc0, 0x04, 0, 0, 0, 0}, 0); !errors.Is(err, ErrCompressionForward) {
		t.Fatalf("forward pointer error = %v, want ErrCompressionForward", err)
	}
	if _, _, err := DecodeName([]byte{0xc0, 0xff}, 0); !errors.Is(err, ErrPointerOutOfBounds) {
		t.Fatalf("out-of-bounds pointer error = %v, want ErrPointerOutOfBounds", err)
	}

	// A name must not exceed 255 wire octets.  Four 63-octet labels consume
	// 256 octets before the terminating root octet.
	overlong := make([]byte, 0, 210)
	for i := 0; i < 4; i++ {
		overlong = append(overlong, 63)
		overlong = append(overlong, bytes.Repeat([]byte{'a'}, 63)...)
	}
	overlong = append(overlong, 0)
	if _, _, err := DecodeName(overlong, 0); !errors.Is(err, ErrNameTooLong) {
		t.Fatalf("expanded overlong name error = %v, want ErrNameTooLong", err)
	}
}

func equalStrings(a, b []string) bool {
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
