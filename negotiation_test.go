package edhoc

import (
	"bytes"
	"errors"
	"testing"
)

func TestSuiteNegotiationRetry(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	initPolicy := policyFor(0, 1)
	respPolicy := policyFor(0)

	initiator, err := NewInitiator(InitiatorConfig{
		Policy: initPolicy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(4), OfferedSuites: []int{0, 1},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: respPolicy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(8),
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	errMsgWire, err := responder.HandleMessage1(m1)
	if err != nil {
		t.Fatal(err)
	}
	errMsg, err := ParseErrorMessage(errMsgWire)
	if err != nil {
		t.Fatal(err)
	}
	if errMsg.Code != EDHOCErrorWrongSuite || len(errMsg.SuitesR) != 1 || errMsg.SuitesR[0] != 0 {
		t.Fatalf("unexpected negotiation response: %#v", errMsg)
	}
	if err := initiator.HandleError(errMsgWire); err != nil {
		t.Fatal(err)
	}
	if initiator.SelectedSuite() != 0 {
		t.Fatalf("selected suite after negotiation = %d", initiator.SelectedSuite())
	}
	m1Retry, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseMessage1(m1Retry)
	if err != nil {
		t.Fatal(err)
	}
	if parsed.SelectedSuite != 0 || len(parsed.Suites) != 1 {
		t.Fatalf("retry SUITES_I = %v (selected %d)", parsed.Suites, parsed.SelectedSuite)
	}
	m2, err := responder.HandleMessage1(m1Retry)
	if err != nil {
		t.Fatal(err)
	}
	m3, err := initiator.HandleMessage2(m2)
	if err != nil {
		t.Fatal(err)
	}
	m4, err := responder.HandleMessage3(m3)
	if err != nil {
		t.Fatal(err)
	}
	if err := initiator.HandleMessage4(m4); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(initiator.PRKOut(), responder.PRKOut()) {
		t.Fatal("PRK_out mismatch after negotiation")
	}
	if initiator.Audit().NegotiationRounds != 1 {
		t.Fatalf("negotiation rounds = %d", initiator.Audit().NegotiationRounds)
	}
}

func TestForgedErrorCannotDowngradeOutsideOriginalPolicy(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(6), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := initiator.Message1(); err != nil {
		t.Fatal(err)
	}
	forged := &ErrorMessage{Code: EDHOCErrorWrongSuite, SuitesR: []int{2}}
	wire, err := forged.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if err := initiator.HandleError(wire); !errors.Is(err, ErrSuiteDowngrade) {
		t.Fatalf("expected downgrade rejection, got %v", err)
	}
	if initiator.SelectedSuite() != 0 {
		t.Fatal("forged error changed selected suite")
	}
}

func TestConnectionIdentifierCollision(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(12), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(12),
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := responder.HandleMessage1(m1); !errors.Is(err, ErrConnectionIDCollision) {
		t.Fatalf("expected CID collision, got %v", err)
	}
	if responder.State() != StateFailed {
		t.Fatalf("responder state = %s", responder.State())
	}
}

func TestInitiatorRejectsCRequallingCI(t *testing.T) {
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
	// Re-encrypt PLAINTEXT_2 with C_R replaced by C_I. The Initiator must reject
	// the connection-identifier collision before doing any credential lookup.
	modified := append([]byte(nil), responder.plaintext2...)
	modified[0] = CIDInt(7).Encoded()[0]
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
	if _, err := initiator.HandleMessage2(forgedM2); !errors.Is(err, ErrConnectionIDCollision) {
		t.Fatalf("expected initiator CID collision rejection, got %v", err)
	}
	if !bytes.Equal(m2, responder.message2) {
		t.Fatal("internal responder transcript unexpectedly changed")
	}
}
