package paseto

import (
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"strings"
	"testing"
)

func newTestKeyPair(t *testing.T) (ed25519.PublicKey, ed25519.PrivateKey) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return pub, priv
}

func TestV4PublicRoundTrip(t *testing.T) {
	pub, priv := newTestKeyPair(t)
	message := []byte(`{"sub":"alice","action":"login"}`)

	token, err := Sign(priv, message, nil)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(token, headerPublic) {
		t.Fatalf("missing %s prefix: %s", headerPublic, token)
	}
	if len(strings.Split(token, ".")) != 3 {
		t.Fatalf("expected 3 segments, got %d", len(strings.Split(token, ".")))
	}

	got, err := Verify(pub, token, nil)
	if err != nil {
		t.Fatalf("verify failed: %v", err)
	}
	if string(got) != string(message) {
		t.Fatalf("message mismatch\ngot:  %s\nwant: %s", got, message)
	}
}

func TestV4PublicFooterAndImplicit(t *testing.T) {
	pub, priv := newTestKeyPair(t)
	message := []byte("hello-paseto")
	footer := []byte(`{"kid":"test-key","env":"prod"}`)
	implicit := []byte("tenant-42|tls-exporter-channel-binding")

	opts := &Options{Footer: footer, ImplicitAssertion: implicit}
	token, err := Sign(priv, message, opts)
	if err != nil {
		t.Fatal(err)
	}
	if len(strings.Split(token, ".")) != 4 {
		t.Fatal("footer token must have 4 segments")
	}

	// Correct context verifies.
	got, err := Verify(pub, token, opts)
	if err != nil {
		t.Fatalf("verify with context failed: %v", err)
	}
	if string(got) != string(message) {
		t.Fatal("message mismatch")
	}

	// Tampered footer fails verification.
	tamperedFooter := strings.Replace(token, "prod", "stag", 1)
	if _, err := Verify(pub, tamperedFooter, &Options{Footer: []byte(`{"kid":"test-key","env":"stag"}`), ImplicitAssertion: implicit}); err == nil {
		t.Fatal("tampered footer unexpectedly verified")
	}

	// Wrong implicit assertion (cross-environment replay) must fail.
	if _, err := Verify(pub, token, &Options{Footer: footer, ImplicitAssertion: []byte("tenant-99")}); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("expected ErrInvalidSignature for wrong implicit assertion, got %v", err)
	}

	// Missing implicit assertion where one was bound must fail.
	if _, err := Verify(pub, token, &Options{Footer: footer}); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("expected ErrInvalidSignature for missing implicit assertion, got %v", err)
	}
}

// TestV4PublicIndependentSignature recomputes the Ed25519 signature over the
// exact PASETO PAE input, proving the header/footer/implicit binding.
func TestV4PublicIndependentSignature(t *testing.T) {
	pub, priv := newTestKeyPair(t)
	message := []byte("independence-check")
	footer := []byte("foot")
	implicit := []byte("implicit")
	token, err := Sign(priv, message, &Options{Footer: footer, ImplicitAssertion: implicit})
	if err != nil {
		t.Fatal(err)
	}

	parsed, err := parseToken(token)
	if err != nil {
		t.Fatal(err)
	}
	if len(parsed.payload) < ed25519.SignatureSize {
		t.Fatal("payload too short for signature")
	}
	sig := parsed.payload[len(parsed.payload)-ed25519.SignatureSize:]
	m2 := PAE([][]byte{[]byte(headerPublic), message, footer, implicit})
	if !ed25519.Verify(pub, m2, sig) {
		t.Fatal("signature does not verify over the independently built PAE input")
	}

	// A forged PAE (different piece count) must not verify.
	forged := PAE([][]byte{[]byte(headerPublic), message, footer})
	if ed25519.Verify(pub, forged, sig) {
		t.Fatal("signature verified over a truncated PAE input")
	}
}

func TestV4PublicWrongKeyFails(t *testing.T) {
	_, priv := newTestKeyPair(t)
	otherPub, _ := newTestKeyPair(t)
	token, err := Sign(priv, []byte("secret"), nil)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Verify(otherPub, token, nil); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("expected ErrInvalidSignature with foreign key, got %v", err)
	}
}

func TestV4PublicMalformedPayload(t *testing.T) {
	pub, _ := newTestKeyPair(t)
	cases := []string{
		"v4.public.",                // empty payload
		"v4.public.AAAA",            // fewer than 64 signature bytes
		"v3.public.AAAA",            // version downgrade
		"v4.secret.AAAA",            // unknown purpose
		"v4.public.AAAA.extra.five", // too many segments
		"v4.local." + base64URLEncode(make([]byte, 96)), // wrong purpose header
	}
	for _, token := range cases {
		if _, err := Verify(pub, token, nil); err == nil {
			t.Fatalf("malformed token accepted: %q", token)
		}
	}
}

func TestV4PublicInvalidKeySize(t *testing.T) {
	if _, err := Sign(ed25519.PrivateKey(make([]byte, 10)), []byte("x"), nil); !errors.Is(err, ErrInvalidKey) {
		t.Fatalf("expected ErrInvalidKey, got %v", err)
	}
	if _, err := Verify(ed25519.PublicKey(make([]byte, 10)), "v4.public.AAAA", nil); !errors.Is(err, ErrInvalidKey) {
		t.Fatalf("expected ErrInvalidKey, got %v", err)
	}
}
