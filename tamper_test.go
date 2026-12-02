package edhoc

import (
	"bytes"
	"errors"
	"testing"
)

func TestTamperedSuitesIChangesTH2AndBreaksMAC2(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	initPolicy := policyFor(0, 1)
	respPolicy := policyFor(0, 1)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: initPolicy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(2), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: respPolicy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(3),
	})
	if err != nil {
		t.Fatal(err)
	}
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatal(err)
	}
	original, err := ParseMessage1(m1)
	if err != nil {
		t.Fatal(err)
	}
	// Preserve METHOD/G_X/C_I and only change SUITES_I. The selected suite
	// remains 0, so the responder will accept the tampered offer.
	tampered, err := BuildMessage1(original.Method, []int{1, 0}, original.GX, original.CI, original.EAD)
	if err != nil {
		t.Fatal(err)
	}
	m2, err := responder.HandleMessage1(tampered)
	if err != nil {
		t.Fatalf("tampered but structurally valid message_1 rejected early: %v", err)
	}
	if IsErrorMessage(m2) {
		t.Fatalf("unexpected error message: %x", m2)
	}
	if _, err := initiator.HandleMessage2(m2); err == nil {
		t.Fatal("initiator accepted messages derived from tampered SUITES_I")
	}
	ia := initiator.Audit()
	ra := responder.Audit()
	if bytes.Equal(ia.TH2, ra.TH2) {
		t.Fatal("TH_2 did not bind the full original SUITES_I")
	}
	if !bytes.Equal(ia.Message1, m1) {
		t.Fatal("initiator audit did not preserve original message_1")
	}
}

func TestReplacedIDCredIFailsMAC3(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	attacker := newTestParty(t, 3, "attacker")
	store := newStore(t, initParty.credential, respParty.credential, attacker.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(5), OfferedSuites: []int{0},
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
	m3, err := initiator.HandleMessage2(m2)
	if err != nil {
		t.Fatal(err)
	}
	if initiator.State() != StateMessage3Sent || responder.State() != StateMessage2Sent {
		t.Fatalf("unexpected states before message_3: %s / %s", initiator.State(), responder.State())
	}

	// The attacker has the AEAD/AAD material only because this test drives the
	// Initiator internals. The MAC/signature remains bound to the original
	// ID_CRED_I, so replacing the identifier must still fail authentication.
	modifiedPlaintext := append([]byte(nil), attacker.credential.IDCred...)
	modifiedPlaintext = append(modifiedPlaintext, initiator.plaintext3[len(initiator.ownID):]...)
	aead, err := initiator.suite.NewAEAD(initiator.k3)
	if err != nil {
		t.Fatal(err)
	}
	aad := append(encodeCBORLength(2, uint64(len(initiator.th3))), initiator.th3...)
	forgedCiphertext := aead.Seal(nil, initiator.iv3, modifiedPlaintext, aad)
	forgedMessage3, err := BuildMessage3(forgedCiphertext)
	if err != nil {
		t.Fatal(err)
	}
	if forgedMessage3 == nil || bytes.Equal(forgedMessage3, m3) {
		t.Fatal("failed to construct a forged message_3")
	}
	if _, err := responder.HandleMessage3(forgedMessage3); !errors.Is(err, ErrAuthentication) {
		t.Fatalf("expected MAC/signature failure after ID_CRED_I replacement, got %v", err)
	}
	if responder.State() != StateFailed {
		t.Fatalf("responder accepted forged identity: state %s", responder.State())
	}
}

func TestReplacedIDCredRFailsMAC2(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	attacker := newTestParty(t, 3, "attacker")
	store := newStore(t, initParty.credential, respParty.credential, attacker.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(8), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(9),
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
	crLen := len(responder.cr.Encoded())
	replaced := append([]byte(nil), modified[:crLen]...)
	replaced = append(replaced, attacker.credential.IDCred...)
	replaced = append(replaced, modified[crLen+len(responder.ownID):]...)
	keystream, err := EDHOC_KDF(responder.suite, responder.prk2e, 0, responder.th2, len(replaced))
	if err != nil {
		t.Fatal(err)
	}
	ciphertext := make([]byte, len(replaced))
	for n := range ciphertext {
		ciphertext[n] = replaced[n] ^ keystream[n]
	}
	forgedM2, err := BuildMessage2(responder.gy, ciphertext)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := initiator.HandleMessage2(forgedM2); !errors.Is(err, ErrAuthentication) {
		t.Fatalf("expected MAC_2/signature failure after ID_CRED_R replacement, got %v", err)
	}
}

func TestReplayAndOutOfOrderMessagesRejected(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(21), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDInt(22),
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
	m4, err := responder.HandleMessage3(m3)
	if err != nil {
		t.Fatal(err)
	}
	if err := initiator.HandleMessage4(m4); err != nil {
		t.Fatal(err)
	}
	if _, err := initiator.HandleMessage2(m2); !errors.Is(err, ErrState) {
		t.Fatalf("replayed message_2 accepted: %v", err)
	}
	if _, err := responder.HandleMessage1(m1); !errors.Is(err, ErrState) {
		t.Fatalf("replayed message_1 accepted: %v", err)
	}
	if _, err := responder.HandleMessage3(m3); !errors.Is(err, ErrState) {
		t.Fatalf("replayed message_3 accepted: %v", err)
	}
}
