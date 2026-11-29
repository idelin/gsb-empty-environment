package quicsec

import (
	"errors"
	"testing"
)

func TestParseInitialValid(t *testing.T) {
	dcid := []byte{1, 2, 3, 4, 5, 6, 7, 8}
	scid := []byte{0xa1, 0xa2, 0xa3, 0xa4}
	token := []byte("address-validation-token")
	payload := initialPayload(4, 40)
	dg := buildInitial(1200, dcid, scid, token, payload)

	h, err := ParseLongHeader(dg)
	if err != nil {
		t.Fatalf("ParseLongHeader: %v", err)
	}
	if !h.IsInitial() || h.Version != Version1 {
		t.Fatalf("type/version wrong: %+v", h)
	}
	if string(h.DCID) != string(dcid) || string(h.SCID) != string(scid) {
		t.Fatalf("CIDs mismatch: dcid=%x scid=%x", h.DCID, h.SCID)
	}
	if string(h.Token) != string(token) {
		t.Fatalf("token mismatch: %x", h.Token)
	}
	if len(h.PacketNumber) != 4 {
		t.Fatalf("packet number len = %d, want 4", len(h.PacketNumber))
	}
	// Length covers the payload region including packet number.
	if h.Length != 40 || h.PayloadLen != 36 {
		t.Fatalf("length/payload mismatch: length=%d payload=%d", h.Length, h.PayloadLen)
	}
}

func TestParseInitialMinimumDatagramBoundary(t *testing.T) {
	payload := initialPayload(1, 10)
	dg := buildInitial(1200, []byte{1, 2}, []byte{3}, nil, payload)
	if _, err := ParseLongHeader(dg); err != nil {
		t.Fatalf("1200-byte initial rejected: %v", err)
	}

	short := buildInitial(0, []byte{1, 2}, []byte{3}, nil, payload)
	if len(short) >= 1200 {
		t.Fatal("test setup error: short datagram not short")
	}
	if _, err := ParseLongHeader(short); !errors.Is(err, ErrPacketTooShort) {
		t.Fatalf("short initial err = %v, want ErrPacketTooShort", err)
	}

	// 1199 bytes must also be rejected while 1200 passes.
	dg1199 := buildInitial(1199, []byte{1, 2}, []byte{3}, nil, payload)
	if _, err := ParseLongHeader(dg1199); !errors.Is(err, ErrPacketTooShort) {
		t.Fatalf("1199-byte initial err = %v", err)
	}
}

func TestParseLongHeaderFixedBit(t *testing.T) {
	payload := initialPayload(2, 20)
	dg := buildInitial(1200, []byte{1}, []byte{2}, nil, payload)
	dg[0] &^= 0x40 // clear fixed bit
	if _, err := ParseLongHeader(dg); !errors.Is(err, ErrFixedBit) {
		t.Fatalf("fixed bit err = %v, want ErrFixedBit", err)
	}
}

func TestParseLongHeaderReservedBits(t *testing.T) {
	payload := initialPayload(2, 20)
	dg := buildInitial(1200, []byte{1}, []byte{2}, nil, payload)
	dg[0] |= 0x0c // set reserved bits
	if _, err := ParseLongHeader(dg); !errors.Is(err, ErrReservedBits) {
		t.Fatalf("reserved bits err = %v", err)
	}
}

func TestParseConnectionIDLengths(t *testing.T) {
	payload := initialPayload(1, 5)

	// 20-byte CIDs are legal.
	longCID := make([]byte, 20)
	dg := buildInitial(1200, longCID, longCID, nil, payload)
	if _, err := ParseLongHeader(dg); err != nil {
		t.Fatalf("20-byte CIDs rejected: %v", err)
	}

	// 21-byte DCID is illegal.
	bad := []byte{0xc0}
	bad = appendU32BE(bad, Version1)
	bad = append(bad, 21)
	bad = append(bad, make([]byte, 21)...)
	bad = append(bad, 0)
	if _, err := ParseLongHeader(bad); !errors.Is(err, ErrConnectionIDLen) {
		t.Fatalf("21-byte CID err = %v", err)
	}

	// Truncated CID payload.
	trunc := []byte{0xc0}
	trunc = appendU32BE(trunc, Version1)
	trunc = append(trunc, 8, 1, 2)
	if _, err := ParseLongHeader(trunc); !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncated CID err = %v", err)
	}
}

func TestParseHandshakeAndZeroRTT(t *testing.T) {
	payload := initialPayload(3, 30)
	for _, typ := range []byte{PacketZeroRTT, PacketHandshake} {
		dg := buildLongWithVersion(typ, Version1, []byte{1, 2}, []byte{3}, payload, true)
		h, err := ParseLongHeader(dg)
		if err != nil {
			t.Fatalf("type %d: %v", typ, err)
		}
		if h.Type != typ || len(h.PacketNumber) != 3 {
			t.Fatalf("type %d parsed as %+v", typ, h)
		}
	}
}

func TestParseRetry(t *testing.T) {
	// Retry needs >=16 bytes after the CIDs (token + integrity tag).
	dg := buildRetry([]byte{1, 2}, []byte{3}, make([]byte, 20))
	h, err := ParseLongHeader(dg)
	if err != nil {
		t.Fatalf("retry: %v", err)
	}
	if h.Type != PacketRetry || h.PayloadLen != 20 {
		t.Fatalf("retry parse wrong: %+v", h)
	}

	bad := buildRetry([]byte{1}, []byte{2}, make([]byte, 15))
	if _, err := ParseLongHeader(bad); !errors.Is(err, ErrTruncated) {
		t.Fatalf("short retry err = %v", err)
	}
}

func TestParseLengthMismatchAndTruncation(t *testing.T) {
	// Declared Length larger than actual bytes.
	dg := buildInitialWithLength(
		buildInitial(1200, []byte{1}, []byte{2}, nil, initialPayload(1, 10)),
		2400)
	if _, err := ParseLongHeader(dg); !errors.Is(err, ErrLengthMismatch) {
		t.Fatalf("length mismatch err = %v", err)
	}

	// Truncated token field.
	trunc := []byte{0xc0}
	trunc = appendU32BE(trunc, Version1)
	trunc = append(trunc, 1, 0xaa, 1, 0xbb)
	trunc = mustAppendVarInt(trunc, 50) // claims 50 token bytes
	trunc = append(trunc, 1)
	if _, err := ParseLongHeader(trunc); !errors.Is(err, ErrTruncated) {
		t.Fatalf("truncated token err = %v", err)
	}

	// Empty datagram.
	if _, err := ParseLongHeader(nil); !errors.Is(err, ErrShortHeader) {
		t.Fatalf("empty err = %v", err)
	}
}

// buildInitialWithLength rewrites the Length varint of a generated Initial
// datagram to a fixed value, used to forge inconsistent Length fields.
func buildInitialWithLength(dg []byte, length uint64) []byte {
	rest := dg[5:]
	dl := int(rest[0])
	rest = rest[1+dl:]
	sl := int(rest[0])
	rest = rest[1+sl:]
	tl, n, err := DecodeVarInt(rest)
	if err != nil {
		panic(err)
	}
	rest = rest[n+int(tl):] // now positioned at the Length varint
	lenStart := len(dg) - len(rest)
	head := append([]byte(nil), dg[:lenStart]...)
	width := 1 << (dg[lenStart] >> 6)
	payload := dg[lenStart+width:]
	out := append(head, mustAppendVarInt(nil, length)...)
	out = append(out, payload...)
	if len(out) < len(dg) {
		out = append(out, make([]byte, len(dg)-len(out))...)
	}
	return out
}

func TestParseShortHeaderValid(t *testing.T) {
	dcid := []byte{9, 8, 7, 6, 5}
	// First payload byte 0x03 encodes a 4-byte packet number.
	payload := append([]byte{0x03}, make([]byte, 20)...)
	dg := buildShort(dcid, 4, payload)

	h, err := ParseShortHeader(dg, len(dcid))
	if err != nil {
		t.Fatalf("ParseShortHeader: %v", err)
	}
	if !h.FixedBit || string(h.DCID) != string(dcid) {
		t.Fatalf("short header mismatch: %+v", h)
	}
	if h.PacketNumberLen != 4 || len(h.PacketNumber) != 4 {
		t.Fatalf("pn len = %d", h.PacketNumberLen)
	}
}

func TestParseShortHeaderErrors(t *testing.T) {
	dcid := []byte{1, 2, 3}
	dg := buildShort(dcid, 2, make([]byte, 10))

	// Fixed bit cleared.
	bad := append([]byte(nil), dg...)
	bad[0] &^= 0x40
	if _, err := ParseShortHeader(bad, 3); !errors.Is(err, ErrFixedBit) {
		t.Fatalf("short fixed bit err = %v", err)
	}

	// Reserved bits set.
	bad = append([]byte(nil), dg...)
	bad[0] |= 0x0c
	if _, err := ParseShortHeader(bad, 3); !errors.Is(err, ErrReservedBits) {
		t.Fatalf("short reserved err = %v", err)
	}

	// Truncated packet number.
	if _, err := ParseShortHeader(dg[:1+3], 3); !errors.Is(err, ErrTruncated) {
		t.Fatalf("short trunc err = %v", err)
	}

	// Illegal CID length.
	if _, err := ParseShortHeader(dg, 21); !errors.Is(err, ErrConnectionIDLen) {
		t.Fatalf("short cid len err = %v", err)
	}

	// Long header fed into short parser.
	long := buildInitial(1200, []byte{1}, []byte{2}, nil, initialPayload(1, 5))
	if _, err := ParseShortHeader(long, 1); !errors.Is(err, ErrShortHeader) {
		t.Fatalf("long in short parser err = %v", err)
	}
}

func TestParsePacketDispatch(t *testing.T) {
	initial := buildInitial(1200, []byte{1, 2}, []byte{3}, nil, initialPayload(1, 8))
	h, err := ParsePacket(initial, 0)
	if err != nil || !h.Long || h.Type != PacketInitial {
		t.Fatalf("initial dispatch: %+v err=%v", h, err)
	}

	short := buildShort([]byte{1, 2}, 1, make([]byte, 6))
	h, err = ParsePacket(short, 2)
	if err != nil || h.Long || h.Type != PacketShortHeader {
		t.Fatalf("short dispatch: %+v err=%v", h, err)
	}

	vn := buildVN([]byte{1}, []byte{2}, Version1, Version2)
	h, err = ParsePacket(vn, 0)
	if err != nil || h.Type != PacketVersionNeg {
		t.Fatalf("VN dispatch: %+v err=%v", h, err)
	}
}
