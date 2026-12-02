package ikechild_test

import (
	"bytes"
	"errors"
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

func TestCompareNonceLexicographic(t *testing.T) {
	if ikechild.CompareNonce([]byte{0x01, 0x00}, []byte{0x02, 0x00}) != -1 {
		t.Fatal("expected 0x0100 < 0x0200")
	}
	if ikechild.CompareNonce([]byte{0x02}, []byte{0x01}) != 1 {
		t.Fatal("expected 0x02 > 0x01")
	}
	if ikechild.CompareNonce([]byte{0x01}, []byte{0x01}) != 0 {
		t.Fatal("expected equal")
	}
	// Prefix rule: shorter byte slice sorts first when it is a prefix.
	if ikechild.CompareNonce([]byte{0x01}, []byte{0x01, 0x00}) != -1 {
		t.Fatal("expected shorter prefix nonce to sort smaller")
	}
	if !bytes.Equal([]byte{0x01}, []byte{0x01}) {
		t.Fatal("sanity")
	}
}

func TestArbitrateSymmetricWinner(t *testing.T) {
	low := []byte{0x00, 0x42, 0xff}
	high := []byte{0x01, 0x00, 0x00}

	// At the node owning `low`, local wins.
	side, err := ikechild.Arbitrate(low, high)
	if err != nil || side != ikechild.SideLocal {
		t.Fatalf("low owner: side=%s err=%v want local", side, err)
	}
	// At the node owning `high`, the peer (low owner) wins.
	side, err = ikechild.Arbitrate(high, low)
	if err != nil || side != ikechild.SidePeer {
		t.Fatalf("high owner: side=%s err=%v want peer", side, err)
	}

	if _, err := ikechild.Arbitrate([]byte{0xaa}, []byte{0xaa}); !errors.Is(err, ikechild.ErrEqualNonce) {
		t.Fatalf("equal nonces must return ErrEqualNonce, got %v", err)
	}
}
