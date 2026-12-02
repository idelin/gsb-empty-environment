package edhoc

import (
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"testing"
)

func TestFullFourMessageHandshake(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator-credential")
	respParty := newTestParty(t, 2, "responder-credential")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)

	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDInt(7), Method: 0, OfferedSuites: []int{0},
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
	runHandshake(t, initiator, responder)

	if initiator.State() != StateMessage4Verified || responder.State() != StateMessage4Verified {
		t.Fatalf("unexpected final states: %s / %s", initiator.State(), responder.State())
	}
	if !bytes.Equal(initiator.PRKOut(), responder.PRKOut()) {
		t.Fatal("PRK_out mismatch")
	}
	ia := initiator.Audit()
	ra := responder.Audit()
	if !bytes.Equal(ia.TH2, ra.TH2) || !bytes.Equal(ia.TH3, ra.TH3) || !bytes.Equal(ia.TH4, ra.TH4) {
		t.Fatalf("transcript hash mismatch: %x/%x %x/%x %x/%x", ia.TH2, ra.TH2, ia.TH3, ra.TH3, ia.TH4, ra.TH4)
	}
	if !bytes.Equal(ia.CREDI, initParty.credential.CRED) || !bytes.Equal(ia.CREDR, respParty.credential.CRED) {
		t.Fatal("audit CRED binding mismatch")
	}
	suite, err := BuiltinSuite(0)
	if err != nil {
		t.Fatal(err)
	}
	if err := ia.VerifyTranscript(suite); err != nil {
		t.Fatalf("initiator transcript verification: %v", err)
	}
	if err := ra.VerifyTranscript(suite); err != nil {
		t.Fatalf("responder transcript verification: %v", err)
	}

	keyI, err := initiator.Export(1, []byte("app"), 16)
	if err != nil {
		t.Fatal(err)
	}
	keyR, err := responder.Export(1, []byte("app"), 16)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(keyI, keyR) {
		t.Fatal("application exporter mismatch")
	}
}

func TestByteStringConnectionIdentifiers(t *testing.T) {
	initParty := newTestParty(t, 1, "initiator")
	respParty := newTestParty(t, 2, "responder")
	store := newStore(t, initParty.credential, respParty.credential)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initParty.credential.IDCred,
		CI: CIDBytes([]byte{0xaa}), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respParty.credential.IDCred,
		CR: CIDBytes([]byte{0xbb}),
	})
	if err != nil {
		t.Fatal(err)
	}
	runHandshake(t, initiator, responder)
	if initiator.Audit().CI.Encoded()[0] != 0x41 || responder.Audit().CR.Encoded()[0] != 0x41 {
		t.Fatal("byte-string connection identifiers were not encoded as bstr")
	}
}

func TestSuiteAndMethodMatrix(t *testing.T) {
	cases := []struct {
		name     string
		suite    int
		method   int
		p256     bool
		initStat bool
		respStat bool
	}{
		{name: "suite0-sig-sig", suite: 0, method: 0},
		{name: "suite1-sig-sig", suite: 1, method: 0},
		{name: "suite2-es256-sig-sig", suite: 2, method: 0, p256: true},
		{name: "suite3-es256-sig-sig", suite: 3, method: 0, p256: true},
		{name: "method1-init-sig-resp-static", suite: 0, method: 1, respStat: true},
		{name: "method2-init-static-resp-sig", suite: 0, method: 2, initStat: true},
		{name: "method3-static-static", suite: 0, method: 3, initStat: true, respStat: true},
		{name: "suite2-method1-p256-static", suite: 2, method: 1, p256: true, respStat: true},
		{name: "suite2-method2-p256-static", suite: 2, method: 2, p256: true, initStat: true},
		{name: "suite2-method3-p256-static", suite: 2, method: 3, p256: true, initStat: true, respStat: true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			var initCred, respCred *Credential
			if tc.p256 {
				initCred = newP256Party(t, 1, "initiator")
				respCred = newP256Party(t, 2, "responder")
			} else {
				ip := newTestParty(t, 1, "initiator")
				rp := newTestParty(t, 2, "responder")
				initCred, respCred = ip.credential, rp.credential
			}
			attach := withStaticX25519
			if tc.p256 {
				attach = withStaticP256
			}
			if tc.initStat {
				initCred = attach(t, initCred)
			}
			if tc.respStat {
				respCred = attach(t, respCred)
			}
			store := newStore(t, initCred, respCred)
			policy := policyFor(tc.suite)
			policy.Methods = []int{tc.method}
			initiator, err := NewInitiator(InitiatorConfig{
				Policy: policy, Store: store, OwnCredentialID: initCred.IDCred,
				CI: CIDInt(3), Method: tc.method, OfferedSuites: []int{tc.suite},
			})
			if err != nil {
				t.Fatal(err)
			}
			responder, err := NewResponder(ResponderConfig{
				Policy: policy, Store: store, OwnCredentialID: respCred.IDCred,
				CR: CIDInt(5),
			})
			if err != nil {
				t.Fatal(err)
			}
			runHandshake(t, initiator, responder)
			if !bytes.Equal(initiator.PRKOut(), responder.PRKOut()) {
				t.Fatal("PRK_out mismatch")
			}
			suiteDef, err := BuiltinSuite(tc.suite)
			if err != nil {
				t.Fatal(err)
			}
			if err := initiator.Audit().VerifyTranscript(suiteDef); err != nil {
				t.Fatalf("initiator transcript: %v", err)
			}
			if err := responder.Audit().VerifyTranscript(suiteDef); err != nil {
				t.Fatalf("responder transcript: %v", err)
			}
		})
	}
}

func TestX5TCredentialHandshakeAndBinding(t *testing.T) {
	initPub, initPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	respPub, respPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	initCredBytes, _ := EncodeCBOR(BytesValue([]byte("x5t initiator credential")))
	respCredBytes, _ := EncodeCBOR(BytesValue([]byte("x5t responder credential")))
	initCred, err := NewX5TCredential(initCredBytes, initPub, initPriv)
	if err != nil {
		t.Fatal(err)
	}
	respCred, err := NewX5TCredential(respCredBytes, respPub, respPriv)
	if err != nil {
		t.Fatal(err)
	}
	store := newStore(t, initCred, respCred)
	policy := policyFor(0)
	initiator, err := NewInitiator(InitiatorConfig{
		Policy: policy, Store: store, OwnCredentialID: initCred.IDCred,
		CI: CIDInt(11), OfferedSuites: []int{0},
	})
	if err != nil {
		t.Fatal(err)
	}
	responder, err := NewResponder(ResponderConfig{
		Policy: policy, Store: store, OwnCredentialID: respCred.IDCred,
		CR: CIDInt(13),
	})
	if err != nil {
		t.Fatal(err)
	}
	runHandshake(t, initiator, responder)

	bad := *initCred
	bad.IDCred = append([]byte(nil), initCred.IDCred...)
	// Flip a digest byte while keeping the surrounding CBOR valid.
	bad.IDCred[len(bad.IDCred)-2] ^= 1
	if err := store.Add(bad); !errors.Is(err, ErrCredentialBinding) {
		t.Fatalf("expected x5t binding rejection, got %v", err)
	}
}
