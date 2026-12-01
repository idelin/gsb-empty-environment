package wgverify_test

import (
	"encoding/binary"
	"fmt"
	"net"
	"time"

	"formal.local/w02-a0d9cfa0d3"
)

// ExampleParseFrame strictly parses a Type 4 Transport Data frame.
func ExampleParseFrame() {
	payload := make([]byte, 16) // ciphertext block incl. the Poly1305 tag slot
	frame := make([]byte, wgverify.TransportHeaderSize+len(payload))
	frame[0] = byte(wgverify.FrameTypeTransport)
	binary.LittleEndian.PutUint32(frame[wgverify.TransportReceiverIndexOffset:], 0x01)
	binary.LittleEndian.PutUint64(frame[wgverify.TransportCounterOffset:], 42)

	pkt, err := wgverify.ParseFrame(frame)
	if err != nil {
		panic(err)
	}
	fmt.Printf("type=%d counter=%d ciphertext=%d\n",
		pkt.Type, pkt.Transport.Counter(), len(pkt.Transport.Ciphertext()))
	// Output: type=4 counter=42 ciphertext=16
}

// ExampleCounterWindow demonstrates the RFC 6479-style 2048-bit window.
func ExampleCounterWindow() {
	window := wgverify.NewCounterWindow()
	fmt.Println(window.Check(0) == nil, window.Check(1) == nil, window.Check(1) == nil)
	// Output: true true false
}

// ExampleGateway shows the end-to-end handshake verification facade.
func ExampleGateway() {
	var salt [32]byte
	start := time.Unix(1700000000, 0).UTC()
	authority := wgverify.NewCookieAuthority(
		wgverify.WithClock(func() time.Time { return start }),
		wgverify.WithInitialSalt(salt, start),
	)
	gateway := wgverify.NewGatewayWithAuthority(authority)

	var staticPub [32]byte
	for i := range staticPub {
		staticPub[i] = byte(i)
	}
	timestamp := wgverify.TAI64NFromTime(start)

	frame := make([]byte, wgverify.InitiationSize)
	frame[0] = byte(wgverify.FrameTypeInitiation)
	binary.LittleEndian.PutUint32(frame[wgverify.InitiationSenderIndexOffset:], 7)
	encodedTS := wgverify.EncodeTAI64N(timestamp)
	copy(frame[wgverify.InitiationTimestampOffset:], encodedTS[:])

	mac1 := wgverify.ComputeMAC1(frame, staticPub[:])
	copy(frame[wgverify.InitiationMAC1Offset:], mac1[:])

	source := wgverify.SourceEndpoint{IP: net.ParseIP("198.51.100.1"), Port: 12345}
	result := gateway.CheckHandshake(frame, "peer-1", staticPub[:], source, start)
	fmt.Println(result.Action)
	// Output: accept
}
