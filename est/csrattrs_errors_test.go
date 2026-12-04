package est

import "testing"

func TestCsrAttrsUnmarshalMalformedAttribute(t *testing.T) {
	// Outer SEQUENCE containing a truncated inner Attribute SEQUENCE.
	der := []byte{0x30, 0x04, 0x30, 0x02, 0x06, 0x00}
	var attrs CsrAttrs
	if err := attrs.UnmarshalDER(der); err == nil {
		t.Fatal("expected error for malformed attribute")
	}
}

func TestCsrAttrsUnmarshalEmptyOIDMember(t *testing.T) {
	// SEQUENCE { OID '' } — a zero-length OID encoding.
	der := []byte{0x30, 0x02, 0x06, 0x00}
	var attrs CsrAttrs
	if err := attrs.UnmarshalDER(der); err == nil {
		t.Fatal("expected error for empty OID member")
	}
}

func TestParseRawAttributesRejectsGarbage(t *testing.T) {
	if _, err := parseRawAttributes([]byte{0x02, 0x01, 0x00}); err == nil {
		t.Fatal("expected error for non-CSR TBS input")
	}
}
