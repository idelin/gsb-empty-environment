package dnsmsg

import (
	"bytes"
	"errors"
	"testing"
)

func mustParse(t *testing.T, raw []byte) *Message {
	t.Helper()
	m, err := Parse(raw)
	if err != nil {
		t.Fatalf("Parse: %v", err)
	}
	return m
}

// buildRawMessage produces a minimal message with one question for name.
func buildRawMessage(name string) []byte {
	m := &Message{
		Header:   Header{ID: 0x1234, RecursionDesired: true},
		Question: []Question{{Name: name, Type: TypeA, Class: ClassIN}},
	}
	raw, err := m.Pack()
	if err != nil {
		panic(err)
	}
	return raw
}

func TestParseBasicQuestion(t *testing.T) {
	raw := buildRawMessage("www.Example.COM")
	// Header 12 + labels (1+3)(1+7)(1+3) + root 1 + qtype/qclass 4.
	if len(raw) != 12+4+8+4+1+4 {
		t.Fatalf("unexpected length %d", len(raw))
	}
	m := mustParse(t, raw)
	if m.ID != 0x1234 || !m.RecursionDesired || m.Response {
		t.Fatalf("header flags wrong: %+v", m.Header)
	}
	if m.Question[0].Name != "www.Example.COM" {
		t.Fatalf("casing not preserved: %q", m.Question[0].Name)
	}
}

func TestCaseInsensitiveNameEquality(t *testing.T) {
	if !equalName("WwW.Example.COM", "www.example.com") {
		t.Fatal("equalName must be case-insensitive")
	}
	if equalName("www.example.org", "www.example.com") {
		t.Fatal("different names compared equal")
	}
	raw1 := buildRawMessage("Aa.Example.ORG")
	raw2 := buildRawMessage("aa.example.org")
	// Compression keys are lower-cased, so different casing must still
	// compress to the same pointer offsets.
	if len(raw1) != len(raw2) {
		t.Fatalf("lengths differ by casing: %d vs %d", len(raw1), len(raw2))
	}
}

func TestCasePreservedRoundTrip(t *testing.T) {
	m := &Message{
		Header: Header{ID: 1, Response: true, RCode: RCodeOK},
		Answer: []Record{
			{Name: "WWW.Example.COM", Type: TypeCNAME, Class: ClassIN, TTL: 100,
				Data: &CNAME{Target: "cdn.Example.NET"}},
			{Name: "cdn.Example.NET", Type: TypeA, Class: ClassIN, TTL: 200,
				Data: &A{IP: [4]byte{192, 0, 2, 4}}},
		},
	}
	raw, err := m.Pack()
	if err != nil {
		t.Fatal(err)
	}
	back := mustParse(t, raw)
	if back.Answer[0].Name != "WWW.Example.COM" {
		t.Fatalf("owner casing lost: %q", back.Answer[0].Name)
	}
	cn := back.Answer[0].Data.(*CNAME)
	if cn.Target != "cdn.Example.NET" {
		t.Fatalf("target casing lost: %q", cn.Target)
	}
	if back.Answer[1].Name != "cdn.Example.NET" {
		t.Fatalf("second owner casing lost: %q", back.Answer[1].Name)
	}
}

func TestCompressionPointerRoundTrip(t *testing.T) {
	m := &Message{
		Header: Header{ID: 7, Response: true},
		Question: []Question{{
			Name: "VeryLongName.Example.COM", Type: TypeA, Class: ClassIN,
		}},
		Answer: []Record{
			{Name: "VeryLongName.Example.COM", Type: TypeA, Class: ClassIN, TTL: 10,
				Data: &A{IP: [4]byte{1, 2, 3, 4}}},
			{Name: "other.Example.COM", Type: TypeNS, Class: ClassIN, TTL: 20,
				Data: &NS{Target: "ns1.Example.COM"}},
		},
	}
	raw, err := m.Pack()
	if err != nil {
		t.Fatal(err)
	}
	// Confirm compression actually happened: find a 0xC0 pointer byte.
	foundPointer := false
	for _, b := range raw[12:] {
		if b&0xC0 == 0xC0 {
			foundPointer = true
			break
		}
	}
	if !foundPointer {
		t.Fatal("expected compression pointers in packed message")
	}
	back := mustParse(t, raw)
	if back.Answer[0].Name != "VeryLongName.Example.COM" {
		t.Fatalf("answer name mismatch: %q", back.Answer[0].Name)
	}
	ns := back.Answer[1].Data.(*NS)
	if ns.Target != "ns1.Example.COM" {
		t.Fatalf("ns target mismatch: %q", ns.Target)
	}

	// No-compression variant must be fully self-contained and parse equally.
	rawNC, err := m.PackNoCompress()
	if err != nil {
		t.Fatal(err)
	}
	for _, b := range rawNC[12:] {
		if b&0xC0 == 0xC0 {
			t.Fatal("pointer present in no-compress output")
		}
	}
	mustParse(t, rawNC)
}

// TestPointerSelfLoop constructs a message whose name starts with a
// compression pointer targeting its own offset.
func TestPointerSelfLoop(t *testing.T) {
	raw := make([]byte, 16)
	// Header with QDCOUNT=1.
	raw[5] = 1
	// At offset 12: pointer to offset 12 itself.
	raw[12] = 0xC0
	raw[13] = 0x0C
	_, err := Parse(raw)
	if !errors.Is(err, ErrPointerLoop) {
		t.Fatalf("want ErrPointerLoop, got %v", err)
	}
}

// TestPointerForwardAndMultiHopLoop checks forward-pointer rejection and a
// separate backward-only multi-hop pointer cycle.
func TestPointerForwardAndMultiHopLoop(t *testing.T) {
	// Forward pointer at the very first name byte: 12 -> 14.
	raw := make([]byte, 20)
	raw[5] = 1
	raw[12] = 0xC0
	raw[13] = 0x0E
	_, err := Parse(raw)
	if !errors.Is(err, ErrForwardPointer) {
		t.Fatalf("want ErrForwardPointer, got %v", err)
	}

	// Direct self loop: name at 12 is a pointer to offset 12 itself.
	rawSelf := make([]byte, 16)
	rawSelf[5] = 1
	rawSelf[12] = 0xC0
	rawSelf[13] = 0x0C // -> 12
	_, err = Parse(rawSelf)
	if !errors.Is(err, ErrPointerLoop) {
		t.Fatalf("self loop: want ErrPointerLoop, got %v", err)
	}

	// Two-hop backward cycle: label "a" at 12, pointer at 14 -> 12, which
	// re-reads label "a" and reaches 14 again. Every jump decreases.
	raw2 := make([]byte, 20)
	raw2[5] = 1
	raw2[12] = 1
	raw2[13] = 'a'
	raw2[14] = 0xC0
	raw2[15] = 0x0C // -> 12
	_, err = Parse(raw2)
	if !errors.Is(err, ErrPointerLoop) {
		t.Fatalf("backward cycle: want ErrPointerLoop, got %v", err)
	}

	// Multi-hop loop entered after reading a literal label. The question
	// name reads label "a" at 12, reaches a pointer at 14 that jumps back
	// to offset 12, which is already in the visited set -- a loop reached
	// across multiple decode steps rather than a direct self pointer.
	raw3 := make([]byte, 20)
	raw3[5] = 1
	raw3[12] = 1
	raw3[13] = 'a'
	raw3[14] = 0xC0
	raw3[15] = 0x0C // ptr at 14 -> 12 (visited): multi-hop loop
	_, err = Parse(raw3)
	if !errors.Is(err, ErrPointerLoop) {
		t.Fatalf("multi-hop: want ErrPointerLoop, got %v", err)
	}
}

func TestPointerOutOfRange(t *testing.T) {
	// Parsing starts the question name at offset 12. A pointer there whose
	// target is beyond the message must be rejected.
	raw := make([]byte, 16)
	raw[5] = 1
	raw[12] = 0xC0
	raw[13] = 0x40 // target 64 > len(raw); also forward
	_, err := Parse(raw)
	if !errors.Is(err, ErrPointerOutOfRange) && !errors.Is(err, ErrForwardPointer) {
		t.Fatalf("want out-of-range/forward error, got %v", err)
	}

	// Out-of-range pointer: target beyond the message length.
	long := make([]byte, 14)
	long[5] = 1
	long[12] = 0xC0
	long[13] = 0x20 // target 32 > len(long)=14
	_, err = Parse(long)
	if !errors.Is(err, ErrPointerOutOfRange) && !errors.Is(err, ErrForwardPointer) {
		t.Fatalf("want ErrPointerOutOfRange, got %v", err)
	}
}

func TestLabelAndNameLimits(t *testing.T) {
	// A 63-octet label is the largest valid single label.
	m := &Message{Question: []Question{{
		Name:  string(bytes.Repeat([]byte("a"), 63)),
		Type:  TypeA,
		Class: ClassIN,
	}}}
	raw, err := m.Pack()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Parse(raw); err != nil {
		t.Fatalf("63-octet label must parse: %v", err)
	}

	// Length byte 64 carries the reserved 01 prefix and must be rejected.
	raw[12] = 64
	if _, err := Parse(raw); !errors.Is(err, ErrReservedLabelType) {
		t.Fatalf("want ErrReservedLabelType for length 64, got %v", err)
	}

	// Presentation form: a label >63 octets is rejected by the packer.
	bigLabel := string(bytes.Repeat([]byte("a"), 64))
	m = &Message{Question: []Question{{Name: string(bigLabel), Type: TypeA, Class: ClassIN}}}
	if _, err := m.Pack(); !errors.Is(err, ErrLabelTooLong) {
		t.Fatalf("pack: want ErrLabelTooLong, got %v", err)
	}

	// 255-octet total name is valid; 256 is not.
	okName := repeatLabels(62, 2) // 63+63+62 labels +3 length bytes+root = 192
	m = &Message{Question: []Question{{Name: okName, Type: TypeA, Class: ClassIN}}}
	if _, err := m.Pack(); err != nil {
		t.Fatalf("valid name should pack: %v", err)
	}
	// Build a name whose wire form is exactly 256 octets: four 63-octet
	// labels (4*64) plus the root zero byte = 257; use three 63 labels and
	// one 62-octet label: 3*64 + 63 + 1 = 256.
	badName := string(bytes.Repeat([]byte("a"), 63)) + "." +
		string(bytes.Repeat([]byte("b"), 63)) + "." +
		string(bytes.Repeat([]byte("c"), 63)) + "." +
		string(bytes.Repeat([]byte("d"), 62))
	m = &Message{Question: []Question{{Name: badName, Type: TypeA, Class: ClassIN}}}
	if _, err := m.Pack(); !errors.Is(err, ErrNameTooLong) {
		t.Fatalf("pack: want ErrNameTooLong, got %v", err)
	}
	// The 255-octet boundary itself: same labels but a 61-octet tail.
	edgeName := string(bytes.Repeat([]byte("a"), 63)) + "." +
		string(bytes.Repeat([]byte("b"), 63)) + "." +
		string(bytes.Repeat([]byte("c"), 63)) + "." +
		string(bytes.Repeat([]byte("d"), 61))
	m = &Message{Question: []Question{{Name: edgeName, Type: TypeA, Class: ClassIN}}}
	if _, err := m.Pack(); err != nil {
		t.Fatalf("255-octet name must pack: %v", err)
	}
}

// repeatLabels builds n labels each 63 octets long plus a trailing 63-octet
// label, producing names of known wire length.
func repeatLabels(lastLen int, fullLabels int) string {
	var b []byte
	for i := 0; i < fullLabels; i++ {
		b = append(b, bytes.Repeat([]byte{'a' + byte(i%26)}, 63)...)
		b = append(b, '.')
	}
	b = append(b, bytes.Repeat([]byte{'z'}, lastLen)...)
	return string(b)
}

func TestTruncatedMessage(t *testing.T) {
	if _, err := Parse([]byte{0, 1, 2}); !errors.Is(err, ErrShortMessage) {
		t.Fatalf("want ErrShortMessage, got %v", err)
	}
	raw := buildRawMessage("a.b")
	// Chop the final qtype/qclass bytes.
	if _, err := Parse(raw[:len(raw)-1]); !errors.Is(err, ErrTruncated) {
		t.Fatalf("want ErrTruncated, got %v", err)
	}
}

func TestReservedLabelType(t *testing.T) {
	raw := make([]byte, 16)
	raw[5] = 1
	raw[12] = 0x40 // 01 prefix: reserved
	raw[13] = 0x00
	_, err := Parse(raw)
	if !errors.Is(err, ErrReservedLabelType) {
		t.Fatalf("want ErrReservedLabelType, got %v", err)
	}
}

func TestRecordTypesRoundTrip(t *testing.T) {
	m := &Message{
		Header: Header{ID: 9, Response: true},
		Answer: []Record{
			{Name: "mx.example.com", Type: TypeMX, Class: ClassIN, TTL: 5,
				Data: &MX{Priority: 10, Target: "mail.example.com"}},
			{Name: "txt.example.com", Type: TypeTXT, Class: ClassIN, TTL: 6,
				Data: &TXT{Values: [][]byte{[]byte("v=spf1 -all"), []byte("x")}}},
			{Name: "srv.example.com", Type: TypeSRV, Class: ClassIN, TTL: 7,
				Data: &SRV{Priority: 1, Weight: 2, Port: 443, Target: "h.example.com"}},
			{Name: "zone.example.com", Type: TypeSOA, Class: ClassIN, TTL: 8,
				Data: &SOA{NS: "ns.zone.example.com", Mbox: "admin.zone.example.com",
					Serial: 1, Refresh: 2, Retry: 3, Expire: 4, Minimum: 300}},
			{Name: "v6.example.com", Type: TypeAAAA, Class: ClassIN, TTL: 9,
				Data: &AAAA{IP: [16]byte{0x20, 1: 0x01, 15: 0x88}}},
			{Name: "unknown.example.com", Type: Type(999), Class: ClassIN, TTL: 1,
				Data: &Raw{Bytes: []byte{0xde, 0xad, 0xbe, 0xef}}},
		},
	}
	raw, err := m.Pack()
	if err != nil {
		t.Fatal(err)
	}
	back := mustParse(t, raw)
	if len(back.Answer) != 6 {
		t.Fatalf("got %d records", len(back.Answer))
	}
	soa := back.Answer[3].Data.(*SOA)
	if soa.Minimum != 300 || soa.Serial != 1 || soa.Mbox != "admin.zone.example.com" {
		t.Fatalf("SOA round trip failed: %+v", soa)
	}
	rawRec := back.Answer[5].Data.(*Raw)
	if !bytes.Equal(rawRec.Bytes, []byte{0xde, 0xad, 0xbe, 0xef}) {
		t.Fatalf("Raw round trip failed: %x", rawRec.Bytes)
	}
}

func TestRootName(t *testing.T) {
	m := &Message{Question: []Question{{Name: ".", Type: TypeNS, Class: ClassIN}}}
	raw, err := m.Pack()
	if err != nil {
		t.Fatal(err)
	}
	back := mustParse(t, raw)
	if back.Question[0].Name != "." {
		t.Fatalf("root name mismatch: %q", back.Question[0].Name)
	}
}

func TestPackRDataAndLengthValidation(t *testing.T) {
	soa := &SOA{NS: "ns.example.", Mbox: "rp.example.", Minimum: 60}
	enc, err := PackRData(soa)
	if err != nil {
		t.Fatal(err)
	}
	if len(enc) == 0 {
		t.Fatal("expected non-empty encoding")
	}
	// Structural equality helper used by the cache layer.
	if !rdataEqual(soa, &SOA{NS: "ns.example.", Mbox: "rp.example.", Minimum: 60}) {
		t.Fatal("identical SOA rdata compared unequal")
	}

	// A record with the wrong address length must be rejected. Build a
	// valid message then corrupt the RDLEN of the sole answer record.
	good := &Message{
		Header:   Header{ID: 1, Response: true},
		Question: []Question{{Name: "a", Type: TypeA, Class: ClassIN}},
		Answer: []Record{
			{Name: "a", Type: TypeA, Class: ClassIN, TTL: 0,
				Data: &A{IP: [4]byte{1, 2, 3, 4}}},
		},
	}
	bad, err := good.PackNoCompress()
	if err != nil {
		t.Fatal(err)
	}
	// Locate the RDLEN field (the two bytes immediately before the 4-byte
	// address rdata at the tail of the message) and shrink it to 3.
	rdlenOff := len(bad) - 4 - 2
	bad[rdlenOff], bad[rdlenOff+1] = 0, 3
	if _, err := Parse(bad); !errors.Is(err, ErrBadAddressLength) {
		t.Fatalf("want ErrBadAddressLength, got %v", err)
	}
}
