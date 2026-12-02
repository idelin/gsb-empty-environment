package rsocket

import (
	"bytes"
	"encoding/binary"
	"errors"
	"testing"
)

func TestSetupRoundTrip(t *testing.T) {
	orig := &SetupFrame{
		Lease:          true,
		VersionMajor:   1,
		VersionMinor:   0,
		KeepAliveMills: 30_000,
		MaxLifetime:    90_000,
		MetadataMIME:   "application/json",
		DataMIME:       "binary",
		Metadata:       []byte("setup-meta"),
		Data:           []byte("setup-data"),
	}
	got := roundTrip(t, orig).(*SetupFrame)
	if got.Lease != true || got.Resume != false {
		t.Fatalf("flags mismatch: lease=%v resume=%v", got.Lease, got.Resume)
	}
	if got.VersionMajor != 1 || got.VersionMinor != 0 {
		t.Fatalf("version: %d.%d", got.VersionMajor, got.VersionMinor)
	}
	if got.KeepAliveMills != 30_000 || got.MaxLifetime != 90_000 {
		t.Fatalf("timers: %d %d", got.KeepAliveMills, got.MaxLifetime)
	}
	if got.MetadataMIME != "application/json" || got.DataMIME != "binary" {
		t.Fatalf("mime: %q %q", got.MetadataMIME, got.DataMIME)
	}
	if string(got.Metadata) != "setup-meta" || string(got.Data) != "setup-data" {
		t.Fatalf("payload: %q %q", got.Metadata, got.Data)
	}
}

func TestSetupResumeRoundTrip(t *testing.T) {
	orig := &SetupFrame{
		Resume:       true,
		ResumeToken:  bytes.Repeat([]byte{0xAB}, 300),
		VersionMajor: 1,
		VersionMinor: 0,
	}
	got := roundTrip(t, orig).(*SetupFrame)
	if !got.Resume || len(got.ResumeToken) != 300 {
		t.Fatalf("resume/token: %v len=%d", got.Resume, len(got.ResumeToken))
	}
}

func TestConnectionFrameRoundTrips(t *testing.T) {
	lease := &LeaseFrame{TTLMillis: 5_000, Requests: 7, Metadata: []byte("lm")}
	lg := roundTrip(t, lease).(*LeaseFrame)
	if lg.TTLMillis != 5_000 || lg.Requests != 7 || string(lg.Metadata) != "lm" {
		t.Fatalf("lease mismatch: %+v", lg)
	}

	ka := &KeepaliveFrame{Respond: true, LastRcv: 4242, Data: []byte("ping")}
	kg := roundTrip(t, ka).(*KeepaliveFrame)
	if !kg.Respond || kg.LastRcv != 4242 || string(kg.Data) != "ping" {
		t.Fatalf("keepalive mismatch: %+v", kg)
	}
}

func TestInteractionFrameRoundTrips(t *testing.T) {
	rr := &RequestResponseFrame{StreamID: 3, Metadata: []byte("m"), Data: []byte("d")}
	rrg := roundTrip(t, rr).(*RequestResponseFrame)
	if rrg.StreamID != 3 || string(rrg.Metadata) != "m" || string(rrg.Data) != "d" {
		t.Fatalf("rr mismatch: %+v", rrg)
	}

	rs := &RequestStreamFrame{StreamID: 5, InitialN: 16, Data: []byte("q")}
	rsg := roundTrip(t, rs).(*RequestStreamFrame)
	if rsg.StreamID != 5 || rsg.InitialN != 16 || string(rsg.Data) != "q" {
		t.Fatalf("rs mismatch: %+v", rsg)
	}

	rc := &RequestChannelFrame{StreamID: 7, InitialN: 9, Complete: true, Data: []byte("c")}
	rcg := roundTrip(t, rc).(*RequestChannelFrame)
	if rcg.StreamID != 7 || rcg.InitialN != 9 || !rcg.Complete || string(rcg.Data) != "c" {
		t.Fatalf("rc mismatch: %+v", rcg)
	}

	rn := &RequestNFrame{StreamID: 5, N: 100}
	rng := roundTrip(t, rn).(*RequestNFrame)
	if rng.StreamID != 5 || rng.N != 100 {
		t.Fatalf("rn mismatch: %+v", rng)
	}

	cancel := &CancelFrame{StreamID: 5}
	if roundTrip(t, cancel).(*CancelFrame).StreamID != 5 {
		t.Fatal("cancel mismatch")
	}

	pf := &PayloadFrame{StreamID: 5, Complete: true, Metadata: []byte("pm"), Data: []byte("pd")}
	pfg := roundTrip(t, pf).(*PayloadFrame)
	if pfg.StreamID != 5 || !pfg.Complete || string(pfg.Metadata) != "pm" || string(pfg.Data) != "pd" {
		t.Fatalf("payload mismatch: %+v", pfg)
	}

	ef := &ErrorFrame{StreamID: 5, Code: ErrCodeApplicationError, Message: "boom"}
	efg := roundTrip(t, ef).(*ErrorFrame)
	if efg.StreamID != 5 || efg.Code != ErrCodeApplicationError || efg.Message != "boom" {
		t.Fatalf("error mismatch: %+v", efg)
	}
	if efg.Error() == "" {
		t.Fatal("error string empty")
	}
}

func TestFrameHeaderWireLayout(t *testing.T) {
	wire, err := EncodeFrame(&PayloadFrame{StreamID: 0x12345678, Complete: true})
	if err != nil {
		t.Fatal(err)
	}
	if binary.BigEndian.Uint32(wire[0:4]) != 0x12345678 {
		t.Fatalf("stream id wire: %x", wire[0:4])
	}
	tf := binary.BigEndian.Uint16(wire[4:6])
	if tf != (uint16(TypePayload)<<10)|FlagComplete {
		t.Fatalf("type/flags wire: %x", tf)
	}

	// Reserved high bit must never be emitted.
	wire[0] |= 0x80
	if _, _, err := DecodeFrame(wire); !errors.Is(err, ErrReservedBitSet) {
		t.Fatalf("reserved bit must be rejected: %v", err)
	}
}

func TestDecodeFailures(t *testing.T) {
	if _, _, err := DecodeFrame(nil); !errors.Is(err, ErrShortFrame) {
		t.Fatalf("short: %v", err)
	}
	bad := make([]byte, 6)
	binary.BigEndian.PutUint16(bad[4:6], uint16(TypeResume)<<10)
	if _, _, err := DecodeFrame(bad); !errors.Is(err, ErrUnknownFrameType) {
		t.Fatalf("unknown type: %v", err)
	}
	zero := &RequestResponseFrame{}
	wire, _ := EncodeFrame(zero)
	if _, _, err := DecodeFrame(wire); !errors.Is(err, ErrZeroStreamID) {
		t.Fatalf("zero stream: %v", err)
	}
}

func TestRErrorInterface(t *testing.T) {
	e := &RError{StreamID: 7, Code: ErrCodeCanceled, Message: "canceled"}
	var err error = e
	if err.Error() == "" {
		t.Fatal("expected non empty error string")
	}
	if e.Code != ErrCodeCanceled {
		t.Fatal("error code mismatch")
	}
}

func TestLeaseMetadataWithoutLengthPrefix(t *testing.T) {
	frame := &LeaseFrame{TTLMillis: 100, Requests: 2, Metadata: []byte("raw")}
	got := roundTrip(t, frame).(*LeaseFrame)
	if string(got.Metadata) != "raw" || got.TTLMillis != 100 || got.Requests != 2 {
		t.Fatalf("lease metadata mismatch: %+v", got)
	}
}

func roundTrip(t *testing.T, f Frame) Frame {
	t.Helper()
	wire, err := EncodeFrame(f)
	if err != nil {
		t.Fatalf("encode: %v", err)
	}
	got, h, err := DecodeFrame(wire)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if h.Type != f.frameType() {
		t.Fatalf("header type: got %d want %d", h.Type, f.frameType())
	}
	return got
}
