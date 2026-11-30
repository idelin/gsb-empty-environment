package dnssec

import (
	"bytes"
	"errors"
	"net"
	"testing"
)

func TestParseCompressedDNSMessage(t *testing.T) {
	// Header: ID 0x1234, standard response, qd=1, an=2.
	packet := []byte{
		0x12, 0x34, 0x81, 0x80, 0x00, 0x01, 0x00, 0x02,
		0x00, 0x00, 0x00, 0x00,
	}
	// Question: www.example.com IN A (question name starts at 12, example at 16).
	packet = append(packet,
		3, 'w', 'w', 'w', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0,
		0x00, 0x01, 0x00, 0x01,
	)
	// CNAME www -> target.example.com, using a pointer for LHS and suffix.
	packet = append(packet,
		0xc0, 0x0c,
		0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3c,
		0x00, 0x09,
		6, 't', 'a', 'r', 'g', 'e', 't', 0xc0, 0x10,
	)
	// A target.example.com = 192.0.2.10.
	packet = append(packet,
		0xc0, 0x10,
		0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3c,
		0x00, 0x04, 192, 0, 2, 10,
	)

	msg, err := ParseMessage(packet)
	if err != nil {
		t.Fatal(err)
	}
	if len(msg.Questions) != 1 || msg.Questions[0].Name != "www.example.com" {
		t.Fatalf("question = %+v", msg.Questions)
	}
	if len(msg.Answers) != 2 {
		t.Fatalf("answers = %d", len(msg.Answers))
	}
	if msg.Answers[0].Target != "target.example.com" {
		t.Fatalf("CNAME target = %q", msg.Answers[0].Target)
	}
	if !msg.Answers[1].A.Equal(net.IPv4(192, 0, 2, 10)) {
		t.Fatalf("A = %v", msg.Answers[1].A)
	}

	repacked, err := PackMessage(msg)
	if err != nil {
		t.Fatal(err)
	}
	again, err := ParseMessage(repacked)
	if err != nil {
		t.Fatal(err)
	}
	if again.Questions[0].Name != "www.example.com" ||
		again.Answers[0].Target != "target.example.com" ||
		!again.Answers[1].A.Equal(net.IPv4(192, 0, 2, 10)) {
		t.Fatalf("packed round trip differs: %+v", again)
	}
}

func TestResourceRecordCoverageAndMessageRoundTrip(t *testing.T) {
	nextHash := bytes.Repeat([]byte{0x42}, 20)
	ownerHash := bytes.Repeat([]byte{0x11}, 20)
	nsec3 := &NSEC3Record{
		Owner:         EncodeBase32Hex(ownerHash) + ".example.",
		OwnerHash:     ownerHash,
		HashAlgorithm: 1,
		Flags:         1,
		OptOut:        true,
		Iterations:    2,
		Salt:          []byte{0xaa, 0xbb},
		NextHash:      nextHash,
		Types:         []uint16{TypeA, TypeAAAA, TypeRRSIG},
	}
	msg := &Message{
		Header: Header{ID: 7, Flags: 0x8180},
		Questions: []Question{{
			Name: "www.example.", Type: TypeAAAA, Class: ClassIN,
		}},
		Answers: []ResourceRecord{
			{Name: "www.example.", Type: TypeA, Class: ClassIN, TTL: 300, A: net.IPv4(192, 0, 2, 9)},
			{Name: "www.example.", Type: TypeAAAA, Class: ClassIN, TTL: 300, AAAA: net.ParseIP("2001:db8::9")},
			{Name: "www.example.", Type: TypeCNAME, Class: ClassIN, TTL: 300, Target: "alias.example."},
			{Name: "example.", Type: TypeNS, Class: ClassIN, TTL: 300, Target: "ns1.example."},
			{Name: "example.", Type: TypeSOA, Class: ClassIN, TTL: 300, SOA: &SOAData{
				MName: "ns1.example.", RName: "hostmaster.example.",
				Serial: 1, Refresh: 2, Retry: 3, Expire: 4, Minimum: 5,
			}},
			{Name: "child.example.", Type: TypeDS, Class: ClassIN, TTL: 300, DS: &DSData{
				KeyTag: 1234, Algorithm: 8, DigestType: 2, Digest: bytes.Repeat([]byte{0x5a}, 32),
			}},
			{Name: "www.example.", Type: TypeRRSIG, Class: ClassIN, TTL: 300, RRSIG: &RRSIGData{
				TypeCovered: TypeA, Algorithm: 8, Labels: 2, OriginalTTL: 300,
				Expiration: 2000000000, Inception: 1900000000, KeyTag: 1234,
				SignerName: "example.", Signature: bytes.Repeat([]byte{0x77}, 64),
			}},
			{Name: nsec3.Owner, Type: TypeNSEC3, Class: ClassIN, TTL: 300, NSEC3: nsec3},
		},
	}

	wire, err := PackMessage(msg)
	if err != nil {
		t.Fatal(err)
	}
	got, err := ParseMessage(wire)
	if err != nil {
		t.Fatal(err)
	}
	if len(got.Answers) != len(msg.Answers) {
		t.Fatalf("answer count = %d", len(got.Answers))
	}
	if !got.Answers[0].A.Equal(net.IPv4(192, 0, 2, 9)) {
		t.Fatalf("A = %v", got.Answers[0].A)
	}
	if !got.Answers[1].AAAA.Equal(net.ParseIP("2001:db8::9")) {
		t.Fatalf("AAAA = %v", got.Answers[1].AAAA)
	}
	if got.Answers[4].SOA == nil || got.Answers[4].SOA.MName != "ns1.example" {
		t.Fatalf("SOA = %+v", got.Answers[4].SOA)
	}
	if got.Answers[5].DS == nil || got.Answers[5].DS.KeyTag != 1234 {
		t.Fatalf("DS = %+v", got.Answers[5].DS)
	}
	if got.Answers[6].RRSIG == nil || got.Answers[6].RRSIG.SignerName != "example" {
		t.Fatalf("RRSIG = %+v", got.Answers[6].RRSIG)
	}
	if got.Answers[7].NSEC3 == nil || !got.Answers[7].NSEC3.OptOut ||
		!got.Answers[7].NSEC3.HasType(TypeA) ||
		!bytes.Equal(got.Answers[7].NSEC3.OwnerHash, ownerHash) {
		t.Fatalf("NSEC3 = %+v", got.Answers[7].NSEC3)
	}
}

func TestMessageRejectsCompressionLoopAndBadRData(t *testing.T) {
	loop := []byte{
		0, 1, 0x81, 0x80, 0, 1, 0, 0, 0, 0, 0, 0,
		0xc0, 0x0c, 0, 1, 0, 1,
	}
	if _, err := ParseMessage(loop); !errors.Is(err, ErrCompressionLoop) {
		t.Fatalf("loop message error = %v, want ErrCompressionLoop", err)
	}

	truncated := []byte{
		0, 1, 0x81, 0x80, 0, 0, 0, 1, 0, 0, 0, 0,
		0, 0, 1, 0, 1, 0, 0, 0, 0, 60, 0, 4, 192, 0,
	}
	if _, err := ParseMessage(truncated); err == nil {
		t.Fatal("truncated RDATA accepted")
	}
}

func TestTypeBitmapValidation(t *testing.T) {
	valid := []byte{0, 1, 0x41, 1, 1, 0x40} // A, 7, and 257
	types, err := ParseTypeBitMaps(valid)
	if err != nil {
		t.Fatal(err)
	}
	if !containsType(types, TypeA) || !containsType(types, 257) {
		t.Fatalf("types = %v", types)
	}
	encoded, err := EncodeTypeBitMaps(types)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(encoded, valid) {
		t.Fatalf("encoded = %x, want %x", encoded, valid)
	}

	invalid := [][]byte{
		{0, 0},                   // zero-length bitmap
		{1, 1, 0x80, 0, 1, 0x40}, // descending windows
		{0, 1, 0x80, 0, 1, 0x40}, // duplicate window
		{0, 2, 0x80, 0x00},       // trailing zero octet
		{0, 1},                   // truncated bitmap
		{0, 33},                  // bitmap too long
	}
	for _, data := range invalid {
		if _, err := ParseTypeBitMaps(data); !errors.Is(err, ErrInvalidTypeBitmap) {
			t.Fatalf("ParseTypeBitMaps(%x) error = %v, want ErrInvalidTypeBitmap", data, err)
		}
	}
}

func containsType(types []uint16, want uint16) bool {
	for _, typ := range types {
		if typ == want {
			return true
		}
	}
	return false
}
