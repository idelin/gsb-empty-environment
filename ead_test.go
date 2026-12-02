package edhoc

import (
	"bytes"
	"errors"
	"testing"
)

func TestUnknownCriticalEAD1AbortsHandshake(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(1), OfferedSuites: []int{0},
		EAD1: []EADItem{NewEADItem(-1, []byte("unknown critical extension"))},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(2),
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := responder.HandleMessage1(m1); !errors.Is(err, ErrCriticalEAD) {
		t.Fatalf("expected critical EAD abort, got %v", err)
	}
	if responder.State() != StateFailed {
		t.Fatalf("responder state after critical EAD = %s", responder.State())
	}
}

func TestKnownCriticalAndUnknownNonCriticalEADAccepted(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	policy.KnownCriticalEAD = []int{-7}
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(3), OfferedSuites: []int{0},
		EAD1: []EADItem{
			NewEADItem(-7, []byte("understood")),
			NewEADItem(8, []byte("optional")),
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(4),
	})
	if err != nil {
		t.Fatal(err)
	}
	runHandshake(t, initiator, responder)
	if !bytes.Equal(initiator.PRKOut(), responder.PRKOut()) {
		t.Fatal("PRK_out mismatch with known critical EAD")
	}
}

func TestUnknownCriticalEAD3AbortsBeforeMessage4(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	initPolicy := policyFor(0)
	initPolicy.KnownCriticalEAD = []int{-9}
	respPolicy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: initPolicy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(5), OfferedSuites: []int{0},
		EAD3: []EADItem{NewEADItem(-9, []byte("unknown to responder"))},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: respPolicy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(6),
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	m2, err := responder.HandleMessage1(m1)
	if err != nil {
		t.Fatal(err)
	}
	m3, err := initiator.HandleMessage2(m2)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := responder.HandleMessage3(m3); !errors.Is(err, ErrCriticalEAD) {
		t.Fatalf("expected critical EAD_3 abort, got %v", err)
	}
	if responder.State() != StateFailed {
		t.Fatalf("responder state after critical EAD_3 = %s", responder.State())
	}
}

func TestUnknownCriticalEAD2AbortsOnInitiator(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(7), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(8),
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := responder.HandleMessage1(m1); err != nil {
		t.Fatal(err)
	}
	modified := append([]byte(nil), responder.plaintext2...)
	unknownCritical, err := encodeEADItem(NewEADItem(-2, []byte("critical")))
	if err != nil {
		t.Fatal(err)
	}
	modified = append(modified, unknownCritical...)
	keystream, err := EDHOC_KDF(responder.suite, responder.prk2e, 0, responder.th2, len(modified))
	if err != nil {
		t.Fatal(err)
	}
	ciphertext := make([]byte, len(modified))
	for n := range ciphertext {
		ciphertext[n] = modified[n] ^ keystream[n]
	}
	forgedM2, err := BuildMessage2(responder.gy, ciphertext)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := initiator.HandleMessage2(forgedM2); !errors.Is(err, ErrCriticalEAD) {
		t.Fatalf("expected critical EAD_2 abort, got %v", err)
	}
}
