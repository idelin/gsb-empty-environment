package sqrl

import (
	"bytes"
	"crypto/ed25519"
	"strings"
	"testing"
	"time"
)

func TestTIFConstantsMatchWireValues(t *testing.T) {
	cases := map[TIF]uint16{
		TIFIDMatch:         0x01,
		TIFPreviousIDMatch: 0x02,
		TIFIPMatched:       0x04,
		TIFSQRLDisabled:    0x08,
		TIFCommandFailed:   0x40,
		TIFClientFailure:   0x80,
	}
	for flag, want := range cases {
		if uint16(flag) != want {
			t.Errorf("flag %v = 0x%02X, want 0x%02X", flag, uint16(flag), want)
		}
	}
}

func TestTIFBitmapCompositionAndEncoding(t *testing.T) {
	tif := TIFIDMatch | TIFIPMatched
	if !tif.Has(TIFIDMatch) || !tif.Has(TIFIPMatched) || tif.Has(TIFCommandFailed) {
		t.Fatalf("unexpected Has result for %s", tif)
	}
	if got := tif.Hex(); got != "0005" {
		t.Fatalf("Hex() = %q, want 0005", got)
	}

	combined := TIFIDMatch | TIFIPMatched | TIFSQRLDisabled | TIFCommandFailed
	if got := combined.Hex(); got != "004D" {
		t.Fatalf("combined Hex() = %q, want 004D", got)
	}
	parsed, err := ParseTIF("0x004d")
	if err != nil {
		t.Fatalf("ParseTIF: %v", err)
	}
	if parsed != combined {
		t.Fatalf("ParseTIF round trip = %s, want %s", parsed, combined)
	}
	if names := combined.Names(); len(names) != 4 {
		t.Fatalf("Names() = %v, want 4 flags", names)
	}

	if tif.With(TIFClientFailure).Without(TIFIPMatched) != TIFIDMatch|TIFClientFailure {
		t.Fatal("With/Without composition mismatch")
	}
	if _, err := ParseTIF("zzzz"); err == nil {
		t.Fatal("ParseTIF expected error for garbage")
	}
}

func TestSigningBytesAreRawConcatenation(t *testing.T) {
	client := "CLIENT_VALUE"
	server := "SERVER_VALUE"
	got := SigningBytes(client, server)
	if string(got) != client+server {
		t.Fatalf("SigningBytes = %q, want raw concatenation", got)
	}

	key := mustKey(t)
	sig := ed25519.Sign(key.priv, got)
	if !ed25519.Verify(key.pub, []byte(client+server), sig) {
		t.Fatal("signature over SigningBytes does not verify")
	}
	// A signature over re-serialized/decoded bytes must NOT validate against
	// the wire preimage, documenting the strict raw-byte binding.
	decodedPreimage := []byte("ver=1\ncmd=ident")
	otherSig := ed25519.Sign(key.priv, decodedPreimage)
	if ed25519.Verify(key.pub, got, otherSig) {
		t.Fatal("signature over a different preimage unexpectedly verified")
	}
}

func TestParseClientPayloadAllFieldsAndOptions(t *testing.T) {
	idk := mustKey(t)
	pidk := mustKey(t)
	suk := mustKey(t)
	vuk := mustKey(t)
	block := strings.Join([]string{
		"ver=1",
		"cmd=ident",
		"opt=cps,sqrlonly,hardlock,suk",
		"idk=" + keyTokenOf(idk.pub),
		"pidk=" + keyTokenOf(pidk.pub),
		"suk=" + sqrl64(suk.pub),
		"vuk=" + keyTokenOf(vuk.pub),
	}, "\r\n")
	encoded := sqrl64([]byte(block))

	payload, err := ParseClientPayload(encoded)
	if err != nil {
		t.Fatalf("ParseClientPayload: %v", err)
	}
	if payload.Version != "1" || payload.Command != CmdIdent {
		t.Fatalf("version/command = %q/%q", payload.Version, payload.Command)
	}
	if !payload.Options.CPS || !payload.Options.SQRLOnly || !payload.Options.HardLock || !payload.Options.SUK {
		t.Fatalf("options not parsed: %+v", payload.Options)
	}
	if !keysEqual(payload.IDK, idk.pub) || !keysEqual(payload.PIDK, pidk.pub) || !keysEqual(payload.VUK, vuk.pub) {
		t.Fatal("key fields mismatch")
	}
	if !bytes.Equal(payload.SUK, suk.pub) {
		t.Fatal("suk bytes mismatch")
	}

	// Ampersand-separated variant must also parse.
	amp := sqrl64([]byte("ver=1&cmd=query&opt=cps&idk=" + keyTokenOf(idk.pub)))
	p2, err := ParseClientPayload(amp)
	if err != nil {
		t.Fatalf("ampersand payload: %v", err)
	}
	if p2.Command != CmdQuery || !p2.Options.CPS {
		t.Fatalf("ampersand parse wrong: cmd=%s opts=%+v", p2.Command, p2.Options)
	}
}

func TestParseClientPayloadRejectsInvalid(t *testing.T) {
	idk := mustKey(t)
	validIDK := keyTokenOf(idk.pub)
	cases := []struct {
		name    string
		encoded string
		want    error
	}{
		{"not base64", "!!!not-base64!!!", ErrMalformedPayload},
		{"empty block", sqrl64(nil), ErrMalformedPayload},
		{"missing ver", sqrl64([]byte("cmd=ident\r\nidk=" + validIDK)), ErrMalformedPayload},
		{"bad version", sqrl64([]byte("ver=2\r\ncmd=ident\r\nidk=" + validIDK)), ErrBadVersion},
		{"unknown cmd", sqrl64([]byte("ver=1\r\ncmd=delete-everything\r\nidk=" + validIDK)), ErrUnknownCommand},
		{"missing idk", sqrl64([]byte("ver=1\r\ncmd=ident")), ErrInvalidKey},
		{"short idk", sqrl64([]byte("ver=1\r\ncmd=ident\r\nidk=" + sqrl64([]byte("too-short")))), ErrInvalidKey},
		{"malformed line", sqrl64([]byte("ver=1\r\nthis-line-has-no-separator")), ErrMalformedPayload},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := ParseClientPayload(tc.encoded)
			wantSentinel(t, err, tc.want)
		})
	}
}

func TestServerTicketRoundTripAndTIF(t *testing.T) {
	token := "nut-token-abc"
	encoded := EncodeServerTicket(token, TIFIDMatch|TIFIPMatched)
	ticket, err := ParseServerTicket(encoded)
	if err != nil {
		t.Fatalf("ParseServerTicket: %v", err)
	}
	if ticket.Nut != token {
		t.Fatalf("nut = %q, want %q", ticket.Nut, token)
	}
	if ticket.TIF != TIFIDMatch|TIFIPMatched {
		t.Fatalf("ticket TIF = %s", ticket.TIF)
	}
	if _, err := ParseServerTicket(sqrl64([]byte("ver=1\r\nfoo=bar"))); err == nil {
		t.Fatal("server ticket without nut must fail")
	}
	if _, err := ParseServerTicket("not base64!!"); err == nil {
		t.Fatal("garbage server ticket must fail")
	}
}

func TestNutTokenMACExpiryAndIP(t *testing.T) {
	secret := bytes.Repeat([]byte("server-secret-"), 4) // 56 bytes
	clock := newFakeClock()
	e := NewEngine(WithSecret(secret), WithNutTTL(time.Minute), WithClock(clock.now))

	ch1, err := e.MintChallenge(testIP)
	if err != nil {
		t.Fatalf("mint: %v", err)
	}
	ch2, err := e.MintChallenge(testIP)
	if err != nil {
		t.Fatalf("mint: %v", err)
	}
	if ch1.Nut.Token == ch2.Nut.Token {
		t.Fatal("nut tokens must be unique (256-bit entropy)")
	}
	if len(ch1.Nut.Nonce) != nutNonceSize {
		t.Fatalf("nonce size = %d", len(ch1.Nut.Nonce))
	}
	if !ch1.Nut.ExpiresAt.Equal(clock.t.Add(time.Minute)) {
		t.Fatalf("expiry = %v", ch1.Nut.ExpiresAt)
	}

	nonce, exp, ip, err := openNutToken(secret, ch1.Nut.Token)
	if err != nil {
		t.Fatalf("openNutToken: %v", err)
	}
	if !bytes.Equal(nonce, ch1.Nut.Nonce) || !exp.Equal(ch1.Nut.ExpiresAt) || ip != testIP {
		t.Fatal("token payload round trip mismatch")
	}

	// Tampering with the token body breaks the HMAC.
	tampered := mutateB64(ch1.Nut.Token)
	if _, _, _, err := openNutToken(secret, tampered); err == nil {
		t.Fatalf("tampered token err = %v, want ErrInvalidNut", err)
	}
	// A different server secret rejects the token (MAC boundary).
	if _, _, _, err := openNutToken(bytes.Repeat([]byte("wrong-secret!!"), 4), ch1.Nut.Token); err == nil {
		t.Fatalf("wrong secret err = %v, want ErrInvalidNut", err)
	}
}
