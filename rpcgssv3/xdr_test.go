package rpcgssv3_test

import (
	"bytes"
	"errors"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

func TestXDRRoundTripAndPadding(t *testing.T) {
	enc := rpc.NewEncoder()
	enc.U32(0x11223344)
	enc.U64(0xaabbccddeeff0011)
	enc.Bool(true)
	enc.Opaque([]byte("abc"))     // length 3 -> one pad byte (zero)
	enc.String("hello-world")     // length 11 -> one pad byte
	enc.Opaque([]byte("aligned")) // length 7 -> one pad byte
	encoded := enc.Bytes()

	d := rpc.NewDecoder(encoded)
	if v, err := d.U32(); err != nil || v != 0x11223344 {
		t.Fatalf("U32 = %d, %v", v, err)
	}
	if v, err := d.U64(); err != nil || v != 0xaabbccddeeff0011 {
		t.Fatalf("U64 = %x, %v", v, err)
	}
	if v, err := d.Bool(); err != nil || !v {
		t.Fatalf("Bool = %v, %v", v, err)
	}
	if b, err := d.Opaque(64); err != nil || string(b) != "abc" {
		t.Fatalf("opaque abc = %q, %v", b, err)
	}
	if s, err := d.String(64); err != nil || s != "hello-world" {
		t.Fatalf("string = %q, %v", s, err)
	}
	if b, err := d.Opaque(64); err != nil || string(b) != "aligned" {
		t.Fatalf("opaque aligned = %q, %v", b, err)
	}
	if d.Remaining() != 0 {
		t.Fatalf("remaining bytes: %d", d.Remaining())
	}
}

func TestXDRNonZeroPaddingRejected(t *testing.T) {
	// u32 length=5, 5 data bytes, 3 alignment padding bytes all 0xAA.
	bad := []byte{
		0x00, 0x00, 0x00, 0x05,
		'h', 'e', 'l', 'l', 'o',
		0xAA, 0xAA, 0xAA,
	}
	d := rpc.NewDecoder(bad)
	if _, err := d.Opaque(64); !isErr(err, rpc.ErrNonZeroPadding) {
		t.Fatalf("expected ErrNonZeroPadding, got %v", err)
	}

	// Same payload with zero padding decodes fine.
	good := []byte{
		0x00, 0x00, 0x00, 0x05,
		'h', 'e', 'l', 'l', 'o',
		0x00, 0x00, 0x00,
	}
	d2 := rpc.NewDecoder(good)
	b, err := d2.Opaque(64)
	if err != nil {
		t.Fatalf("zero padding should be accepted: %v", err)
	}
	if string(b) != "hello" {
		t.Fatalf("unexpected data %q", b)
	}
}

func TestXDRBoundsAndLimits(t *testing.T) {
	d := rpc.NewDecoder([]byte{0, 0, 0})
	if _, err := d.U32(); !isErr(err, rpc.ErrShortMessage) {
		t.Fatalf("expected ErrShortMessage, got %v", err)
	}

	tooLong := rpc.NewEncoder().Opaque(bytes.Repeat([]byte("x"), 10)).Bytes()
	if _, err := rpc.NewDecoder(tooLong).Opaque(4); !isErr(err, rpc.ErrFieldTooLong) {
		t.Fatalf("expected ErrFieldTooLong, got %v", err)
	}

	if _, err := rpc.DecodePrivilegeIDs([]byte{1, 2, 3}); !isErr(err, rpc.ErrInvalidPrivilegeSet) {
		t.Fatalf("expected ErrInvalidPrivilegeSet, got %v", err)
	}
	ids, err := rpc.DecodePrivilegeIDs(rpc.EncodePrivilegeIDs([]uint32{1, 2, 7}))
	if err != nil || len(ids) != 3 || ids[2] != 7 {
		t.Fatalf("privilege round-trip failed: %v %v", ids, err)
	}
}

func isErr(err, target error) bool { return errors.Is(err, target) }
