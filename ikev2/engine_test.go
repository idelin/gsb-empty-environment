package ikev2_test

import (
	"errors"
	"net"
	"testing"
	"time"

	"formal.local/w30-58556b4b3d/ikev2"
)

// Legal IKE_SA_INIT round trip: challenge -> cookie retry -> IKE_AUTH.
func TestIKE_SA_INIT_RoundTrip(t *testing.T) {
	e := newTestEngine(t)
	initiator := spi(1)
	src := net.ParseIP("198.51.100.7")

	req0 := buildInitRequest(initiator, 0, initPayloads(strongSAPayload(), testNonce))
	res0, err := e.HandlePacket(req0, src)
	if err != nil {
		t.Fatalf("first contact: %v", err)
	}
	if !res0.CookieChallenge {
		t.Fatal("expected cookie challenge")
	}
	if got := e.StateOf(initiator); got != ikev2.StateNone {
		t.Fatalf("state allocated during challenge: %v", got)
	}
	// Compact response must be strictly smaller than the request.
	if len(res0.Response) >= len(req0) {
		t.Fatalf("amplification not contained: challenge %d >= request %d",
			len(res0.Response), len(req0))
	}
	chMsg, err := ikev2.ParseMessage(res0.Response)
	if err != nil {
		t.Fatalf("challenge parse: %v", err)
	}
	if !chMsg.Header.IsResponse() || !chMsg.Header.IsInitiator() {
		t.Fatal("challenge must be a response with the I flag set")
	}
	var zeroSPI [8]byte
	if chMsg.Header.ResponderSPI != zeroSPI || chMsg.Header.MessageID != 0 {
		t.Fatal("challenge must keep zero responder SPI and echo message ID 0")
	}
	cookieData := extractCookieData(t, res0.Response)

	res, err := retryWithIssuedCookie(t, e, initiator, src, cookieData)
	if err != nil {
		t.Fatalf("retry with valid cookie failed: %v", err)
	}
	if res.CookieChallenge || res.State != ikev2.StateInit {
		t.Fatalf("expected StateInit, got challenge=%v state=%v",
			res.CookieChallenge, res.State)
	}
	reply, err := ikev2.ParseMessage(res.Response)
	if err != nil {
		t.Fatalf("init response parse: %v", err)
	}
	if reply.Header.ResponderSPI == zeroSPI {
		t.Fatal("success response must allocate a non-zero responder SPI")
	}

	auth := ikev2.BuildMessage(ikev2.Header{
		InitiatorSPI: initiator,
		ResponderSPI: reply.Header.ResponderSPI,
		Version:      ikev2.Version,
		ExchangeType: ikev2.ExchangeIKE_AUTH,
		Flags:        ikev2.FlagInitiator,
		MessageID:    1,
	}, []ikev2.Payload{{Type: ikev2.PayloadSk, Body: []byte("encrypted")}})
	res3, err := e.HandlePacket(auth, src)
	if err != nil {
		t.Fatalf("IKE_AUTH failed: %v", err)
	}
	if res3.State != ikev2.StateEstablished {
		t.Fatalf("expected established, got %v", res3.State)
	}
	if _, err := e.HandlePacket(auth, src); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("replayed IKE_AUTH: expected ErrReplay, got %v", err)
	}

	child := ikev2.BuildMessage(ikev2.Header{
		InitiatorSPI: initiator,
		ResponderSPI: reply.Header.ResponderSPI,
		Version:      ikev2.Version,
		ExchangeType: ikev2.ExchangeCREATE_CHILD_SA,
		Flags:        ikev2.FlagInitiator,
		MessageID:    2,
	}, nil)
	if _, err := e.HandlePacket(child, src); err != nil {
		t.Fatalf("CREATE_CHILD_SA failed: %v", err)
	}

	// Unknown initiator SPI on an authenticated exchange is rejected.
	unknown := ikev2.BuildMessage(ikev2.Header{
		InitiatorSPI: spi(77),
		ResponderSPI: reply.Header.ResponderSPI,
		Version:      ikev2.Version,
		ExchangeType: ikev2.ExchangeINFORMATIONAL,
		Flags:        ikev2.FlagInitiator,
		MessageID:    0,
	}, nil)
	if _, err := e.HandlePacket(unknown, net.ParseIP("198.51.100.8")); !errors.Is(err, ikev2.ErrNoIKE) {
		t.Fatalf("unknown SPI: expected ErrNoIKE, got %v", err)
	}
}

// Cookie rotation, forgery and cross-source/SPI/nonce reuse.
func TestCookie_RotationForgeryAndReuse(t *testing.T) {
	clock := newClock(time.Unix(1_700_000_000, 0))
	e := newTestEngine(t, ikev2.WithClock(clock.get), ikev2.WithCookieTTL(time.Minute))
	initiator := spi(2)
	src := net.ParseIP("203.0.113.9")

	_, cookieData := firstContact(t, e, initiator, src)
	if err := e.RotateCookieKeys(); err != nil {
		t.Fatalf("rotate: %v", err)
	}
	if _, err := retryWithIssuedCookie(t, e, initiator, src, cookieData); err != nil {
		t.Fatalf("cookie should survive one key rotation: %v", err)
	}

	initiator2 := spi(20)
	_, cookie2 := firstContact(t, e, initiator2, src)
	issuedNonce, ok := ikev2.CookieNonce(cookie2)
	if !ok {
		t.Fatal("cookie nonce")
	}

	forged := append([]byte(nil), cookie2...)
	// Flip the final HMAC byte: structural and binding checks all pass and
	// the forged MAC is what must be rejected.
	forged[len(forged)-1] ^= 0xff
	if _, err := retryWithCookie(e, initiator2, src, issuedNonce, forged); !errors.Is(err, ikev2.ErrCookieInvalid) {
		t.Fatalf("forged MAC: expected ErrCookieInvalid, got %v", err)
	}

	if _, err := retryWithCookie(e, initiator2, net.ParseIP("198.18.0.250"), issuedNonce, cookie2); !errors.Is(err, ikev2.ErrCookieSourceMismatch) {
		t.Fatalf("cross-source reuse: expected ErrCookieSourceMismatch, got %v", err)
	}

	if _, err := retryWithCookie(e, spi(99), src, issuedNonce, cookie2); !errors.Is(err, ikev2.ErrCookieSPIMismatch) {
		t.Fatalf("SPI rebinding: expected ErrCookieSPIMismatch, got %v", err)
	}

	otherNonce := []byte("different-nonce-aaaaaaaaaaaaaaaa")
	if _, err := retryWithCookie(e, initiator2, src, otherNonce, cookie2); !errors.Is(err, ikev2.ErrCookieNonceMismatch) {
		t.Fatalf("nonce mismatch: expected ErrCookieNonceMismatch, got %v", err)
	}
}

func TestCookie_Expiry(t *testing.T) {
	clock := newClock(time.Unix(1_700_000_000, 0))
	e := newTestEngine(t, ikev2.WithClock(clock.get), ikev2.WithCookieTTL(10*time.Second))
	initiator := spi(3)
	src := net.ParseIP("192.0.2.55")

	_, cookieData := firstContact(t, e, initiator, src)
	clock.advance(11 * time.Second)

	if _, err := retryWithIssuedCookie(t, e, initiator, src, cookieData); !errors.Is(err, ikev2.ErrCookieExpired) {
		t.Fatalf("expired cookie: expected ErrCookieExpired, got %v", err)
	}
}

func TestCookie_IKE_SA_INIT_RequiresZeroResponderSPI(t *testing.T) {
	e := newTestEngine(t)
	req := buildInitRequest(spi(7), 0, initPayloads(strongSAPayload(), testNonce))
	req[8] = 1
	if _, err := e.HandlePacket(req, net.ParseIP("198.51.100.1")); !errors.Is(err, ikev2.ErrResponderSPINonZero) {
		t.Fatalf("expected ErrResponderSPINonZero, got %v", err)
	}
}
