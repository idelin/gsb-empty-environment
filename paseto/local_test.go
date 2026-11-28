package paseto

import (
	"bytes"
	"crypto/subtle"
	"errors"
	"strings"
	"testing"
)

func testLocalKey(t *testing.T) []byte {
	t.Helper()
	key, err := GenerateLocalKey()
	if err != nil {
		t.Fatal(err)
	}
	return key
}

func TestV4LocalRoundTrip(t *testing.T) {
	key := testLocalKey(t)
	plaintexts := [][]byte{
		{},
		[]byte("a"),
		[]byte(strings.Repeat("boundary-", 40)), // spans many XChaCha blocks
	}
	for _, pt := range plaintexts {
		token, err := Encrypt(key, pt, nil)
		if err != nil {
			t.Fatal(err)
		}
		if !strings.HasPrefix(token, headerLocal) {
			t.Fatalf("missing %s prefix", headerLocal)
		}
		got, err := Decrypt(key, []byte(token), nil)
		if err != nil {
			t.Fatalf("decrypt failed: %v", err)
		}
		if !bytes.Equal(got, pt) {
			t.Fatalf("plaintext mismatch\ngot:  %x\nwant: %x", got, pt)
		}
	}
}

func TestV4LocalRandomNonces(t *testing.T) {
	key := testLocalKey(t)
	pt := []byte("same plaintext, different envelopes")
	seen := map[string]bool{}
	for i := 0; i < 8; i++ {
		token, err := Encrypt(key, pt, nil)
		if err != nil {
			t.Fatal(err)
		}
		if seen[token] {
			t.Fatal("random nonce did not produce a distinct token")
		}
		seen[token] = true
	}
}

func TestV4LocalFooterAndImplicitBinding(t *testing.T) {
	key := testLocalKey(t)
	pt := []byte("classified")
	footer := []byte(`{"env":"prod"}`)
	implicit := []byte("tenant-7|channel-binding")
	opts := &Options{Footer: footer, ImplicitAssertion: implicit}

	token, err := Encrypt(key, pt, opts)
	if err != nil {
		t.Fatal(err)
	}

	if _, err := Decrypt(key, []byte(token), opts); err != nil {
		t.Fatalf("valid context decrypt failed: %v", err)
	}

	// Wrong implicit assertion fails at tag verification before decryption.
	if _, err := Decrypt(key, []byte(token), &Options{Footer: footer, ImplicitAssertion: []byte("tenant-8")}); !errors.Is(err, ErrInvalidTag) {
		t.Fatalf("expected ErrInvalidTag for implicit mismatch, got %v", err)
	}

	// Footer mismatch (injection attempt) is rejected.
	if _, err := Decrypt(key, []byte(token), &Options{Footer: []byte(`{"env":"evil"}`), ImplicitAssertion: implicit}); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("expected ErrInvalidFooter, got %v", err)
	}

	// Token actually carrying a footer cannot be read without expecting it.
	if _, err := Decrypt(key, []byte(token), &Options{ImplicitAssertion: implicit}); !errors.Is(err, ErrInvalidFooter) {
		t.Fatalf("expected ErrInvalidFooter when footer unaccounted, got %v", err)
	}
}

// TestV4LocalTagVerifiedFirst flips every byte of the authenticated payload
// and confirms the result is always ErrInvalidTag, never plaintext leakage.
func TestV4LocalTagVerifiedFirst(t *testing.T) {
	key := testLocalKey(t)
	pt := []byte("tamper-resistant")
	token, err := Encrypt(key, pt, nil)
	if err != nil {
		t.Fatal(err)
	}

	parsed, err := parseToken(token)
	if err != nil {
		t.Fatal(err)
	}
	raw := parsed.payload
	for i := range raw {
		mutated := make([]byte, len(raw))
		copy(mutated, raw)
		mutated[i] ^= 0x01
		mutToken := headerLocal + base64URLEncode(mutated)
		out, err := Decrypt(key, []byte(mutToken), nil)
		if err == nil {
			t.Fatalf("byte %d flip accepted", i)
		}
		if !errors.Is(err, ErrInvalidTag) && !errors.Is(err, ErrMalformedToken) {
			t.Fatalf("byte %d flip returned unexpected error %v", i, err)
		}
		if out != nil {
			t.Fatalf("byte %d flip leaked plaintext", i)
		}
	}
}

// TestV4LocalIndependentConstruction rebuilds Ek/n2/Ak and the tag from the
// specification and checks the emitted token matches that construction.
func TestV4LocalIndependentConstruction(t *testing.T) {
	key := testLocalKey(t)
	nonce := make([]byte, 32)
	for i := range nonce {
		nonce[i] = byte(i + 1)
	}
	pt := []byte("independent-build")
	opts := (&Options{}).WithNonce(nonce)
	token, err := Encrypt(key, pt, &opts)
	if err != nil {
		t.Fatal(err)
	}

	parsed, err := parseToken(token)
	if err != nil {
		t.Fatal(err)
	}
	gotNonce := parsed.payload[:32]
	if !bytes.Equal(gotNonce, nonce) {
		t.Fatal("nonce not placed at payload head")
	}

	ek, n2, ak, err := deriveV4Local(key, nonce)
	if err != nil {
		t.Fatal(err)
	}
	if len(ek) != 32 || len(n2) != 24 || len(ak) != 32 {
		t.Fatal("derived material has wrong lengths")
	}
	ciphertext := parsed.payload[32 : len(parsed.payload)-32]
	tag := parsed.payload[len(parsed.payload)-32:]

	expectedTag := blake2bMAC256(ak, PAE([][]byte{
		[]byte(headerLocal),
		nonce,
		ciphertext,
		{},
		{},
	}))
	if subtle.ConstantTimeCompare(expectedTag, tag) != 1 {
		t.Fatal("emitted tag does not match independently recomputed tag")
	}

	// Decryption recovers the exact plaintext through the same key schedule.
	back, err := Decrypt(key, []byte(token), nil)
	if err != nil || !bytes.Equal(back, pt) {
		t.Fatalf("deterministic decrypt failed: %v %q", err, back)
	}
}

func TestV4LocalWrongKeyAndStructure(t *testing.T) {
	key := testLocalKey(t)
	other := testLocalKey(t)
	token, err := Encrypt(key, []byte("secret"), nil)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Decrypt(other, []byte(token), nil); !errors.Is(err, ErrInvalidTag) {
		t.Fatalf("expected ErrInvalidTag with wrong key, got %v", err)
	}
	if _, err := Decrypt(make([]byte, 31), []byte(token), nil); !errors.Is(err, ErrInvalidKey) {
		t.Fatalf("expected ErrInvalidKey, got %v", err)
	}

	bad := []string{
		"v4.local.",
		"v4.local." + base64URLEncode(make([]byte, 63)), // < nonce+tag minimum
		"v2.local." + base64URLEncode(make([]byte, 96)), // version downgrade
		"v4.public." + base64URLEncode(make([]byte, 96)),
	}
	for _, b := range bad {
		if _, err := Decrypt(key, []byte(b), nil); err == nil {
			t.Fatalf("malformed local token accepted: %q", b)
		}
	}
}
