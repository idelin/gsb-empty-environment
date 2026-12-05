package stirshaken_test

import (
	"crypto/x509"
	"encoding/asn1"
	"testing"

	ss "formal.local/w06-72f8f163b9"
)

func TestTNAuthListMarshalParseRoundTrip(t *testing.T) {
	list := &ss.TNAuthList{Entries: []ss.TNEntry{
		{Kind: ss.EntrySPC, SPC: "1234"},
		{Kind: ss.EntryTN, TN: "8613800138000"},
		{Kind: ss.EntryRange, Start: "8613900139000", Count: 100},
	}}
	der, err := ss.MarshalTNAuthList(list)
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	parsed, err := ss.ParseTNAuthList(der)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	if len(parsed.Entries) != 3 {
		t.Fatalf("want 3 entries, got %d: %+v", len(parsed.Entries), parsed.Entries)
	}
	if e := parsed.Entries[0]; e.Kind != ss.EntrySPC || e.SPC != "1234" {
		t.Fatalf("SPC entry wrong: %+v", e)
	}
	if e := parsed.Entries[1]; e.Kind != ss.EntryTN || e.TN != "8613800138000" {
		t.Fatalf("TN entry wrong: %+v", e)
	}
	if e := parsed.Entries[2]; e.Kind != ss.EntryRange || e.Start != "8613900139000" || e.Count != 100 {
		t.Fatalf("Range entry wrong: %+v", e)
	}

	// OID must be the RFC 8226 id-pe-TNAuthList.
	ext, err := ss.TNAuthListExtension(list)
	if err != nil {
		t.Fatalf("extension: %v", err)
	}
	if !ext.Id.Equal(ss.OIDTNAuthList) {
		t.Fatalf("OID = %v, want 1.3.6.1.5.5.7.1.26", ext.Id)
	}
	if ext.Critical {
		t.Fatal("TNAuthList extension must be non-critical per RFC 8226")
	}
}

// handCraftedCountRangeDER builds the exact final-RFC-8226 wire form:
//
//	TNAuthorizationList ::= SEQUENCE OF TNEntry
//	TNEntry range [1] IMPLICIT TelephoneNumberRange {
//	    start IA5String (universal tag 0x16), count INTEGER }
func handCraftedCountRangeDER(t *testing.T, start string, count int64) []byte {
	t.Helper()
	startTLV := mustMarshalRaw(t, asn1.RawValue{Tag: asn1.TagIA5String, Bytes: []byte(start)})
	countTLV, err := asn1.Marshal(count)
	if err != nil {
		t.Fatalf("marshal count: %v", err)
	}
	rangeContent := append(append([]byte{}, startTLV...), countTLV...)
	rangeEntry := mustMarshalRaw(t, asn1.RawValue{
		Class: asn1.ClassContextSpecific, Tag: 1, IsCompound: true, Bytes: rangeContent,
	})
	outer := mustMarshalRaw(t, asn1.RawValue{Tag: asn1.TagSequence, IsCompound: true, Bytes: rangeEntry})
	return outer
}

// handCraftedStartEndDER builds the start/end dialect with context-tagged
// IA5 boundaries inside [1].
func handCraftedStartEndDER(t *testing.T, start, end string) []byte {
	t.Helper()
	startField := mustMarshalRaw(t, asn1.RawValue{
		Class: asn1.ClassContextSpecific, Tag: 0, Bytes: []byte(start),
	})
	endField := mustMarshalRaw(t, asn1.RawValue{
		Class: asn1.ClassContextSpecific, Tag: 1, Bytes: []byte(end),
	})
	rangeContent := append(append([]byte{}, startField...), endField...)
	rangeEntry := mustMarshalRaw(t, asn1.RawValue{
		Class: asn1.ClassContextSpecific, Tag: 1, IsCompound: true, Bytes: rangeContent,
	})
	outer := mustMarshalRaw(t, asn1.RawValue{Tag: asn1.TagSequence, IsCompound: true, Bytes: rangeEntry})
	return outer
}

func handCraftedSPCTNDER(t *testing.T, spc, singleTN string) []byte {
	t.Helper()
	spcEntry := mustMarshalRaw(t, asn1.RawValue{
		Class: asn1.ClassContextSpecific, Tag: 0, Bytes: []byte(spc),
	})
	tnEntry := mustMarshalRaw(t, asn1.RawValue{
		Class: asn1.ClassContextSpecific, Tag: 2, Bytes: []byte(singleTN),
	})
	content := append(append([]byte{}, spcEntry...), tnEntry...)
	return mustMarshalRaw(t, asn1.RawValue{Tag: asn1.TagSequence, IsCompound: true, Bytes: content})
}

func TestParseRFC8226CountRangeFixture(t *testing.T) {
	der := handCraftedCountRangeDER(t, "14155550100", 100)
	list, err := ss.ParseTNAuthList(der)
	if err != nil {
		t.Fatalf("parse count fixture: %v", err)
	}
	if len(list.Entries) != 1 {
		t.Fatalf("want 1 entry, got %d", len(list.Entries))
	}
	e := list.Entries[0]
	if e.Kind != ss.EntryRange || e.Start != "14155550100" || e.Count != 100 {
		t.Fatalf("parsed range wrong: %+v", e)
	}

	covered := []string{"14155550100", "14155550149", "14155550199"}
	for _, tn := range covered {
		if !list.CoversNumber(tn) {
			t.Fatalf("count range should cover %s", tn)
		}
	}
	notCovered := []string{"14155550099", "14155550200", "1415555010", "141555501000"}
	for _, tn := range notCovered {
		if list.CoversNumber(tn) {
			t.Fatalf("count range must NOT cover %s", tn)
		}
	}
}

func TestParseStartEndRangeFixture(t *testing.T) {
	der := handCraftedStartEndDER(t, "8613800138000", "8613800138099")
	list, err := ss.ParseTNAuthList(der)
	if err != nil {
		t.Fatalf("parse start/end fixture: %v", err)
	}
	e := list.Entries[0]
	if e.Start != "8613800138000" || e.End != "8613800138099" {
		t.Fatalf("start/end wrong: %+v", e)
	}
	for _, tn := range []string{"8613800138000", "8613800138050", "8613800138099"} {
		if !list.CoversNumber(tn) {
			t.Fatalf("start/end range should cover %s", tn)
		}
	}
	for _, tn := range []string{"8613800137999", "8613800138100"} {
		if list.CoversNumber(tn) {
			t.Fatalf("start/end range must not cover %s", tn)
		}
	}
}

func TestSPCAndSingleTNCoverage(t *testing.T) {
	der := handCraftedSPCTNDER(t, "1415", "8613800138000")
	list, err := ss.ParseTNAuthList(der)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	// SPC prefix block.
	if !list.CoversNumber("14155550100") {
		t.Fatal("SPC 1415 should cover prefix 14155550100")
	}
	if list.CoversNumber("14255550100") {
		t.Fatal("SPC 1415 must not cover 1425...")
	}
	// Exact single TN entry.
	if !list.CoversNumber("+86 138 0013 8000") { // normalization tolerated
		t.Fatal("single TN entry should cover normalized orig")
	}
	if list.CoversNumber("8613800138001") {
		t.Fatal("single TN entry must not cover a different number")
	}
}

func TestParseTNAuthListRejectsGarbage(t *testing.T) {
	if _, err := ss.ParseTNAuthList(nil); err == nil {
		t.Fatal("nil extension should error")
	}
	if _, err := ss.ParseTNAuthList([]byte{0x02, 0x01, 0x01}); err == nil {
		t.Fatal("non-SEQUENCE should error")
	}
	if _, err := ss.ParseTNAuthList([]byte{0x30, 0x00}); err == nil {
		t.Fatal("empty SEQUENCE should error")
	}
	// Unknown CHOICE tag.
	bad := mustMarshalRaw(t, asn1.RawValue{Tag: asn1.TagSequence, IsCompound: true,
		Bytes: mustMarshalRaw(t, asn1.RawValue{Class: asn1.ClassContextSpecific, Tag: 9, Bytes: []byte("x")})})
	if _, err := ss.ParseTNAuthList(bad); err == nil {
		t.Fatal("unknown TNEntry tag should error")
	}
}

func TestTNAuthListFromCertificate(t *testing.T) {
	now := fixedNow()
	list := defaultTNList()
	pki := newTestPKI(t, now, list, []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	got, err := ss.TNAuthListFromCertificate(pki.leafCert)
	if err != nil {
		t.Fatalf("TNAuthListFromCertificate: %v", err)
	}
	if !got.CoversNumber(testOrigTN) {
		t.Fatal("cert TNAuthList should cover orig")
	}

	// A leaf without the extension must be reported as missing.
	pkiNoExt := newTestPKI(t, now, nil, []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}, testX5U)
	if _, err := ss.TNAuthListFromCertificate(pkiNoExt.leafCert); err == nil {
		t.Fatal("expected ErrTNAuthListMissing for cert without extension")
	}
}
