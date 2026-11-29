package ikev2_test

import (
	"encoding/binary"
	"errors"
	"net"
	"testing"

	"formal.local/w30-58556b4b3d/ikev2"
)

// Critical unknown payload must be rejected; non-critical unknown must pass.
func TestCriticalUnknownPayload(t *testing.T) {
	initSPI := spi(4)
	body := strongSAPayload()

	critical := buildInitRequest(initSPI, 0, append(
		initPayloads(body, testNonce),
		ikev2.Payload{Type: 200, Flags: ikev2.PayloadCritical, Body: []byte("x")},
	))
	if _, err := ikev2.ParseMessage(critical); !errors.Is(err, ikev2.ErrCriticalUnknown) {
		t.Fatalf("critical unknown: expected ErrCriticalUnknown, got %v", err)
	}

	harmless := buildInitRequest(initSPI, 0, append(
		initPayloads(body, testNonce),
		ikev2.Payload{Type: 200, Body: []byte("x")},
	))
	msg, err := ikev2.ParseMessage(harmless)
	if err != nil {
		t.Fatalf("non-critical unknown payload should parse: %v", err)
	}
	if len(msg.Payloads) != 4 {
		t.Fatalf("expected 4 payloads, got %d", len(msg.Payloads))
	}
}

// Length overrun, underrun, bad version, empty input and smuggled tail bytes.
func TestLengthAndTrailingByteAttacks(t *testing.T) {
	initSPI := spi(6)
	packet := buildInitRequest(initSPI, 0, initPayloads(strongSAPayload(), testNonce))

	t.Run("empty input", func(t *testing.T) {
		if _, err := ikev2.ParseMessage(nil); !errors.Is(err, ikev2.ErrEmptyMessage) {
			t.Fatalf("expected ErrEmptyMessage, got %v", err)
		}
		if _, err := ikev2.ParseMessage([]byte{}); !errors.Is(err, ikev2.ErrEmptyMessage) {
			t.Fatalf("expected ErrEmptyMessage, got %v", err)
		}
	})

	t.Run("header too short", func(t *testing.T) {
		if _, err := ikev2.ParseMessage(packet[:20]); !errors.Is(err, ikev2.ErrHeaderTooShort) {
			t.Fatalf("expected ErrHeaderTooShort, got %v", err)
		}
	})

	t.Run("bad version", func(t *testing.T) {
		bad := append([]byte(nil), packet...)
		bad[17] = 0x10 // major version 1
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrBadVersion) {
			t.Fatalf("expected ErrBadVersion, got %v", err)
		}
	})

	t.Run("declared length exceeds datagram", func(t *testing.T) {
		bad := append([]byte(nil), packet...)
		binary.BigEndian.PutUint32(bad[24:28], uint32(len(packet)+4))
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrLengthMismatch) {
			t.Fatalf("expected ErrLengthMismatch, got %v", err)
		}
	})

	t.Run("declared length below header size", func(t *testing.T) {
		bad := append([]byte(nil), packet...)
		bad[27] = 10
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrLengthMismatch) {
			t.Fatalf("expected ErrLengthMismatch, got %v", err)
		}
	})

	t.Run("smuggled trailing bytes", func(t *testing.T) {
		bad := append(packet, 0xAA, 0xBB, 0xCC)
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrLengthMismatch) {
			t.Fatalf("expected ErrLengthMismatch, got %v", err)
		}
		// Even when the header is rewritten to claim the full size, the
		// payload chain ends early and the tail must be flagged.
		bad[24] = 0
		bad[25] = 0
		bad[26] = byte(len(bad) >> 8)
		bad[27] = byte(len(bad))
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrTrailingBytes) {
			t.Fatalf("expected ErrTrailingBytes, got %v", err)
		}
	})

	t.Run("truncated payload body", func(t *testing.T) {
		bad := append([]byte(nil), packet...)
		// First payload begins at offset 28; inflate its length field.
		bad[30] += 1
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrPayloadTruncated) {
			t.Fatalf("expected ErrPayloadTruncated, got %v", err)
		}
	})

	t.Run("zero-length generic payload", func(t *testing.T) {
		bad := append([]byte(nil), packet...)
		bad[30] = 0
		bad[31] = 0
		if _, err := ikev2.ParseMessage(bad); !errors.Is(err, ikev2.ErrPayloadTruncated) {
			t.Fatalf("expected ErrPayloadTruncated, got %v", err)
		}
	})

	t.Run("engine rejects malformed datagram identically", func(t *testing.T) {
		e := newTestEngine(t)
		if _, err := e.HandlePacket(append(packet, 0x01), net.ParseIP("198.51.100.2")); !errors.Is(err, ikev2.ErrLengthMismatch) {
			t.Fatalf("engine expected ErrLengthMismatch, got %v", err)
		}
	})
}

// Header field accessors and notify round trip.
func TestHeaderAndNotifyAccessors(t *testing.T) {
	h := ikev2.Header{Flags: ikev2.FlagResponse | ikev2.FlagInitiator}
	if !h.IsResponse() || !h.IsInitiator() {
		t.Fatal("flag accessors broken")
	}
	body := ikev2.EncodeNotify(ikev2.NotifyCOOKIE, []byte{1, 2, 3}, []byte("data"))
	n, err := ikev2.ParseNotify(body)
	if err != nil {
		t.Fatalf("notify parse: %v", err)
	}
	if n.Type != ikev2.NotifyCOOKIE || len(n.SPI) != 3 || string(n.Data) != "data" {
		t.Fatalf("notify round trip mismatch: %+v", n)
	}
	if _, err := ikev2.ParseNotify([]byte{0, 1}); !errors.Is(err, ikev2.ErrPayloadTruncated) {
		t.Fatalf("short notify: expected ErrPayloadTruncated, got %v", err)
	}
}
