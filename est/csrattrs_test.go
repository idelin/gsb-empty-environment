package est

import (
	"encoding/asn1"
	"testing"
)

func TestCsrAttrsMarshalUnmarshalRoundTrip(t *testing.T) {
	boolFalse, err := asn1.Marshal(false)
	if err != nil {
		t.Fatalf("marshal boolean: %v", err)
	}
	oidValue, err := asn1.Marshal(asn1.ObjectIdentifier{1, 2, 3, 4})
	if err != nil {
		t.Fatalf("marshal oid value: %v", err)
	}

	original := CsrAttrs{
		OIDs: []asn1.ObjectIdentifier{
			{2, 5, 29, 17},               // subjectAltName bare OID
			{1, 2, 840, 113549, 1, 9, 7}, // challengePassword bare OID
		},
		Attributes: []Attribute{
			{
				Type:   asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 14},
				Values: []asn1.RawValue{{FullBytes: boolFalse}, {FullBytes: oidValue}},
			},
			{
				Type:   asn1.ObjectIdentifier{2, 16, 840, 1, 101, 3, 4, 3, 1},
				Values: []asn1.RawValue{},
			},
		},
	}

	der, err := original.MarshalDER()
	if err != nil {
		t.Fatalf("MarshalDER: %v", err)
	}

	var decoded CsrAttrs
	if err := decoded.UnmarshalDER(der); err != nil {
		t.Fatalf("UnmarshalDER: %v", err)
	}

	if len(decoded.OIDs) != len(original.OIDs) {
		t.Fatalf("OID count = %d, want %d", len(decoded.OIDs), len(original.OIDs))
	}
	for i, oid := range original.OIDs {
		if !decoded.OIDs[i].Equal(oid) {
			t.Fatalf("OID[%d] = %v, want %v", i, decoded.OIDs[i], oid)
		}
	}
	if len(decoded.Attributes) != len(original.Attributes) {
		t.Fatalf("attribute count = %d, want %d", len(decoded.Attributes), len(original.Attributes))
	}
	for i, attr := range original.Attributes {
		got := decoded.Attributes[i]
		if !got.Type.Equal(attr.Type) {
			t.Fatalf("attribute %d type = %v, want %v", i, got.Type, attr.Type)
		}
		if len(got.Values) != len(attr.Values) {
			t.Fatalf("attribute %d value count = %d, want %d", i, len(got.Values), len(attr.Values))
		}
		for j, value := range attr.Values {
			if !bytesEqual(got.Values[j].FullBytes, value.FullBytes) {
				t.Fatalf("attribute %d value %d mismatch", i, j)
			}
		}
	}

	// Re-marshaling must reproduce identical DER (canonical round trip).
	derAgain, err := decoded.MarshalDER()
	if err != nil {
		t.Fatalf("second MarshalDER: %v", err)
	}
	if !bytesEqual(der, derAgain) {
		t.Fatal("DER round trip is not stable")
	}
}

func TestCsrAttrsBareOIDDERLayout(t *testing.T) {
	// SEQUENCE { OID 2.5.29.17 } -> 30 05 06 03 55 1D 11
	attrs := CsrAttrs{OIDs: []asn1.ObjectIdentifier{{2, 5, 29, 17}}}
	der, err := attrs.MarshalDER()
	if err != nil {
		t.Fatalf("MarshalDER: %v", err)
	}
	want := []byte{0x30, 0x05, 0x06, 0x03, 0x55, 0x1D, 0x11}
	if !bytesEqual(der, want) {
		t.Fatalf("der = % x, want % x", der, want)
	}

	var decoded CsrAttrs
	if err := decoded.UnmarshalDER(der); err != nil {
		t.Fatalf("UnmarshalDER: %v", err)
	}
	if len(decoded.Attributes) != 0 || len(decoded.OIDs) != 1 {
		t.Fatalf("decoded = %+v, want one bare OID", decoded)
	}
}

func TestCsrAttrsEmptySequence(t *testing.T) {
	var attrs CsrAttrs
	der, err := attrs.MarshalDER()
	if err != nil {
		t.Fatalf("MarshalDER: %v", err)
	}
	if !bytesEqual(der, []byte{0x30, 0x00}) {
		t.Fatalf("empty CsrAttrs der = % x", der)
	}
	var decoded CsrAttrs
	if err := decoded.UnmarshalDER(der); err != nil {
		t.Fatalf("UnmarshalDER: %v", err)
	}
	if len(decoded.OIDs) != 0 || len(decoded.Attributes) != 0 {
		t.Fatalf("decoded = %+v, want empty", decoded)
	}
}

func TestCsrAttrsLookupHelpers(t *testing.T) {
	sanOID := asn1.ObjectIdentifier{2, 5, 29, 17}
	challengeOID := asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 7}
	attrs := CsrAttrs{
		OIDs: []asn1.ObjectIdentifier{sanOID},
		Attributes: []Attribute{{
			Type:   challengeOID,
			Values: []asn1.RawValue{},
		}},
	}
	if !attrs.HasOID(sanOID) || !attrs.HasOID(challengeOID) {
		t.Fatal("HasOID must see both bare OIDs and attribute types")
	}
	if attrs.HasOID(asn1.ObjectIdentifier{9, 9}) {
		t.Fatal("HasOID returned true for absent OID")
	}
	if _, ok := attrs.Attribute(sanOID); ok {
		t.Fatal("bare OID must not resolve as an Attribute")
	}
	if attr, ok := attrs.Attribute(challengeOID); !ok || !attr.Type.Equal(challengeOID) {
		t.Fatal("attribute lookup failed")
	}
}

func TestCsrAttrsUnmarshalRejectsMalformed(t *testing.T) {
	cases := map[string][]byte{
		"trailing data":         {0x30, 0x03, 0x06, 0x01, 0x29, 0x00},
		"not a sequence":        {0x06, 0x03, 0x55, 0x1D, 0x11},
		"unexpected member tag": {0x30, 0x03, 0x02, 0x01, 0x01}, // INTEGER inside
	}
	for name, der := range cases {
		t.Run(name, func(t *testing.T) {
			var attrs CsrAttrs
			if err := attrs.UnmarshalDER(der); err == nil {
				t.Fatalf("UnmarshalDER accepted malformed input %s", name)
			}
		})
	}
}

func TestCsrAttrsMarshalRejectsEmptyOID(t *testing.T) {
	if _, err := (CsrAttrs{OIDs: []asn1.ObjectIdentifier{{}}}).MarshalDER(); err == nil {
		t.Fatal("expected error for empty bare OID")
	}
	if _, err := (CsrAttrs{Attributes: []Attribute{{Type: nil}}}).MarshalDER(); err == nil {
		t.Fatal("expected error for empty attribute OID")
	}
}

func bytesEqual(a, b []byte) bool {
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
