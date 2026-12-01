package wgverify_test

import (
	"encoding/binary"
	"net"
	"testing"
	"time"

	"formal.local/w02-a0d9cfa0d3"
)

// Deterministic fixtures shared by the test suite.

func testStaticPub() [32]byte {
	var pub [32]byte
	for i := range pub {
		pub[i] = byte(0x40 + i)
	}
	return pub
}

func testSource() wgverify.SourceEndpoint {
	return wgverify.SourceEndpoint{IP: net.ParseIP("203.0.113.42"), Port: 51820}
}

func testTime() time.Time { return time.Unix(1700000000, 123456789).UTC() }

func taiAt(t time.Time, add time.Duration) wgverify.TAI64N {
	return wgverify.TAI64NFromTime(t.Add(add))
}

// fakeClock is a mutable time source for salt-rotation and session-time tests.
type fakeClock struct{ now time.Time }

func newFakeClock(t time.Time) *fakeClock { return &fakeClock{now: t} }
func (c *fakeClock) Now() time.Time       { return c.now }
func (c *fakeClock) Advance(d time.Duration) {
	c.now = c.now.Add(d)
}

// Frame builders lay bytes out at the canonical WireGuard offsets implemented
// by the package parser.

func initiationBase() []byte {
	f := make([]byte, wgverify.InitiationSize)
	f[0] = byte(wgverify.FrameTypeInitiation) // reserved bytes 1..3 stay zero
	binary.LittleEndian.PutUint32(f[wgverify.InitiationSenderIndexOffset:], 0x11223344)
	for i := 0; i < wgverify.InitiationEphemeralSize; i++ {
		f[wgverify.InitiationEphemeralOffset+i] = byte(0x80 + i)
	}
	for i := 0; i < wgverify.InitiationEncStaticSize; i++ {
		f[wgverify.InitiationEncStaticOffset+i] = byte(i + 1)
	}
	for i := 0; i < wgverify.InitiationTimestampFieldSize; i++ {
		f[wgverify.InitiationTimestampOffset+i] = byte(0x50 + (i % 16))
	}
	return f
}

func putInitiationTAI(f []byte, ts wgverify.TAI64N) {
	encoded := wgverify.EncodeTAI64N(ts)
	copy(f[wgverify.InitiationTimestampOffset:wgverify.InitiationTimestampOffset+wgverify.TAI64NSize], encoded[:])
}

func sealInitiationMAC1(f []byte, pub []byte) {
	mac := wgverify.ComputeMAC1(f, pub)
	copy(f[wgverify.InitiationMAC1Offset:wgverify.InitiationMAC1Offset+wgverify.MACSize], mac[:])
}

func sealInitiationMAC2(f []byte, cookie []byte) {
	mac := wgverify.ComputeMAC2(f, cookie)
	copy(f[wgverify.InitiationMAC2Offset:wgverify.InitiationMAC2Offset+wgverify.MACSize], mac[:])
}

// sealedInitiation builds a fully laid-out Type 1 frame with a valid MAC1 and,
// when cookie is non-nil, a valid MAC2.
func sealedInitiation(t *testing.T, pub [32]byte, ts wgverify.TAI64N, cookie []byte) []byte {
	t.Helper()
	f := initiationBase()
	putInitiationTAI(f, ts)
	sealInitiationMAC1(f, pub[:])
	if cookie != nil {
		sealInitiationMAC2(f, cookie)
	}
	return f
}

func responseBase() []byte {
	f := make([]byte, wgverify.ResponseSize)
	f[0] = byte(wgverify.FrameTypeResponse)
	binary.LittleEndian.PutUint32(f[wgverify.ResponseSenderIndexOffset:], 0x22334455)
	binary.LittleEndian.PutUint32(f[wgverify.ResponseReceiverIndexOffset:], 0x11223344)
	for i := 0; i < wgverify.ResponseEphemeralSize; i++ {
		f[wgverify.ResponseEphemeralOffset+i] = byte(0xA0 + i)
	}
	for i := 0; i < wgverify.ResponseEncNothingSize; i++ {
		f[wgverify.ResponseEncNothingOffset+i] = byte(i + 7)
	}
	return f
}

func sealResponseMAC1(f []byte, pub []byte) {
	mac := wgverify.ComputeMAC1(f, pub)
	copy(f[wgverify.ResponseMAC1Offset:wgverify.ResponseMAC1Offset+wgverify.MACSize], mac[:])
}

func sealResponseMAC2(f []byte, cookie []byte) {
	mac := wgverify.ComputeMAC2(f, cookie)
	copy(f[wgverify.ResponseMAC2Offset:wgverify.ResponseMAC2Offset+wgverify.MACSize], mac[:])
}

func sealedResponse(t *testing.T, pub [32]byte, cookie []byte) []byte {
	t.Helper()
	f := responseBase()
	sealResponseMAC1(f, pub[:])
	if cookie != nil {
		sealResponseMAC2(f, cookie)
	}
	return f
}

func cookieReplyFrame(receiver uint32, nonce [wgverify.CookieNonceSize]byte, cookie [wgverify.CookieTokenSize]byte) []byte {
	f := make([]byte, wgverify.CookieReplySize)
	f[0] = byte(wgverify.FrameTypeCookieReply)
	binary.LittleEndian.PutUint32(f[wgverify.CookieReceiverIndexOffset:], receiver)
	copy(f[wgverify.CookieNonceOffset:wgverify.CookieNonceOffset+wgverify.CookieNonceSize], nonce[:])
	copy(f[wgverify.CookieTokenOffset:wgverify.CookieTokenOffset+wgverify.CookieTokenSize], cookie[:])
	return f
}

func transportFrame(receiver uint32, counter uint64, payload []byte) []byte {
	f := make([]byte, wgverify.TransportHeaderSize+len(payload))
	f[0] = byte(wgverify.FrameTypeTransport)
	binary.LittleEndian.PutUint32(f[wgverify.TransportReceiverIndexOffset:], receiver)
	binary.LittleEndian.PutUint64(f[wgverify.TransportCounterOffset:], counter)
	copy(f[wgverify.TransportCiphertextOffset:], payload)
	return f
}

// alignedPayload returns n bytes with n a multiple of 16 and a deterministic
// pattern (the ciphertext/tag slot of a Type 4 frame).
func alignedPayload(n int) []byte {
	if n%16 != 0 {
		panic("alignedPayload: n must be a multiple of 16")
	}
	p := make([]byte, n)
	for i := range p {
		p[i] = byte((i*13 + 3) & 0xff)
	}
	return p
}

func cloneBytes(in []byte) []byte {
	out := make([]byte, len(in))
	copy(out, in)
	return out
}
