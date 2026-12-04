package rtp

import (
	"bytes"
	"errors"
	"testing"
)

func sampleReportBlock() ReportBlock {
	return ReportBlock{
		SSRC:             0x01020304,
		FractionLost:     73,
		CumulativeLost:   -2,
		HighestSequence:  0x0001000F, // cycles=1 + max 15
		Jitter:           1234,
		LastSR:           0xAABBCCDD,
		DelaySinceLastSR: 0x00001000,
	}
}

func TestReceiverReportRoundTrip(t *testing.T) {
	rr := &ReceiverReport{SSRC: 0xDEADBEEF, Reports: []ReportBlock{sampleReportBlock()}}
	wire, err := rr.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if wire[0] != 0x81 { // V=2, RC=1
		t.Fatalf("RR byte0 = 0x%02x, want 0x81", wire[0])
	}
	if wire[1] != RTCPTypeRR {
		t.Fatalf("PT = %d, want 201", wire[1])
	}
	// Total = 4 header + 4 SSRC + 24 block = 32 -> length field 7.
	if got := int(uint16(wire[2])<<8 | uint16(wire[3])); got != 7 {
		t.Fatalf("length field = %d, want 7", got)
	}
	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed, ok := pkt.(*ReceiverReport)
	if !ok {
		t.Fatalf("got %T, want *ReceiverReport", pkt)
	}
	if parsed.SSRC != 0xDEADBEEF || len(parsed.Reports) != 1 {
		t.Fatalf("RR header wrong: %+v", parsed)
	}
	rb := parsed.Reports[0]
	want := sampleReportBlock()
	if rb != want {
		t.Fatalf("report block mismatch:\n got %+v\nwant %+v", rb, want)
	}
	// Layout: [0:4] RTCP header, [4:8] reporter SSRC, report block at
	// [8:32]: block SSRC [8:12], fraction [12], cumulative 24-bit [13:16].
	// Cumulative -2 encodes as FF FF FE.
	if wire[12] != 73 {
		t.Fatalf("fraction byte = %d, want 73", wire[12])
	}
	if wire[13] != 0xFF || wire[14] != 0xFF || wire[15] != 0xFE {
		t.Fatalf("cumulative bytes = %02x %02x %02x, want ff ff fe", wire[13], wire[14], wire[15])
	}
}

func TestSenderReportRoundTrip(t *testing.T) {
	sr := &SenderReport{
		SSRC:         0x11111111,
		NTPTimestamp: 0x12345678_9ABCDEF0,
		RTPTimestamp: 0xCAFEBABE,
		PacketCount:  1000,
		OctetCount:   500000,
		Reports:      []ReportBlock{sampleReportBlock(), sampleReportBlock()},
	}
	wire, err := sr.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if wire[0] != 0x82 { // RC=2
		t.Fatalf("SR byte0 = 0x%02x want 0x82", wire[0])
	}
	if wire[1] != RTCPTypeSR {
		t.Fatalf("PT = %d want 200", wire[1])
	}
	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed, ok := pkt.(*SenderReport)
	if !ok {
		t.Fatalf("got %T", pkt)
	}
	if parsed.NTPTimestamp != 0x12345678_9ABCDEF0 {
		t.Fatalf("NTP = %#x", parsed.NTPTimestamp)
	}
	if parsed.RTPTimestamp != 0xCAFEBABE || parsed.PacketCount != 1000 || parsed.OctetCount != 500000 {
		t.Fatalf("sender info wrong: %+v", parsed)
	}
	if len(parsed.Reports) != 2 || parsed.Reports[1].SSRC != 0x01020304 {
		t.Fatalf("reports wrong: %+v", parsed.Reports)
	}
}

func TestSDESRoundTrip(t *testing.T) {
	sdes := &SourceDescription{Chunks: []SDESChunk{
		NewCNAMEChunk(0xAAAAAAAA, "sender@example.com"),
		{SSRC: 0xBBBBBBBB, Items: []SDESItem{
			{Type: SDESItemNAME, Value: []byte("Alice")},
			{Type: SDESItemTOOL, Value: []byte("ps-rtp")},
		}},
	}}
	wire, err := sdes.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if wire[0]&0x1f != 2 || wire[1] != RTCPTypeSDES {
		t.Fatalf("SDES header wrong: %02x %02x", wire[0], wire[1])
	}
	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed, ok := pkt.(*SourceDescription)
	if !ok {
		t.Fatalf("got %T", pkt)
	}
	if len(parsed.Chunks) != 2 {
		t.Fatalf("chunks = %d", len(parsed.Chunks))
	}
	if cname := parsed.Chunks[0].CNAME(); cname != "sender@example.com" {
		t.Fatalf("CNAME = %q", cname)
	}
	if parsed.Chunks[1].SSRC != 0xBBBBBBBB || len(parsed.Chunks[1].Items) != 2 {
		t.Fatalf("chunk2 wrong: %+v", parsed.Chunks[1])
	}
	if string(parsed.Chunks[1].Items[0].Value) != "Alice" {
		t.Fatalf("name item = %q", parsed.Chunks[1].Items[0].Value)
	}
	// Every chunk must be 32-bit aligned on the wire.
	if len(wire)%4 != 0 {
		t.Fatal("SDES packet not 32-bit aligned")
	}
}

func TestByeRoundTripWithReason(t *testing.T) {
	bye := &Bye{SSRCs: []uint32{0x12345678}, Reason: "goodbye"}
	wire, err := bye.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed, ok := pkt.(*Bye)
	if !ok {
		t.Fatalf("got %T", pkt)
	}
	if len(parsed.SSRCs) != 1 || parsed.SSRCs[0] != 0x12345678 || parsed.Reason != "goodbye" {
		t.Fatalf("BYE wrong: %+v", parsed)
	}

	// Short reason forces alignment padding + P bit.
	byeShort := &Bye{SSRCs: []uint32{1}, Reason: "hi"}
	wireShort, err := byeShort.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if wireShort[0]&0x20 == 0 {
		t.Fatal("expected padding bit for unaligned BYE reason")
	}
	pkt2, err := ParseRTCP(wireShort)
	if err != nil {
		t.Fatal(err)
	}
	if p2 := pkt2.(*Bye); p2.Reason != "hi" || len(p2.SSRCs) != 1 {
		t.Fatalf("short BYE wrong: %+v", p2)
	}

	// BYE without reason.
	byeNoReason := &Bye{SSRCs: []uint32{2, 3}}
	wireNR, err := byeNoReason.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	pkt3, err := ParseRTCP(wireNR)
	if err != nil {
		t.Fatal(err)
	}
	if p3 := pkt3.(*Bye); len(p3.SSRCs) != 2 || p3.Reason != "" {
		t.Fatalf("no-reason BYE wrong: %+v", p3)
	}
}

func TestCompoundPacketMixed(t *testing.T) {
	rr := &ReceiverReport{SSRC: 0x01010101, Reports: []ReportBlock{sampleReportBlock()}}
	sdes := NewCNAMEChunk(0x01010101, "compound@host")
	sdesMsg := &SourceDescription{Chunks: []SDESChunk{sdes}}
	nack := &GenericNack{
		SenderSSRC: 0x01010101,
		MediaSSRC:  0x02020202,
		Entries:    []NackEntry{{PID: 1000, BLP: 0xFFFF}},
	}
	bye := &Bye{SSRCs: []uint32{0x01010101}, Reason: "leaving"}
	compound := &CompoundPacket{Packets: []RTCPPacket{rr, sdesMsg, nack, bye}}
	wire, err := compound.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseCompound(wire)
	if err != nil {
		t.Fatalf("ParseCompound: %v", err)
	}
	if len(parsed.Packets) != 4 {
		t.Fatalf("compound messages = %d, want 4", len(parsed.Packets))
	}
	if _, ok := parsed.Packets[0].(*ReceiverReport); !ok {
		t.Fatalf("msg0 = %T", parsed.Packets[0])
	}
	if _, ok := parsed.Packets[1].(*SourceDescription); !ok {
		t.Fatalf("msg1 = %T", parsed.Packets[1])
	}
	nackParsed, ok := parsed.Packets[2].(*GenericNack)
	if !ok {
		t.Fatalf("msg2 = %T, want *GenericNack", parsed.Packets[2])
	}
	if nackParsed.Entries[0].PID != 1000 || nackParsed.Entries[0].BLP != 0xFFFF {
		t.Fatalf("NACK entry wrong: %+v", nackParsed.Entries[0])
	}
	if _, ok := parsed.Packets[3].(*Bye); !ok {
		t.Fatalf("msg3 = %T", parsed.Packets[3])
	}

	// Re-marshal the parsed compound must reproduce identical bytes.
	wire2, err := parsed.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(wire, wire2) {
		t.Fatalf("compound re-marshal mismatch\nfirst:  %x\nsecond: %x", wire, wire2)
	}
}

func TestRTCPErrors(t *testing.T) {
	if _, err := ParseRTCP(make([]byte, 3)); !errors.Is(err, ErrShortRTCP) {
		t.Fatalf("short RTCP err = %v", err)
	}
	badVer := make([]byte, 8)
	badVer[0] = 0x40 // version 1
	if _, err := ParseRTCP(badVer); !errors.Is(err, ErrBadRTCPVersion) {
		t.Fatalf("bad version err = %v", err)
	}
	badLen := make([]byte, 8)
	badLen[0] = 0x80
	badLen[1] = RTCPTypeRR
	badLen[2], badLen[3] = 0x00, 0x64 // 100 words -> 404 bytes
	if _, err := ParseRTCP(badLen); !errors.Is(err, ErrBadRTCPLength) {
		t.Fatalf("bad length err = %v", err)
	}
	// Trailing bytes for a single-message parse.
	rr := &ReceiverReport{SSRC: 1}
	wire, _ := rr.Marshal()
	withTrailing := append(append([]byte{}, wire...), 0x00)
	if _, err := ParseRTCP(withTrailing); !errors.Is(err, ErrBadRTCPLength) {
		t.Fatalf("trailing bytes err = %v", err)
	}
}

func TestUnknownRTCPTypeRetained(t *testing.T) {
	// PT 204 APP with a body.
	// length field 4 -> total size 4*(4+1) = 20 bytes.
	app := []byte{0x80, 204, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 'A', 'P', 'P', '!', 1, 2, 3, 4, 5, 6, 7, 8}
	parsed, err := ParseCompound(app)
	if err != nil {
		t.Fatal(err)
	}
	unknown, ok := parsed.Packets[0].(*UnknownRTCP)
	if !ok {
		t.Fatalf("got %T", parsed.Packets[0])
	}
	if unknown.RTCPType() != 204 {
		t.Fatalf("type = %d", unknown.RTCPType())
	}
	reMarshaled, err := unknown.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(reMarshaled, app) {
		t.Fatalf("unknown re-marshal mismatch: %x vs %x", reMarshaled, app)
	}
}
