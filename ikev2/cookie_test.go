package ikev2_test

import (
	"errors"
	"net"
	"testing"
	"time"

	"formal.local/w30-58556b4b3d/ikev2"
)

func TestStatelessCookie_DirectAPI(t *testing.T) {
	c, err := ikev2.NewStatelessCookie(5 * time.Second)
	if err != nil {
		t.Fatalf("new cookie: %v", err)
	}
	var initSPI [8]byte
	initSPI[0] = 0xab
	src := net.ParseIP("10.1.2.3")

	data, err := c.Issue(initSPI, src)
	if err != nil {
		t.Fatalf("issue: %v", err)
	}
	if err := c.Verify(initSPI, src, nil, data); err != nil {
		t.Fatalf("verify without nonce binding should pass: %v", err)
	}

	// IPv4 and IPv4-in-16 representations must compare equal.
	v4Mapped := net.IPv4(10, 1, 2, 3)
	if err := c.Verify(initSPI, v4Mapped, nil, data); err != nil {
		t.Fatalf("IPv4 mapped comparison failed: %v", err)
	}

	if err := c.Verify(initSPI, net.ParseIP("10.1.2.4"), nil, data); !errors.Is(err, ikev2.ErrCookieSourceMismatch) {
		t.Fatalf("expected source mismatch, got %v", err)
	}
	if err := c.Verify(initSPI, src, nil, data[:len(data)-1]); !errors.Is(err, ikev2.ErrCookieInvalid) {
		t.Fatalf("truncated cookie should be invalid, got %v", err)
	}
	if err := c.Verify(initSPI, src, nil, append(data, 0)); !errors.Is(err, ikev2.ErrCookieInvalid) {
		t.Fatalf("oversized cookie should be invalid, got %v", err)
	}

	// Rotation: old key still accepted once, then invalidated after second.
	if err := c.Rotate(); err != nil {
		t.Fatalf("rotate: %v", err)
	}
	if err := c.Verify(initSPI, src, nil, data); err != nil {
		t.Fatalf("cookie valid after one rotation: %v", err)
	}
	if err := c.Rotate(); err != nil {
		t.Fatalf("rotate: %v", err)
	}
	if err := c.Verify(initSPI, src, nil, data); !errors.Is(err, ikev2.ErrCookieInvalid) {
		t.Fatalf("cookie after two rotations must fail, got %v", err)
	}

	// Embedded nonce is extractable and 16 bytes.
	nonce, ok := ikev2.CookieNonce(data)
	if !ok || len(nonce) != 16 {
		t.Fatalf("cookie nonce extraction failed: ok=%v len=%d", ok, len(nonce))
	}
}

func TestEngine_RejectsResponseAndBadExchange(t *testing.T) {
	e := newTestEngine(t)
	src := net.ParseIP("198.51.100.30")

	// Inbound datagram with R flag set is not a request.
	resp := buildInitRequest(spi(11), 0, initPayloads(strongSAPayload(), testNonce))
	resp[19] |= ikev2.FlagResponse
	if _, err := e.HandlePacket(resp, src); !errors.Is(err, ikev2.ErrUnexpectedResponse) {
		t.Fatalf("expected ErrUnexpectedResponse, got %v", err)
	}

	// Unknown exchange type.
	bad := buildInitRequest(spi(12), 0, initPayloads(strongSAPayload(), testNonce))
	bad[18] = 99
	if _, err := e.HandlePacket(bad, src); !errors.Is(err, ikev2.ErrBadExchange) {
		t.Fatalf("expected ErrBadExchange, got %v", err)
	}

	// Missing I flag.
	noI := buildInitRequest(spi(13), 0, initPayloads(strongSAPayload(), testNonce))
	noI[19] = 0
	if _, err := e.HandlePacket(noI, src); !errors.Is(err, ikev2.ErrBadFlags) {
		t.Fatalf("expected ErrBadFlags, got %v", err)
	}

	// Authenticated exchange without an SA must fail.
	later := ikev2.BuildMessage(ikev2.Header{
		InitiatorSPI: spi(14),
		ResponderSPI: spi(15),
		Version:      ikev2.Version,
		ExchangeType: ikev2.ExchangeINFORMATIONAL,
		Flags:        ikev2.FlagInitiator,
		MessageID:    0,
	}, nil)
	if _, err := e.HandlePacket(later, src); !errors.Is(err, ikev2.ErrNoIKE) {
		t.Fatalf("expected ErrNoIKE, got %v", err)
	}
}
