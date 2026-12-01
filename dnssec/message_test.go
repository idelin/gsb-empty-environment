package dnssec

import (
	"bytes"
	"errors"
	"testing"
)

func TestParsePlainMessage(t *testing.T) {
	queryName := mustEncodeTest(t, "www.example.com.")
	raw := buildTestMessage(
		0x1234, 0x8180,
		[]testQuestionWire{{Name: queryName, Type: TypeA, Class: ClassIN}},
		[]testRRWire{{Name: queryName, Type: TypeA, Class: ClassIN, TTL: 60, RData: []byte{192, 0, 2, 1}}},
		nil, nil,
	)

	message, err := ParseMessage(raw)
	if err != nil {
		t.Fatalf("ParseMessage: %v", err)
	}
	if message.Header.ID != 0x1234 || !message.Header.QR || message.Header.RCode != 0 {
		t.Fatalf("unexpected header: %+v", message.Header)
	}
	if len(message.Questions) != 1 {
		t.Fatalf("Questions length = %d", len(message.Questions))
	}
	if message.Questions[0].Name != "www.example.com." ||
		message.Questions[0].Type != TypeA || message.Questions[0].Class != ClassIN {
		t.Fatalf("unexpected question: %+v", message.Questions[0])
	}
	if !bytes.Equal(message.Questions[0].NameWire, queryName) {
		t.Fatalf("question wire = %x, want %x", message.Questions[0].NameWire, queryName)
	}
	if len(message.Answer) != 1 {
		t.Fatalf("Answer length = %d", len(message.Answer))
	}
	rr := message.Answer[0]
	if rr.Name != "www.example.com." || rr.Type != TypeA || rr.TTL != 60 ||
		!bytes.Equal(rr.RData, []byte{192, 0, 2, 1}) {
		t.Fatalf("unexpected RR: %+v", rr)
	}
	if rr.RDataOffset+len(rr.RData) != len(raw) {
		t.Fatalf("RR end %d does not match message length %d", rr.RDataOffset+len(rr.RData), len(raw))
	}
	if !bytes.Equal(raw[rr.RDataOffset:], rr.RData) {
		t.Fatal("RData does not alias expected raw bytes")
	}
}

func TestParseAllSectionsIncludingAdditionalOPT(t *testing.T) {
	zone := mustEncodeTest(t, "example.")
	nsName := mustEncodeTest(t, "ns.example.")
	raw := buildTestMessage(
		0x3333, 0x8180,
		[]testQuestionWire{{Name: zone, Type: TypeNS, Class: ClassIN}},
		[]testRRWire{{Name: zone, Type: TypeNS, Class: ClassIN, TTL: 3600, RData: nsName}},
		[]testRRWire{{Name: zone, Type: TypeSOA, Class: ClassIN, TTL: 3600, RData: []byte{
			0x01, 'a', 0x07, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 0x00,
			0x01, 'r', 0x07, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 0x00,
			0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 4, 0, 0, 0, 5,
		}}},
		[]testRRWire{{Name: []byte{0}, Type: TypeOPT, Class: 1232, TTL: 0, RData: nil}},
	)

	message, err := ParseMessage(raw)
	if err != nil {
		t.Fatalf("ParseMessage all sections: %v", err)
	}
	if len(message.Questions) != 1 || len(message.Answer) != 1 ||
		len(message.Authority) != 1 || len(message.Additional) != 1 {
		t.Fatalf("section lengths q=%d a=%d ns=%d ar=%d",
			len(message.Questions), len(message.Answer), len(message.Authority), len(message.Additional))
	}
	if message.Authority[0].Type != TypeSOA || len(message.Authority[0].RData) != 42 {
		t.Fatalf("unexpected SOA RR: type=%d rdlen=%d", message.Authority[0].Type, len(message.Authority[0].RData))
	}
	opt := message.Additional[0]
	if opt.Type != TypeOPT || opt.Class != 1232 || opt.Name != "." || len(opt.RData) != 0 {
		t.Fatalf("unexpected OPT RR: %+v", opt)
	}
}

func TestParseNameCompressionValidPointer(t *testing.T) {
	base := mustEncodeTest(t, "example.com.")
	data := append(append([]byte(nil), base...), 0xc0, 0x00)

	expanded, fieldEnd, err := ParseName(data, len(base))
	if err != nil {
		t.Fatalf("ParseName: %v", err)
	}
	if fieldEnd != len(data) {
		t.Fatalf("fieldEnd = %d, want %d", fieldEnd, len(data))
	}
	if !bytes.Equal(expanded, base) {
		t.Fatalf("expanded = %x, want %x", expanded, base)
	}
}

func TestParseNameRejectsSelfLoopAndForwardJump(t *testing.T) {
	tests := []struct {
		name  string
		data  []byte
		start int
		want  error
	}{
		{
			name:  "self pointer",
			data:  []byte{0xc0, 0x00},
			start: 0,
			want:  ErrPointerForward,
		},
		{
			name: "forward pointer cycle first edge",
			data: func() []byte {
				data := make([]byte, 24)
				data[0], data[1] = 0xc0, 0x0c
				data[12], data[13] = 0xc0, 0x00
				return data
			}(),
			start: 0,
			want:  ErrPointerForward,
		},
		{
			name: "backward chain reaches forward edge",
			data: func() []byte {
				data := make([]byte, 22)
				data[12], data[13] = 0xc0, 20
				data[20], data[21] = 0xc0, 12
				return data
			}(),
			start: 20,
			want:  ErrPointerForward,
		},
		{
			name: "pointer target label overruns message",
			data: func() []byte {
				data := make([]byte, 12)
				data[5] = 63
				data[10], data[11] = 0xc0, 5
				return data
			}(),
			start: 10,
			want:  ErrTruncated,
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			_, _, err := ParseName(tt.data, tt.start)
			if !errors.Is(err, tt.want) {
				t.Fatalf("ParseName error = %v, want %v", err, tt.want)
			}
		})
	}
}

func TestParseNameRejectsExpansionOver255(t *testing.T) {
	longDirect := make([]byte, 0, 257)
	for label := 0; label < 128; label++ {
		longDirect = append(longDirect, 1, 'a')
	}
	longDirect = append(longDirect, 0)
	if _, _, err := ParseName(longDirect, 0); !errors.Is(err, ErrNameTooLong) {
		t.Fatalf("direct long name error = %v, want ErrNameTooLong", err)
	}

	base := make([]byte, 0, 201)
	for label := 0; label < 100; label++ {
		base = append(base, 1, 'b')
	}
	base = append(base, 0)
	data := append([]byte(nil), base...)
	for label := 0; label < 30; label++ {
		data = append(data, 1, 'c')
	}
	data = append(data, 0xc0, 0x00)
	if _, _, err := ParseName(data, len(base)); !errors.Is(err, ErrNameTooLong) {
		t.Fatalf("compressed expansion error = %v, want ErrNameTooLong", err)
	}
}

func TestParseMessageRejectsTrailingBytesAndTruncation(t *testing.T) {
	raw := buildTestMessage(1, 0x8180, nil, nil, nil, nil)
	if _, err := ParseMessage(append(raw, 0)); !errors.Is(err, ErrMalformedMessage) {
		t.Fatalf("trailing byte error = %v", err)
	}
	if _, err := ParseMessage(raw[:5]); !errors.Is(err, ErrMalformedMessage) {
		t.Fatalf("short header error = %v", err)
	}
}

func TestParseMessageCompressedRRName(t *testing.T) {
	queryName := mustEncodeTest(t, "www.example.com.")
	var raw []byte
	raw = appendU16(raw, 0x2222)
	raw = appendU16(raw, 0x8180)
	raw = appendU16(raw, 1) // QD
	raw = appendU16(raw, 1) // AN
	raw = appendU16(raw, 0) // NS
	raw = appendU16(raw, 0) // AR
	raw = append(raw, queryName...)
	raw = appendU16(raw, TypeA)
	raw = appendU16(raw, ClassIN)

	answerPointerOffset := len(raw)
	if answerPointerOffset != 33 {
		t.Fatalf("answer pointer offset = %d, want 33", answerPointerOffset)
	}
	raw = append(raw, 0xc0, 0x0c) // pointer to question name at offset 12
	raw = appendU16(raw, TypeA)
	raw = appendU16(raw, ClassIN)
	raw = appendU32(raw, 60)
	raw = appendU16(raw, 4)
	raw = append(raw, 192, 0, 2, 1)

	message, err := ParseMessage(raw)
	if err != nil {
		t.Fatalf("ParseMessage with compressed RR owner: %v", err)
	}
	if len(message.Answer) != 1 {
		t.Fatalf("Answer length = %d", len(message.Answer))
	}
	rr := message.Answer[0]
	if rr.Name != "www.example.com." || !bytes.Equal(rr.NameWire, queryName) {
		t.Fatalf("compressed owner expanded incorrectly: %q %x", rr.Name, rr.NameWire)
	}
	if rr.RDataOffset != answerPointerOffset+2+10 || !bytes.Equal(rr.RData, []byte{192, 0, 2, 1}) {
		t.Fatalf("RR RDATA boundary wrong: offset=%d rdata=%x", rr.RDataOffset, rr.RData)
	}
}

func TestCanonicalRDataResolvesCompressedCNAME(t *testing.T) {
	target := mustEncodeTest(t, "target.example.")
	data := append([]byte(nil), target...)
	data = append(data, 0, 0, 0, 0) // padding before RDATA pointer
	rdataOffset := len(data)
	rdata := []byte{0xc0, 0x00}
	data = append(data, rdata...)

	message := &Message{Data: data}
	rr := &RR{Type: TypeCNAME, RData: rdata, RDataOffset: rdataOffset}
	got, err := CanonicalRData(message, rr)
	if err != nil {
		t.Fatalf("CanonicalRData compressed CNAME: %v", err)
	}
	if want := CanonicalNameWire(target); !bytes.Equal(got, want) {
		t.Fatalf("canonical CNAME = %x, want %x", got, want)
	}

	forwardRData := []byte{0xc0, byte(rdataOffset + 2)}
	forwardData := append([]byte(nil), forwardRData...)
	forwardRR := &RR{Type: TypeCNAME, RData: forwardRData, RDataOffset: 0}
	if _, err := CanonicalRData(&Message{Data: forwardData}, forwardRR); !errors.Is(err, ErrPointerForward) {
		t.Fatalf("forward RDATA pointer error = %v, want ErrPointerForward", err)
	}
}
