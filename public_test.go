package dnssec_test

import (
	"errors"
	"testing"

	dnssec "prescreen.local/ps-99d5418b3b"
)

func TestPublicNSEC3Primitives(t *testing.T) {
	hash, err := dnssec.NSEC3Hash("WWW.Example", []byte{0xde, 0xad}, 2)
	if err != nil {
		t.Fatal(err)
	}
	if len(hash) != 20 {
		t.Fatalf("hash length = %d", len(hash))
	}
	text := dnssec.EncodeBase32Hex(hash)
	decoded, err := dnssec.DecodeBase32Hex(text)
	if err != nil {
		t.Fatal(err)
	}
	if string(decoded) != string(hash) {
		t.Fatal("base32hex round trip differs")
	}
	if !dnssec.NSEC3Covers([]byte{0x80}, []byte{0x20}, []byte{0x90}) {
		t.Fatal("wrap-around interval not covered")
	}
	if _, err := dnssec.NSEC3Hash("example", nil, dnssec.MaxNSEC3Iterations+1); !errors.Is(err, dnssec.ErrTooManyIterations) {
		t.Fatalf("iteration limit error = %v", err)
	}
}
