package paseto

import (
	"crypto/hmac"
	"crypto/sha512"
	"testing"
)

func TestHMACSHA512TagMatchesStdlib(t *testing.T) {
	key := []byte("domain-separated-key")
	msg := []byte("authenticated-associated-data")
	want := hmac.New(sha512.New, key)
	want.Write(msg)
	if got := hmacSHA512Tag(key, msg); !hmac.Equal(got, want.Sum(nil)) {
		t.Fatal("internal HMAC-SHA512 does not match the standard library")
	}
}

func TestEqualMAC(t *testing.T) {
	a := []byte("0123456789abcdef0123456789abcdef")
	b := append([]byte(nil), a...)
	if !equalMAC(a, b) {
		t.Fatal("identical tags compared unequal")
	}
	c := append([]byte(nil), a...)
	c[0] ^= 1
	if equalMAC(a, c) {
		t.Fatal("differing tags compared equal")
	}
	if equalMAC(a, []byte("short")) {
		t.Fatal("length-mismatched tags compared equal")
	}
}
