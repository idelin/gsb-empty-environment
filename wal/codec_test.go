package wal

import (
	"encoding/binary"
	"testing"
)

func TestChecksumVectors(t *testing.T) {
	// One 8-byte block, words 0x11223344 and 0x55667788, seeded from (0,0).
	be := []byte{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}
	le := []byte{0x44, 0x33, 0x22, 0x11, 0x88, 0x77, 0x66, 0x55}

	s0, s1 := checksum(false, be, 0, 0)
	if s0 != 0x11223344 || s1 != 0x6688aacc {
		t.Fatalf("big-endian checksum = (%08x,%08x), want (11223344,6688aacc)", s0, s1)
	}
	s0, s1 = checksum(true, le, 0, 0)
	if s0 != 0x11223344 || s1 != 0x6688aacc {
		t.Fatalf("little-endian checksum = (%08x,%08x), want same logical words", s0, s1)
	}

	// The same byte stream must yield different sums under the two word
	// orders, proving both checksum sequences are exercised.
	le0, le1 := checksum(true, be, 0, 0)
	if le0 == s0 && le1 == s1 {
		t.Fatalf("little/big-endian checksums unexpectedly equal: (%08x,%08x)", le0, le1)
	}

	// Two blocks verify the running (s0,s1) accumulation across blocks.
	two := []byte{
		0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
		0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04,
	}
	want0, want1 := uint32(0x00000001), uint32(0x00000003)
	want0 += 0x00000003 + want1 // 1+3+3 = 7
	want1 += 0x00000004 + want0 // 3+4+7 = 14
	got0, got1 := checksum(false, two, 0, 0)
	if got0 != want0 || got1 != want1 {
		t.Fatalf("two-block checksum = (%08x,%08x), want (%08x,%08x)", got0, got1, want0, want1)
	}

	// Non-zero seed must carry into the result.
	seed0, seed1 := checksum(false, be, 0x10, 0x20)
	plain0, plain1 := checksum(false, be, 0, 0)
	if seed0 == plain0 && seed1 == plain1 {
		t.Fatalf("seed ignored by checksum: (%08x,%08x)", seed0, seed1)
	}
}

func TestChecksumHeaderBothMagics(t *testing.T) {
	for _, magic := range []uint32{WALMagicLE, WALMagicBE} {
		h := Header{
			Magic:         magic,
			Version:       WALHeaderVersion,
			PageSize:      4096,
			CheckpointSeq: 7,
			Salt1:         0xaaaaaaaa,
			Salt2:         0xbbbbbbbb,
		}
		c0, c1 := ChecksumHeader(&h)
		h.Checksum1, h.Checksum2 = c0, c1

		raw, err := h.MarshalBinary()
		if err != nil {
			t.Fatalf("magic %08x marshal: %v", magic, err)
		}
		var back Header
		if err := back.UnmarshalBinary(raw); err != nil {
			t.Fatalf("magic %08x unmarshal: %v", magic, err)
		}
		v0, v1 := ChecksumHeader(&back)
		if v0 != c0 || v1 != c1 {
			t.Fatalf("magic %08x header checksum not stable", magic)
		}
		if binary.BigEndian.Uint32(raw[0:]) != magic {
			t.Fatalf("magic not big-endian on disk")
		}
		if len(raw) != HeaderSize {
			t.Fatalf("WAL header size = %d, want %d", len(raw), HeaderSize)
		}
	}
}

func TestFrameHeaderRoundTrip(t *testing.T) {
	fh := FrameHeader{
		PageNo:    42,
		DBSize:    99,
		Salt1:     0xdeadbeef,
		Salt2:     0xfeedface,
		Checksum1: 0x12345678,
		Checksum2: 0x9abcdef0,
	}
	raw, err := fh.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) != FrameHdrSize {
		t.Fatalf("frame header size = %d, want %d", len(raw), FrameHdrSize)
	}
	var back FrameHeader
	if err := back.UnmarshalBinary(raw); err != nil {
		t.Fatal(err)
	}
	if back != fh {
		t.Fatalf("frame header round trip mismatch: %+v != %+v", back, fh)
	}
	if binary.BigEndian.Uint32(raw[0:]) != 42 {
		t.Fatal("pgno not big-endian on disk")
	}
}

func TestHeaderValidation(t *testing.T) {
	var h Header
	raw := make([]byte, HeaderSize-1)
	if err := h.UnmarshalBinary(raw); err == nil {
		t.Fatal("expected error on short header")
	}

	bad := Header{Magic: 0xdeadbeef, Version: WALHeaderVersion, PageSize: 4096}
	buf, _ := bad.MarshalBinary()
	if err := h.UnmarshalBinary(buf); err == nil {
		t.Fatal("expected error on unknown magic")
	}

	bad = Header{Magic: WALMagicBE, Version: 1, PageSize: 4096}
	buf, _ = bad.MarshalBinary()
	if err := h.UnmarshalBinary(buf); err == nil {
		t.Fatal("expected error on bad version")
	}

	for _, n := range []uint32{0, 100, 1024 * 3, 1 << 17} {
		if validPageSize(n) {
			t.Fatalf("page size %d accepted", n)
		}
	}
	for _, n := range []uint32{512, 1024, 4096, 65536} {
		if !validPageSize(n) {
			t.Fatalf("page size %d rejected", n)
		}
	}
}

func TestFrameChecksumCoversHeadAndPage(t *testing.T) {
	page := testPage(512, 0x7)
	fh := FrameHeader{PageNo: 5, DBSize: 2, Salt1: 1, Salt2: 2}

	c0, c1 := frameChecksum(false, &fh, page, 9, 10)

	// Independent recomputation: first 8 header bytes, then the full page.
	head := make([]byte, FrameHdrSize)
	binary.BigEndian.PutUint32(head[0:], fh.PageNo)
	binary.BigEndian.PutUint32(head[4:], fh.DBSize)
	want0, want1 := checksum(false, head[:8], 9, 10)
	want0, want1 = checksum(false, page, want0, want1)
	if c0 != want0 || c1 != want1 {
		t.Fatalf("frame checksum (%08x,%08x) != (%08x,%08x)", c0, c1, want0, want1)
	}

	// Changing either the header or one page byte must break the checksum.
	fh2 := fh
	fh2.PageNo = 6
	if g0, _ := frameChecksum(false, &fh2, page, 9, 10); g0 == c0 {
		t.Fatal("checksum failed to detect header change")
	}
	page2 := append([]byte(nil), page...)
	page2[16] ^= 0xff
	if g0, _ := frameChecksum(false, &fh, page2, 9, 10); g0 == c0 {
		t.Fatal("checksum failed to detect page change")
	}
}
