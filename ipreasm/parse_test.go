package ipreasm

import (
	"bytes"
	"encoding/binary"
	"errors"
	"testing"
)

func ipv4Packet(id uint16, flagsFrag uint16, payload []byte) []byte {
	pkt := make([]byte, 20+len(payload))
	pkt[0] = 0x45
	binary.BigEndian.PutUint16(pkt[2:4], uint16(20+len(payload)))
	binary.BigEndian.PutUint16(pkt[4:6], id)
	binary.BigEndian.PutUint16(pkt[6:8], flagsFrag)
	pkt[9] = 17
	pkt[12], pkt[13], pkt[14], pkt[15] = 10, 0, 0, 1
	pkt[16], pkt[17], pkt[18], pkt[19] = 10, 0, 0, 2
	copy(pkt[20:], payload)
	return pkt
}

func TestParseIPv4AndReassemble(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	original := bytesRange(0, 40)

	f0, err := ParseIPv4(ipv4Packet(100, 0x2000, original[0:16]))
	if err != nil {
		t.Fatalf("parse f0: %v", err)
	}
	if f0.Offset != 0 || !f0.MoreFragments || f0.HeaderLen != 20 || f0.Key.Protocol != 17 || f0.Key.ID != 100 {
		t.Fatalf("f0 metadata wrong: %+v", f0)
	}
	f1, err := ParseIPv4(ipv4Packet(100, 0x2002, original[16:32]))
	if err != nil {
		t.Fatalf("parse f1: %v", err)
	}
	if f1.Offset != 16 {
		t.Fatalf("f1 offset wrong: %d", f1.Offset)
	}
	f2, err := ParseIPv4(ipv4Packet(100, 0x0004, original[32:40]))
	if err != nil {
		t.Fatalf("parse f2: %v", err)
	}
	if f2.MoreFragments || f2.Offset != 32 {
		t.Fatalf("f2 metadata wrong: %+v", f2)
	}

	if dg, err := e.Process(f0); err != nil || dg != nil {
		t.Fatalf("f0 process: %v %v", dg, err)
	}
	if dg, err := e.Process(f2); err != nil || dg != nil {
		t.Fatalf("f2 process: %v %v", dg, err)
	}
	dg, err := e.Process(f1)
	if err != nil || dg == nil || !bytes.Equal(dg.Payload, original) {
		t.Fatalf("wire reassembly failed: dg=%v err=%v", dg, err)
	}
}

func TestParseIPv4Malformed(t *testing.T) {
	if _, err := ParseIPv4(make([]byte, 19)); !errors.Is(err, ErrShortPacket) {
		t.Fatalf("short: %v", err)
	}
	bad := ipv4Packet(1, 0, make([]byte, 8))
	bad[0] = 0x65
	if _, err := ParseIPv4(bad); !errors.Is(err, ErrBadIPVersion) {
		t.Fatalf("version: %v", err)
	}
	trunc := ipv4Packet(1, 0, make([]byte, 8))
	binary.BigEndian.PutUint16(trunc[2:4], 100)
	if _, err := ParseIPv4(trunc); !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncated: %v", err)
	}
}

// ipv6Packet wraps payload in an IPv6 packet whose extension chain contains a
// Fragment Header directly after the fixed header.
func ipv6Packet(id uint32, off16 uint16, more bool, nh byte, payload []byte) []byte {
	fragOff := off16 << 3
	if more {
		fragOff |= 1
	}
	pkt := make([]byte, 40+8+len(payload))
	pkt[0] = 0x60
	binary.BigEndian.PutUint16(pkt[4:6], uint16(8+len(payload)))
	pkt[6] = 44 // Next Header: Fragment Header
	pkt[7] = 64
	for i := 8; i < 24; i++ {
		pkt[i] = 0x20
	}
	pkt[23] = 1
	pkt[39] = 2
	fh := pkt[40:48]
	fh[0] = nh // upper-layer protocol
	binary.BigEndian.PutUint16(fh[2:4], fragOff)
	binary.BigEndian.PutUint32(fh[4:8], id)
	copy(pkt[48:], payload)
	return pkt
}

func TestParseIPv6AndReassemble(t *testing.T) {
	e := testEngine(PolicyFirstWins)
	original := bytesRange(0, 32)

	f0, err := ParseIPv6(ipv6Packet(777, 0, true, 58, original[0:16]))
	if err != nil {
		t.Fatalf("parse f0: %v", err)
	}
	if f0.Key.Family != IPv6 || f0.Key.ID != 777 || f0.NextHeader != 58 || !f0.MoreFragments || f0.Offset != 0 {
		t.Fatalf("f0 metadata wrong: %+v", f0)
	}
	f1, err := ParseIPv6(ipv6Packet(777, 2, false, 58, original[16:32]))
	if err != nil || f1.Offset != 16 || f1.MoreFragments {
		t.Fatalf("f1 parse wrong: %+v err=%v", f1, err)
	}

	if dg, err := e.Process(f1); err != nil || dg != nil {
		t.Fatalf("f1 process: %v %v", dg, err)
	}
	dg, err := e.Process(f0)
	if err != nil || dg == nil || !bytes.Equal(dg.Payload, original) || dg.Protocol != 58 {
		t.Fatalf("ipv6 reassembly failed: dg=%v err=%v", dg, err)
	}
}

func TestParseIPv6WithHopByHop(t *testing.T) {
	// Hop-by-Hop Options (8 bytes, Next Header 44) then Fragment Header.
	pkt := make([]byte, 40+8+8+8)
	pkt[0] = 0x60
	binary.BigEndian.PutUint16(pkt[4:6], 24)
	pkt[6] = 0
	pkt[7] = 64
	hb := pkt[40:48]
	hb[0] = 44
	hb[1] = 0 // length 0 -> 8 bytes
	fh := pkt[48:56]
	fh[0] = 17
	binary.BigEndian.PutUint16(fh[2:4], 0) // offset 0, MF=0
	binary.BigEndian.PutUint32(fh[4:8], 9)
	pkt[56] = 0xAB

	frag, err := ParseIPv6(pkt)
	if err != nil {
		t.Fatalf("hop-by-hop chain: %v", err)
	}
	if frag.Key.ID != 9 || frag.NextHeader != 17 || frag.Offset != 0 || frag.MoreFragments || len(frag.Payload) != 8 || frag.Payload[0] != 0xAB {
		t.Fatalf("chain fragment wrong: %+v", frag)
	}
}

func TestParseIPv6NoFragmentHeader(t *testing.T) {
	pkt := make([]byte, 40+8)
	pkt[0] = 0x60
	binary.BigEndian.PutUint16(pkt[4:6], 8)
	pkt[6] = 17 // TCP, no fragment header in chain
	if _, err := ParseIPv6(pkt); !errors.Is(err, ErrBadNextHeader) {
		t.Fatalf("expected ErrBadNextHeader, got %v", err)
	}
}
