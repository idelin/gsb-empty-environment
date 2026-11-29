package ikev2_test

import (
	"encoding/binary"
	"net"
	"sync"
	"testing"
	"time"

	"formal.local/w30-58556b4b3d/ikev2"
)

func transformBody(typ byte, id uint16, keyBits uint16) []byte {
	var attrs []byte
	if keyBits > 0 {
		var attr [4]byte
		binary.BigEndian.PutUint16(attr[0:2], 0x8000|14)
		binary.BigEndian.PutUint16(attr[2:4], keyBits)
		attrs = append(attrs, attr[:]...)
	}
	body := make([]byte, 8, 8+len(attrs))
	body[4] = typ
	binary.BigEndian.PutUint16(body[6:8], id)
	body = append(body, attrs...)
	body[2] = byte(len(body)) // Transform Length is one byte (RFC 7296 3.3.2)
	return body
}

func proposalBody(number uint8, protocol uint8, transforms ...[]byte) []byte {
	body := make([]byte, 8)
	body[4] = number
	body[5] = protocol
	body[6] = 0
	body[7] = byte(len(transforms))
	for i, tr := range transforms {
		// Transforms are concatenated substructures (not generic payloads);
		// byte 0 carries Next-Payload: 3 until the final transform (0).
		tr[0] = 3
		if i == len(transforms)-1 {
			tr[0] = 0
		}
		body = append(body, tr...)
	}
	binary.BigEndian.PutUint16(body[2:4], uint16(len(body)))
	return body
}

func saBody(proposals ...[]byte) []byte {
	body := []byte{0, 0, 0, 0}
	for i, prop := range proposals {
		// Proposals are concatenated substructures; byte 0 is 2 until the
		// final proposal (0).
		next := byte(2)
		if i == len(proposals)-1 {
			next = 0
		}
		prop[0] = next
		body = append(body, prop...)
	}
	return body
}

func strongTransforms() [][]byte {
	return [][]byte{
		transformBody(ikev2.TransformEncryption, ikev2.ENCR_AES_CBC, 128),
		transformBody(ikev2.TransformPRF, ikev2.PRF_HMAC_SHA2_256, 0),
		transformBody(ikev2.TransformInteg, ikev2.INTEG_HMAC_SHA2_256_128, 0),
		transformBody(ikev2.TransformDH, ikev2.DH_MODP_2048, 0),
		transformBody(ikev2.TransformESN, ikev2.ESNNoESN, 0),
	}
}

func buildInitRequest(initSPI [8]byte, id uint32, payloads []ikev2.Payload) []byte {
	h := ikev2.Header{
		InitiatorSPI: initSPI,
		Version:      ikev2.Version,
		ExchangeType: ikev2.ExchangeIKE_SA_INIT,
		Flags:        ikev2.FlagInitiator,
		MessageID:    id,
	}
	return ikev2.BuildMessage(h, payloads)
}

func initPayloads(sa []byte, nonce []byte) []ikev2.Payload {
	return []ikev2.Payload{
		{Type: ikev2.PayloadSA, Body: sa},
		{Type: ikev2.PayloadKE, Body: make([]byte, 128)},
		{Type: ikev2.PayloadNonce, Body: nonce},
	}
}

func retryPayloads(sa, nonce, cookieData []byte) []ikev2.Payload {
	payloads := []ikev2.Payload{{
		Type: ikev2.PayloadNotify,
		Body: ikev2.EncodeNotify(ikev2.NotifyCOOKIE, nil, cookieData),
	}}
	return append(payloads, initPayloads(sa, nonce)...)
}

func extractCookieData(t *testing.T, packet []byte) []byte {
	t.Helper()
	msg, err := ikev2.ParseMessage(packet)
	if err != nil {
		t.Fatalf("cookie challenge must parse: %v", err)
	}
	n, ok := msg.FindNotify(ikev2.NotifyCOOKIE)
	if !ok {
		t.Fatal("cookie challenge missing COOKIE notify")
	}
	return n.Data
}

func newTestEngine(t *testing.T, opts ...ikev2.Option) *ikev2.Engine {
	t.Helper()
	e, err := ikev2.NewEngine(opts...)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	return e
}

func spi(n byte) [8]byte {
	var s [8]byte
	s[7] = n
	return s
}

type controllableClock struct {
	mu  sync.Mutex
	now time.Time
}

func newClock(start time.Time) *controllableClock {
	return &controllableClock{now: start}
}

func (c *controllableClock) get() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *controllableClock) advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
}

var testNonce = []byte("client-nonce-0123456789-abcdefgh")

func strongSAPayload() []byte {
	return saBody(proposalBody(1, ikev2.ProtocolIKE, strongTransforms()...))
}

func firstContact(t *testing.T, e *ikev2.Engine, initSPI [8]byte, src net.IP) ([]byte, []byte) {
	t.Helper()
	req := buildInitRequest(initSPI, 0, initPayloads(strongSAPayload(), testNonce))
	res, err := e.HandlePacket(req, src)
	if err != nil {
		t.Fatalf("first contact: %v", err)
	}
	if !res.CookieChallenge {
		t.Fatal("expected cookie challenge")
	}
	return req, extractCookieData(t, res.Response)
}

func retryWithCookie(e *ikev2.Engine, initSPI [8]byte, src net.IP, nonce, cookieData []byte) (ikev2.HandleResult, error) {
	req := buildInitRequest(initSPI, 0, retryPayloads(strongSAPayload(), nonce, cookieData))
	return e.HandlePacket(req, src)
}

// retryWithIssuedCookie extracts the server-issued nonce embedded in the
// cookie and echoes it back inside the retry's Ni payload, as required by the
// stateless cookie exchange.
func retryWithIssuedCookie(t *testing.T, e *ikev2.Engine, initSPI [8]byte, src net.IP, cookieData []byte) (ikev2.HandleResult, error) {
	t.Helper()
	nonce, ok := ikev2.CookieNonce(cookieData)
	if !ok {
		t.Fatal("cannot extract cookie nonce")
	}
	return retryWithCookie(e, initSPI, src, nonce, cookieData)
}

func mustResponderSPI(t *testing.T, res ikev2.HandleResult) [8]byte {
	t.Helper()
	msg, err := ikev2.ParseMessage(res.Response)
	if err != nil {
		t.Fatalf("parse response: %v", err)
	}
	return msg.Header.ResponderSPI
}
