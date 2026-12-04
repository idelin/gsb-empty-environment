package est

import (
	"crypto/x509/pkix"
	"encoding/base64"
	"errors"
	"strings"
	"testing"
)

func testSubject() pkix.Name {
	return pkix.Name{
		Country:      []string{"CN"},
		Organization: []string{"Acme"},
		CommonName:   "device-007",
	}
}

func TestParseCSRDERAndBase64(t *testing.T) {
	key := mustECKey(t)
	tlsUnique := []byte{0x00, 0x11, 0x22, 0x33, 0x44}
	csrDER := buildCSR(t, csrSpec{
		subject:   testSubject(),
		challenge: base64.StdEncoding.EncodeToString(tlsUnique),
		key:       key,
	})

	if _, err := ParseCSR(csrDER); err != nil {
		t.Fatalf("parse DER csr: %v", err)
	}

	encodings := [][]byte{
		[]byte(base64.StdEncoding.EncodeToString(csrDER)),
		[]byte(base64.RawStdEncoding.EncodeToString(csrDER)),
		[]byte(base64.URLEncoding.EncodeToString(csrDER)),
		[]byte(base64.RawURLEncoding.EncodeToString(csrDER)),
		[]byte(chunkBase64(base64.StdEncoding.EncodeToString(csrDER), 16) + "\n"),
	}
	for i, encoded := range encodings {
		csr, err := ParseCSR(encoded)
		if err != nil {
			t.Fatalf("encoding %d: ParseCSR: %v", i, err)
		}
		if !bytesEqual(csr.Raw, csrDER) {
			t.Fatalf("encoding %d: parsed CSR differs from source", i)
		}
	}
}

func chunkBase64(value string, width int) string {
	var b strings.Builder
	for i := 0; i < len(value); i += width {
		end := i + width
		if end > len(value) {
			end = len(value)
		}
		if i > 0 {
			b.WriteByte('\n')
		}
		b.WriteString(value[i:end])
	}
	return b.String()
}

func TestParseCSRRejectsGarbage(t *testing.T) {
	if _, err := ParseCSR([]byte("not-a-csr!!!")); err == nil {
		t.Fatal("expected error for non-CSR input")
	}
}

func TestChallengePasswordExtraction(t *testing.T) {
	key := mustECKey(t)
	csrDER := buildCSR(t, csrSpec{
		subject:   testSubject(),
		challenge: "s3cr3t-binder",
		key:       key,
	})
	csr, err := ParseCSR(csrDER)
	if err != nil {
		t.Fatalf("ParseCSR: %v", err)
	}
	got, err := ChallengePassword(csr)
	if err != nil {
		t.Fatalf("ChallengePassword: %v", err)
	}
	if got != "s3cr3t-binder" {
		t.Fatalf("challenge = %q, want s3cr3t-binder", got)
	}
}

func TestChallengePasswordMissing(t *testing.T) {
	key := mustECKey(t)
	csrDER := buildCSR(t, csrSpec{subject: testSubject(), key: key})
	csr, err := ParseCSR(csrDER)
	if err != nil {
		t.Fatalf("ParseCSR: %v", err)
	}
	if _, err := ChallengePassword(csr); !errors.Is(err, ErrNoChallengePassword) {
		t.Fatalf("err = %v, want ErrNoChallengePassword", err)
	}
}

func TestVerifyChannelBindingAcceptsMatchingBinder(t *testing.T) {
	key := mustECKey(t)
	tlsUnique := bytesFromHex("aabbccddeeff00112233445566778899")
	csrDER := buildCSR(t, csrSpec{
		subject:   testSubject(),
		challenge: base64.StdEncoding.EncodeToString(tlsUnique),
		key:       key,
	})

	if err := VerifyChannelBinding(csrDER, tlsUnique); err != nil {
		t.Fatalf("VerifyChannelBinding: %v", err)
	}

	// The same request must also work through the Base64 transport encoding.
	csrBase64 := []byte(base64.StdEncoding.EncodeToString(csrDER))
	if err := VerifyChannelBinding(csrBase64, tlsUnique); err != nil {
		t.Fatalf("VerifyChannelBinding over base64 csr: %v", err)
	}

	// Unpadded challenge encoding is accepted as well.
	unpadded := buildCSR(t, csrSpec{
		subject:   testSubject(),
		challenge: base64.RawStdEncoding.EncodeToString(tlsUnique),
		key:       key,
	})
	if err := VerifyChannelBinding(unpadded, tlsUnique); err != nil {
		t.Fatalf("VerifyChannelBinding unpadded: %v", err)
	}
}

func TestVerifyChannelBindingRejectsForwardingAttempts(t *testing.T) {
	key := mustECKey(t)
	tlsUnique := []byte("the-real-finished-message")
	csrDER := buildCSR(t, csrSpec{
		subject:   testSubject(),
		challenge: base64.StdEncoding.EncodeToString(tlsUnique),
		key:       key,
	})

	t.Run("mismatched binding", func(t *testing.T) {
		err := VerifyChannelBinding(csrDER, []byte("attacker-finished-message-xx"))
		if !errors.Is(err, ErrChannelBindingMismatch) {
			t.Fatalf("err = %v, want ErrChannelBindingMismatch", err)
		}
	})

	t.Run("one byte prefix mismatch", func(t *testing.T) {
		forged := append([]byte(nil), tlsUnique...)
		forged[0] ^= 0xFF
		err := VerifyChannelBinding(csrDER, forged)
		if !errors.Is(err, ErrChannelBindingMismatch) {
			t.Fatalf("err = %v, want ErrChannelBindingMismatch", err)
		}
	})

	t.Run("empty tls unique", func(t *testing.T) {
		err := VerifyChannelBinding(csrDER, nil)
		if !errors.Is(err, ErrEmptyChannelBinding) {
			t.Fatalf("err = %v, want ErrEmptyChannelBinding", err)
		}
	})

	t.Run("missing challenge", func(t *testing.T) {
		noChallenge := buildCSR(t, csrSpec{subject: testSubject(), key: key})
		err := VerifyChannelBinding(noChallenge, tlsUnique)
		if !errors.Is(err, ErrNoChallengePassword) {
			t.Fatalf("err = %v, want ErrNoChallengePassword", err)
		}
	})

	t.Run("non base64 challenge", func(t *testing.T) {
		bad := buildCSR(t, csrSpec{
			subject:   testSubject(),
			challenge: "not base64 \xff",
			key:       key,
		})
		err := VerifyChannelBinding(bad, tlsUnique)
		if !errors.Is(err, ErrChannelBindingMismatch) {
			t.Fatalf("err = %v, want ErrChannelBindingMismatch", err)
		}
	})
}

func bytesFromHex(value string) []byte {
	out := make([]byte, len(value)/2)
	for i := 0; i < len(out); i++ {
		var b byte
		for _, c := range value[i*2 : i*2+2] {
			b <<= 4
			switch {
			case c >= '0' && c <= '9':
				b |= byte(c - '0')
			case c >= 'a' && c <= 'f':
				b |= byte(c-'a') + 10
			}
		}
		out[i] = b
	}
	return out
}
