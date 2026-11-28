package paseto

import (
	"crypto/ed25519"
	"errors"
	"strings"
	"testing"
)

func TestPASERKLocalKeyID(t *testing.T) {
	key := make([]byte, 32)
	for i := range key {
		key[i] = byte(i)
	}
	id1, err := LocalKeyID(key)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(id1, paserkPrefixLID) {
		t.Fatalf("missing %s prefix: %s", paserkPrefixLID, id1)
	}
	// Deterministic and stable.
	id2, _ := LocalKeyID(key)
	if id1 != id2 {
		t.Fatal("k4.lid is not deterministic")
	}
	// A single-bit key change changes the identifier.
	key2 := append([]byte(nil), key...)
	key2[0] ^= 1
	id3, _ := LocalKeyID(key2)
	if id1 == id3 {
		t.Fatal("k4.lid did not change with the key")
	}
	// Decoded identifier is 33 bytes (BLAKE2b-264 output).
	raw, err := base64URLDecode([]byte(strings.TrimPrefix(id1, paserkPrefixLID)))
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) != 33 {
		t.Fatalf("k4.lid digest length = %d, want 33", len(raw))
	}
	if _, err := LocalKeyID(make([]byte, 31)); !errors.Is(err, ErrInvalidKey) {
		t.Fatalf("expected ErrInvalidKey, got %v", err)
	}
}

func TestPASERKPublicKeyID(t *testing.T) {
	pub, _ := newTestKeyPair(t)
	id1, err := PublicKeyID(pub)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(id1, paserkPrefixPID) {
		t.Fatalf("missing %s prefix: %s", paserkPrefixPID, id1)
	}
	id2, _ := PublicKeyID(pub)
	if id1 != id2 {
		t.Fatal("k4.pid is not deterministic")
	}
	other, _ := newTestKeyPair(t)
	id3, _ := PublicKeyID(other)
	if id1 == id3 {
		t.Fatal("k4.pid collided across distinct keys")
	}
	if _, err := PublicKeyID(ed25519.PublicKey(make([]byte, 10))); !errors.Is(err, ErrInvalidKey) {
		t.Fatalf("expected ErrInvalidKey, got %v", err)
	}
}

func TestKeyIDBindingLocal(t *testing.T) {
	key := testLocalKey(t)
	kid, err := LocalKeyID(key)
	if err != nil {
		t.Fatal(err)
	}

	// Sign/encrypt with the kid embedded into an empty footer.
	token, err := Encrypt(key, []byte("bound"), &Options{KeyID: kid})
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := parseToken(token)
	if err != nil {
		t.Fatal(err)
	}
	if !parsed.hasFooter {
		t.Fatal("expected footer carrying kid")
	}
	if err := verifyFooterKeyID(parsed.footer, kid); err != nil {
		t.Fatalf("embedded kid verification failed: %v", err)
	}

	// Verification requiring the correct kid succeeds.
	if _, err := Decrypt(key, []byte(token), &Options{KeyID: kid, Footer: parsed.footer}); err != nil {
		t.Fatalf("decrypt with matching kid failed: %v", err)
	}

	// A foreign key's identifier must fail the binding.
	foreignKid, _ := LocalKeyID(testLocalKey(t))
	// The token's authenticated footer stays intact (so the tag verifies), but
	// the caller demands a different key identifier: binding must fail.
	if _, err := Decrypt(key, []byte(token), &Options{KeyID: foreignKid, Footer: parsed.footer}); !errors.Is(err, ErrKeyIDMismatch) {
		t.Fatalf("expected ErrKeyIDMismatch, got %v", err)
	}
	// Directly mutating the signed/footer bytes is also rejected (tag first).
	tampered := tamperKid(t, parsed.footer, foreignKid)
	if _, err := Decrypt(key, []byte(token), &Options{KeyID: kid, Footer: tampered}); err == nil {
		t.Fatal("tampered footer unexpectedly accepted")
	}
}

func TestKeyIDBindingPublic(t *testing.T) {
	pub, priv := newTestKeyPair(t)
	kid, err := PublicKeyID(pub)
	if err != nil {
		t.Fatal(err)
	}

	// Embed the kid alongside an existing JSON footer field.
	token, err := Sign(priv, []byte("bound-msg"), &Options{KeyID: kid, Footer: []byte(`{"env":"prod"}`)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Verify(pub, token, &Options{KeyID: kid, Footer: mustFooterOf(t, token)}); err != nil {
		t.Fatalf("verify with matching kid failed: %v", err)
	}

	otherPub, _ := newTestKeyPair(t)
	foreignKid, _ := PublicKeyID(otherPub)
	// The kid binding itself rejects a foreign identifier even before the
	// Ed25519 check; the full Verify path additionally fails closed because the
	// signed footer no longer matches.
	tamperedFooter := tamperKid(t, mustFooterOf(t, token), foreignKid)
	if err := verifyFooterKeyID(tamperedFooter, kid); !errors.Is(err, ErrKeyIDMismatch) {
		t.Fatalf("expected ErrKeyIDMismatch across keys, got %v", err)
	}
	if _, err := Verify(pub, token, &Options{KeyID: kid, Footer: tamperedFooter}); err == nil {
		t.Fatal("tampered signed footer unexpectedly verified")
	}

	// A non-object footer cannot carry a kid and must fail closed.
	if _, err := embedKeyIDJSON([]byte("not-json"), kid); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("expected ErrInvalidFooter, got %v", err)
	}
	if err := verifyFooterKeyID([]byte(`[1,2,3]`), kid); !errors.Is(err, ErrKeyIDMismatch) {
		t.Fatalf("expected ErrKeyIDMismatch for array footer, got %v", err)
	}
}

func mustFooterOf(t *testing.T, token string) []byte {
	t.Helper()
	parsed, err := parseToken(token)
	if err != nil {
		t.Fatal(err)
	}
	return parsed.footer
}

func tamperKid(t *testing.T, footer []byte, kid string) []byte {
	t.Helper()
	obj, err := decodeJSONObjectStrict(footer)
	if err != nil {
		t.Fatal(err)
	}
	obj[footerKeyID] = kid
	out, err := marshalJSON(obj)
	if err != nil {
		t.Fatal(err)
	}
	return out
}
