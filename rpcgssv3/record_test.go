package rpcgssv3_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"testing"

	rpc "formal.local/w03-fa9eb52e2f/rpcgssv3"
)

func TestRecordMultiFragmentReassembly(t *testing.T) {
	// A realistic RPC-ish payload larger than any single test chunk.
	record := bytes.Repeat([]byte("RPCSEC-GSSv3-record-payload-0123456789"), 64)

	// 1) Frame with tiny chunks and reassemble via streaming ReadRecord.
	framed := rpc.FrameRecord(record, 7)
	if len(framed) <= len(record) {
		t.Fatal("framed stream should include fragment headers")
	}
	got, err := rpc.ReadRecord(bytes.NewReader(framed), rpc.FramePolicy{MaxMessageBytes: 1 << 20})
	if err != nil {
		t.Fatalf("ReadRecord: %v", err)
	}
	if !bytes.Equal(got, record) {
		t.Fatalf("stream reassembly mismatch: got %d bytes want %d", len(got), len(record))
	}

	// 2) Stateful assembler fed header/payload pairs parsed from the stream.
	assembler := rpc.NewRecordAssembler(rpc.FramePolicy{MaxMessageBytes: 1 << 20})
	stream := bytes.NewReader(framed)
	var reassembled []byte
	for {
		var headerBytes [4]byte
		if _, err := io.ReadFull(stream, headerBytes[:]); err != nil {
			if errors.Is(err, io.EOF) {
				break
			}
			t.Fatalf("read header: %v", err)
		}
		header := uint32(headerBytes[0])<<24 | uint32(headerBytes[1])<<16 |
			uint32(headerBytes[2])<<8 | uint32(headerBytes[3])
		last, length := rpc.SplitFragmentHeader(header)
		payload := make([]byte, length)
		if _, err := io.ReadFull(stream, payload); err != nil {
			t.Fatalf("read fragment payload: %v", err)
		}
		rec, err := assembler.Feed(header, payload)
		if err != nil {
			t.Fatalf("Feed fragment (last=%v len=%d): %v", last, length, err)
		}
		if rec != nil {
			reassembled = rec
			break
		}
	}
	if !bytes.Equal(reassembled, record) {
		t.Fatalf("stateful reassembly mismatch: got %d want %d", len(reassembled), len(record))
	}

	// 3) Explicit three-fragment Feed sequence with mixed sizes.
	a := rpc.NewRecordAssembler(rpc.FramePolicy{})
	parts := [][]byte{[]byte("aaa"), []byte("bbbb"), []byte("cc")}
	var final []byte
	for i, part := range parts {
		last := i == len(parts)-1
		var header uint32 = uint32(len(part))
		if last {
			header |= rpc.RecordLastFlag
		}
		rec, err := a.Feed(header, part)
		if err != nil {
			t.Fatalf("Feed[%d]: %v", i, err)
		}
		if last {
			final = rec
		} else if rec != nil {
			t.Fatalf("non-last fragment returned record early")
		}
	}
	if string(final) != "aaabbbbcc" {
		t.Fatalf("three-fragment reassembly = %q", final)
	}
}

func TestRecordZeroLengthNonLastFragmentRejected(t *testing.T) {
	// Header 0x00000000: not-last, length 0 -> slow exhaustion attack.
	_, err := rpc.ReadRecord(bytes.NewReader([]byte{0x00, 0x00, 0x00, 0x00}), rpc.FramePolicy{})
	requireErrIs(t, err, rpc.ErrZeroLengthFragment)

	a := rpc.NewRecordAssembler(rpc.FramePolicy{})
	if _, err := a.Feed(0x00000000, nil); !errors.Is(err, rpc.ErrZeroLengthFragment) {
		t.Fatalf("Feed zero non-last: expected ErrZeroLengthFragment, got %v", err)
	}

	// A zero-length LAST fragment is framing-valid but yields an empty record
	// that the RPC decoder must reject as truncated.
	rec, err := a.Feed(rpc.RecordLastFlag, nil)
	if err != nil {
		t.Fatalf("zero last fragment should assemble: %v", err)
	}
	if len(rec) != 0 {
		t.Fatalf("expected empty record, got %d bytes", len(rec))
	}
	if _, err := rpc.ParseCall(rec); !errors.Is(err, rpc.ErrShortMessage) {
		t.Fatalf("empty record ParseCall: expected ErrShortMessage, got %v", err)
	}
}

func TestRecordLengthPolicies(t *testing.T) {
	record := bytes.Repeat([]byte("z"), 128)
	framed := rpc.FrameRecord(record, 16)

	// Total message cap.
	_, err := rpc.ReadRecord(bytes.NewReader(framed), rpc.FramePolicy{MaxMessageBytes: 64})
	requireErrIs(t, err, rpc.ErrMessageTooLarge)

	// Per-fragment cap (header declares a huge length before payload read).
	bigHeader := []byte{0x7f, 0xff, 0xff, 0xff} // not last, length=0x7fffffff
	_, err = rpc.ReadRecord(bytes.NewReader(append(bigHeader, []byte("x")...)),
		rpc.FramePolicy{MaxMessageBytes: 1 << 20, MaxFragmentBytes: 1024})
	requireErrIs(t, err, rpc.ErrFragmentTooLarge)

	// Feed length mismatch.
	a := rpc.NewRecordAssembler(rpc.FramePolicy{})
	_, err = a.Feed(10, []byte("short"))
	requireErrIs(t, err, rpc.ErrFragmentLengthMismatch)

	// Within policy everything reassembles.
	got, err := rpc.ReadRecord(bytes.NewReader(framed), rpc.FramePolicy{MaxMessageBytes: 4096})
	if err != nil || !bytes.Equal(got, record) {
		t.Fatalf("policy-compliant reassembly failed: %v len=%d", err, len(got))
	}
}

func TestRecordCleanEOF(t *testing.T) {
	_, err := rpc.ReadRecord(bytes.NewReader(nil), rpc.FramePolicy{})
	if !errors.Is(err, io.EOF) {
		t.Fatalf("empty stream should yield io.EOF, got %v", err)
	}
}

func TestNonZeroXDRPaddingInRPCFrameRejected(t *testing.T) {
	// Build a valid RPC call whose credential handle opaque has length 1 and
	// three non-zero padding bytes (0xAA), then wrap it in Record Marking.
	var raw bytes.Buffer
	raw.Write([]byte{0, 0, 0, 1}) // xid
	raw.Write([]byte{0, 0, 0, 0}) // mtype CALL
	raw.Write([]byte{0, 0, 0, 2}) // rpcvers
	raw.Write([]byte{0, 1, 0, 3}) // prog
	raw.Write([]byte{0, 0, 0, 4}) // vers
	raw.Write([]byte{0, 0, 0, 0}) // proc
	raw.Write([]byte{0, 0, 0, 6}) // cred flavor RPCSEC_GSS

	cred := bytes.Buffer{}
	cred.Write([]byte{0, 0, 0, 3}) // version 3
	cred.Write([]byte{0, 0, 0, 0}) // gss_proc DATA
	cred.Write([]byte{0, 0, 0, 1}) // seq
	cred.Write([]byte{0, 0, 0, 2}) // service INTEGRITY
	cred.Write([]byte{0, 0, 0, 1}) // handle length 1
	cred.WriteByte('H')
	cred.Write([]byte{0xAA, 0xAA, 0xAA}) // NON-ZERO XDR padding

	var credLen [4]byte
	binary.BigEndian.PutUint32(credLen[:], uint32(cred.Len()))
	raw.Write(credLen[:])
	raw.Write(cred.Bytes())
	raw.Write([]byte{0, 0, 0, 6}) // verf flavor
	raw.Write([]byte{0, 0, 0, 0}) // empty verifier opaque

	framed := rpc.FrameRecord(raw.Bytes(), 32)
	record, err := rpc.ReadRecord(bytes.NewReader(framed), rpc.FramePolicy{MaxMessageBytes: 1 << 20})
	if err != nil {
		t.Fatalf("read framed malformed-padding record: %v", err)
	}
	if _, err := rpc.ParseCall(record); !errors.Is(err, rpc.ErrNonZeroPadding) {
		t.Fatalf("expected ErrNonZeroPadding from ParseCall, got %v", err)
	}

	// End-to-end verifier must reject the malformed frame the same way.
	h := newHarness(t, rpc.DefaultPolicy())
	_, err = h.ver.VerifyRecord(record)
	requireErrIs(t, err, rpc.ErrNonZeroPadding)
}

func TestVerifierRecordSizeCap(t *testing.T) {
	policy := rpc.DefaultPolicy()
	policy.MaxRecordBytes = 64
	h := newHarness(t, policy)
	oversized := buildRecord(dataSpec([]byte("cap-handle"), 1, rpc.ServiceIntegrity,
		bytes.Repeat([]byte("x"), 256)))
	_, err := h.ver.VerifyRecord(oversized)
	requireErrIs(t, err, rpc.ErrMessageTooLarge)
}

func TestCreateArgsTotalLengthCap(t *testing.T) {
	body := encodeCreateArgs([]byte("parent"), testCB, rpc.ServicePrivacy,
		encLabelAssertion(1, bytes.Repeat([]byte("L"), 128)))
	limits := rpc.DefaultLimits()
	limits.MaxCreateArgsBytes = 32
	_, err := rpc.ParseCreateRequest(body, limits)
	requireErrIs(t, err, rpc.ErrFieldTooLong)
}
