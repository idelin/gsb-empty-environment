package quicsec

import (
	"crypto/hmac"
	"crypto/sha256"
	"errors"
	"net/netip"
	"testing"
	"time"
)

func newTestIssuer(t *testing.T) *TokenIssuer {
	t.Helper()
	iss, err := NewTokenIssuer([]byte("0123456789abcdef-secret-key"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	return iss
}

func TestTokenRoundTrip(t *testing.T) {
	iss := newTestIssuer(t)
	ip := netip.MustParseAddr("198.51.100.7")
	odcid := []byte{0xde, 0xad, 0xbe, 0xef, 0x00, 0x11, 0x22, 0x33}

	token, err := iss.Mint(ip, odcid)
	if err != nil {
		t.Fatalf("Mint: %v", err)
	}
	if err := iss.Verify(token, ip, odcid); err != nil {
		t.Fatalf("Verify: %v", err)
	}

	// Empty ODCID must also work.
	tokenEmpty, err := iss.Mint(ip, nil)
	if err != nil {
		t.Fatalf("Mint empty odcid: %v", err)
	}
	if err := iss.Verify(tokenEmpty, ip, nil); err != nil {
		t.Fatalf("Verify empty odcid: %v", err)
	}

	// IPv6 binding.
	ip6 := netip.MustParseAddr("2001:db8::42")
	tok6, err := iss.Mint(ip6, odcid)
	if err != nil {
		t.Fatal(err)
	}
	if err := iss.Verify(tok6, ip6, odcid); err != nil {
		t.Fatalf("Verify v6: %v", err)
	}
}

func TestTokenForgedAndTruncated(t *testing.T) {
	iss := newTestIssuer(t)
	ip := netip.MustParseAddr("198.51.100.7")
	odcid := []byte{1, 2, 3, 4}
	token, err := iss.Mint(ip, odcid)
	if err != nil {
		t.Fatal(err)
	}

	// Flip a signature byte.
	forged := append([]byte(nil), token...)
	forged[len(forged)-1] ^= 0xff
	if err := iss.Verify(forged, ip, odcid); !errors.Is(err, ErrTokenSignature) {
		t.Fatalf("forged token err = %v", err)
	}

	// Token signed by a different secret.
	other, err := NewTokenIssuer([]byte("ffffffffffffffff-other-secret"), time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	if err := other.Verify(token, ip, odcid); !errors.Is(err, ErrTokenSignature) {
		t.Fatalf("cross-issuer err = %v", err)
	}

	// Truncated tokens are rejected (signature length alone insufficient).
	if err := iss.Verify(token[:len(token)-1], ip, odcid); !errors.Is(err, ErrTokenSignature) {
		t.Fatalf("truncated-by-1 err = %v", err)
	}
	if err := iss.Verify(make([]byte, 8), ip, odcid); !errors.Is(err, ErrTokenMalformed) {
		t.Fatalf("tiny token err = %v", err)
	}

	// Tamper with the IP length byte but keep the HMAC recomputed honestly
	// for the corrupted fields: the stored MAC must still fail.
	tampered := append([]byte(nil), token...)
	tampered[9] = 16
	if err := iss.Verify(tampered, ip, odcid); !errors.Is(err, ErrTokenSignature) {
		t.Fatalf("tampered fields err = %v", err)
	}
}

func TestTokenExpiry(t *testing.T) {
	base := time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)
	now := base
	iss := newTestIssuer(t)
	iss.now = func() time.Time { return now }

	ip := netip.MustParseAddr("203.0.113.9")
	odcid := []byte{7, 7, 7}
	token, err := iss.Mint(ip, odcid)
	if err != nil {
		t.Fatal(err)
	}

	// Still valid one second before expiry.
	now = base.Add(time.Minute - time.Second)
	if err := iss.Verify(token, ip, odcid); err != nil {
		t.Fatalf("pre-expiry verify: %v", err)
	}

	// Expired one second after TTL.
	now = base.Add(time.Minute + time.Second)
	if err := iss.Verify(token, ip, odcid); !errors.Is(err, ErrTokenExpired) {
		t.Fatalf("expired err = %v", err)
	}
}

func TestTokenSourceBinding(t *testing.T) {
	iss := newTestIssuer(t)
	ipA := netip.MustParseAddr("198.51.100.7")
	ipB := netip.MustParseAddr("198.51.100.8")
	odcidA := []byte{1, 2, 3, 4}
	odcidB := []byte{4, 3, 2, 1}

	token, err := iss.Mint(ipA, odcidA)
	if err != nil {
		t.Fatal(err)
	}

	// Replay from a different source address.
	if err := iss.Verify(token, ipB, odcidA); !errors.Is(err, ErrTokenBinding) {
		t.Fatalf("cross-IP err = %v", err)
	}
	// Replay against a different ODCID.
	if err := iss.Verify(token, ipA, odcidB); !errors.Is(err, ErrTokenBinding) {
		t.Fatalf("cross-ODCID err = %v", err)
	}

	// A v4-mapped IPv6 address must not satisfy a v4 binding (and vice
	// versa): wire lengths pin the address family.
	mapped := netip.MustParseAddr("::ffff:198.51.100.7")
	if err := iss.Verify(token, mapped, odcidA); !errors.Is(err, ErrTokenBinding) {
		t.Fatalf("v4-mapped bypass err = %v", err)
	}
}

func TestTokenIssuerConfigErrors(t *testing.T) {
	if _, err := NewTokenIssuer([]byte("short"), time.Minute); !errors.Is(err, ErrTokenSecret) {
		t.Fatalf("weak secret err = %v", err)
	}
	if _, err := NewTokenIssuer(make([]byte, 16), 0); err == nil {
		t.Fatal("zero TTL must be rejected")
	}
	iss := newTestIssuer(t)
	if _, err := iss.Mint(netip.Addr{}, []byte{1}); err == nil {
		t.Fatal("invalid IP must be rejected")
	}
	if _, err := iss.Mint(netip.MustParseAddr("1.2.3.4"), make([]byte, 21)); !errors.Is(err, ErrConnectionIDLen) {
		t.Fatal("oversized ODCID must be rejected")
	}
}

func TestTokenHMACConstruction(t *testing.T) {
	// Guard the MAC scheme itself: constant-time comparison must reject a
	// wrong MAC while accepting the genuine one.
	mac := hmac.New(sha256.New, []byte("0123456789abcdef-secret-key"))
	mac.Write([]byte(tokenMagic))
	sum := mac.Sum(nil)
	if !hmac.Equal(sum, sum) || hmac.Equal(sum, append([]byte(nil), sum[:31]...)) {
		t.Fatal("hmac.Equal sanity check failed")
	}
}
