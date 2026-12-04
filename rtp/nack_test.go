package rtp

import (
	"reflect"
	"testing"
)

func TestNackBitmapPackUnpack(t *testing.T) {
	entry, ok := PackNackEntry([]uint16{1000, 1001, 1005})
	if !ok {
		t.Fatal("PackNackEntry failed")
	}
	if entry.PID != 1000 {
		t.Fatalf("PID = %d, want 1000", entry.PID)
	}
	// delta 1 -> bit 0; delta 5 -> bit 4 => 0x0011.
	if entry.BLP != 0x0011 {
		t.Fatalf("BLP = 0x%04x, want 0x0011", entry.BLP)
	}
	got := UnpackNackEntry(entry)
	want := []uint16{1000, 1001, 1005}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("unpack = %v, want %v", got, want)
	}
	if !entry.Has(1000) || !entry.Has(1001) || !entry.Has(1005) {
		t.Fatal("Has() mismatch")
	}
	if entry.Has(1002) || entry.Has(1017) {
		t.Fatal("Has() incorrectly matched non-member")
	}

	// 17 consecutive missing packets -> PID first, BLP all 16 bits.
	burst := make([]uint16, 17)
	for i := range burst {
		burst[i] = uint16(2000 + i)
	}
	big, ok := PackNackEntry(burst)
	if !ok {
		t.Fatal("17-packet burst should pack into one entry")
	}
	if big.PID != 2000 || big.BLP != 0xFFFF {
		t.Fatalf("big entry = PID %d BLP 0x%04x, want 2000/0xffff", big.PID, big.BLP)
	}
	if seqs := big.Sequences(); len(seqs) != 17 {
		t.Fatalf("Sequences len = %d, want 17", len(seqs))
	} else {
		for i, seq := range big.Sequences() {
			if seq != uint16(2000+i) {
				t.Fatalf("seq[%d] = %d, want %d", i, seq, 2000+i)
			}
		}
	}

	// Window overflow: offset 17 cannot be represented.
	if _, ok := PackNackEntry([]uint16{1000, 1017}); ok {
		t.Fatal("delta 17 must not pack into one entry")
	}

	// Empty input.
	if _, ok := PackNackEntry(nil); ok {
		t.Fatal("empty pack must fail")
	}
}

func TestNackBitmapWrap65535(t *testing.T) {
	// Four losses straddling the 16-bit wrap in extended space.
	entries := GroupNackEntries([]uint32{65534, 65535, 65536, 65537})
	if len(entries) != 1 {
		t.Fatalf("entries = %d, want 1 (%+v)", len(entries), entries)
	}
	e := entries[0]
	if e.PID != 65534 {
		t.Fatalf("PID = %d, want 65534", e.PID)
	}
	// offsets: 1->bit0 (65535), 2->bit1 (0), 3->bit2 (1) => 0x0007.
	if e.BLP != 0x0007 {
		t.Fatalf("BLP = 0x%04x, want 0x0007", e.BLP)
	}
	if got := e.Sequences(); !reflect.DeepEqual(got, []uint16{65534, 65535, 0, 1}) {
		t.Fatalf("wrapped sequences = %v", got)
	}
}

func TestGroupNackEntriesBurstAndGaps(t *testing.T) {
	// 34 consecutive -> exactly two full (PID+16) entries.
	missing := make([]uint32, 34)
	for i := range missing {
		missing[i] = 1000 + uint32(i)
	}
	entries := GroupNackEntries(missing)
	if len(entries) != 2 {
		t.Fatalf("34 burst -> %d entries, want 2", len(entries))
	}
	if entries[0] != (NackEntry{PID: 1000, BLP: 0xFFFF}) {
		t.Fatalf("entry0 = %+v", entries[0])
	}
	if entries[1] != (NackEntry{PID: 1017, BLP: 0xFFFF}) {
		t.Fatalf("entry1 = %+v", entries[1])
	}

	// A gap of 20 splits entries.
	gapped := GroupNackEntries([]uint32{1000, 1020, 1021})
	if len(gapped) != 2 {
		t.Fatalf("gapped -> %d entries, want 2: %+v", len(gapped), gapped)
	}
	if gapped[0].PID != 1000 || gapped[0].BLP != 0 {
		t.Fatalf("gap entry0 = %+v", gapped[0])
	}
	if gapped[1].PID != 1020 || gapped[1].BLP != 0x0001 { // 1021 at offset 1
		t.Fatalf("gap entry1 = %+v", gapped[1])
	}
}

func TestGenericNACKWireRoundTrip(t *testing.T) {
	nack := &GenericNack{
		SenderSSRC: 0x11111111,
		MediaSSRC:  0x22222222,
		Entries: []NackEntry{
			{PID: 1000, BLP: 0xFFFF},
			{PID: 65535, BLP: 0x0001}, // requests 65535 and wrapped 0
		},
	}
	wire, err := nack.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	// Common header: V=2, P=0, FMT=1 -> 0x81; PT=205 (0xCD).
	if wire[0] != 0x81 || wire[1] != RTCPTypeRTPFB {
		t.Fatalf("NACK header = %02x %02x", wire[0], wire[1])
	}
	// Total = 4 + 8 + 8 = 20 -> length field 4.
	if l := int(uint16(wire[2])<<8 | uint16(wire[3])); l != 4 {
		t.Fatalf("length = %d, want 4", l)
	}
	// Sender/media SSRC.
	if got := uint32(wire[4])<<24 | uint32(wire[5])<<16 | uint32(wire[6])<<8 | uint32(wire[7]); got != 0x11111111 {
		t.Fatalf("sender ssrc = %x", got)
	}
	// First FCI PID at offset 12.
	if pid := uint16(wire[12])<<8 | uint16(wire[13]); pid != 1000 {
		t.Fatalf("first PID = %d", pid)
	}
	if blp := uint16(wire[14])<<8 | uint16(wire[15]); blp != 0xFFFF {
		t.Fatalf("first BLP = %04x", blp)
	}

	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatalf("ParseRTCP: %v", err)
	}
	parsed, ok := pkt.(*GenericNack)
	if !ok {
		t.Fatalf("got %T, want *GenericNack", pkt)
	}
	if parsed.SenderSSRC != 0x11111111 || parsed.MediaSSRC != 0x22222222 {
		t.Fatalf("SSRCs = %x/%x", parsed.SenderSSRC, parsed.MediaSSRC)
	}
	if len(parsed.Entries) != 2 {
		t.Fatalf("entries = %d", len(parsed.Entries))
	}
	if parsed.Entries[0] != nack.Entries[0] || parsed.Entries[1] != nack.Entries[1] {
		t.Fatalf("entries mismatch: %+v vs %+v", parsed.Entries, nack.Entries)
	}
	all := parsed.NackSequences()
	if len(all) != 17+2 { // entry0: 17; entry1: PID 65535 + bit0 -> 0
		t.Fatalf("NackSequences len = %d, want 19 (%v)", len(all), all)
	}

	// Must also parse as part of a compound packet.
	compound, err := ParseCompound(wire)
	if err != nil || len(compound.Packets) != 1 {
		t.Fatalf("compound parse: %v packets=%d", err, len(compound.Packets))
	}
}

func TestGenericNACKEmptyFCI(t *testing.T) {
	nack := &GenericNack{SenderSSRC: 1, MediaSSRC: 2}
	wire, err := nack.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	pkt, err := ParseRTCP(wire)
	if err != nil {
		t.Fatal(err)
	}
	parsed := pkt.(*GenericNack)
	if len(parsed.Entries) != 0 || parsed.SenderSSRC != 1 {
		t.Fatalf("empty NACK wrong: %+v", parsed)
	}
}
