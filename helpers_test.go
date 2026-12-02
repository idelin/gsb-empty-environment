package edhoc

import (
	"crypto/ecdh"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"testing"
)

type testParty struct {
	credential *Credential
	private    ed25519.PrivateKey
	public     ed25519.PublicKey
}

func newTestParty(t *testing.T, kid int64, name string) testParty {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	credBytes, err := EncodeCBOR(BytesValue([]byte(name)))
	if err != nil {
		t.Fatal(err)
	}
	cred, err := NewKIDCredential(kid, credBytes, pub, priv)
	if err != nil {
		t.Fatal(err)
	}
	return testParty{credential: cred, private: priv, public: pub}
}

func newStore(t *testing.T, credentials ...*Credential) *CredentialStore {
	t.Helper()
	store, err := NewCredentialStore(credentials...)
	if err != nil {
		t.Fatal(err)
	}
	return store
}

func newP256Party(t *testing.T, kid int64, name string) *Credential {
	t.Helper()
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	credBytes, err := EncodeCBOR(BytesValue([]byte(name)))
	if err != nil {
		t.Fatal(err)
	}
	cred, err := NewKIDCredential(kid, credBytes, &priv.PublicKey, priv)
	if err != nil {
		t.Fatal(err)
	}
	return cred
}

func withStaticX25519(t *testing.T, cred *Credential) *Credential {
	t.Helper()
	priv, err := ecdh.X25519().GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return cred.WithStaticKeys(priv.PublicKey(), priv)
}

func withStaticP256(t *testing.T, cred *Credential) *Credential {
	t.Helper()
	priv, err := ecdh.P256().GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return cred.WithStaticKeys(priv.PublicKey(), priv)
}

func policyFor(suites ...int) *SuitePolicy {
	if len(suites) == 0 {
		suites = []int{0}
	}
	return &SuitePolicy{
		AllowedSuites:   append([]int(nil), suites...),
		PreferredSuites: append([]int(nil), suites...),
		Methods:         []int{0},
		MaxMessageBytes: 4096,
	}
}

func runHandshake(t *testing.T, initiator *Initiator, responder *Responder) {
	t.Helper()
	m1, err := initiator.Message1()
	if err != nil {
		t.Fatalf("Message1: %v", err)
	}
	m2, err := responder.HandleMessage1(m1)
	if err != nil {
		t.Fatalf("HandleMessage1: %v", err)
	}
	if IsErrorMessage(m2) {
		t.Fatalf("responder returned an error message during a successful handshake: %x", m2)
	}
	m3, err := initiator.HandleMessage2(m2)
	if err != nil {
		t.Fatalf("HandleMessage2: %v", err)
	}
	m4, err := responder.HandleMessage3(m3)
	if err != nil {
		t.Fatalf("HandleMessage3: %v", err)
	}
	if err := initiator.HandleMessage4(m4); err != nil {
		t.Fatalf("HandleMessage4: %v", err)
	}
}
