package mqtt5sec

import (
	"crypto/hmac"
	"encoding/base64"
	"errors"
	"strings"
	"testing"
)

// scramTestClient is a minimal SCRAM-SHA-256 client used to exercise the
// server state machine end to end without any network access.
type scramTestClient struct {
	username        string
	password        string
	clientNonce     string
	clientFirst     string
	clientFirstBare string
	salted          []byte
	authMessage     string
}

func newScramTestClient(username, password, nonce string) *scramTestClient {
	bare := "n=" + saslNameEscape(username) + ",r=" + nonce
	return &scramTestClient{
		username:        username,
		password:        password,
		clientNonce:     nonce,
		clientFirstBare: bare,
		clientFirst:     "n,," + bare,
	}
}

func (c *scramTestClient) final(serverFirst string) (string, string, []byte, error) {
	parts := strings.Split(serverFirst, ",")
	fullNonce := strings.TrimPrefix(parts[0], "r=")
	saltB64 := strings.TrimPrefix(parts[1], "s=")
	iterStr := strings.TrimPrefix(parts[2], "i=")
	salt, err := base64.StdEncoding.DecodeString(saltB64)
	if err != nil {
		return "", "", nil, err
	}
	iterations, err := parseIter(iterStr)
	if err != nil {
		return "", "", nil, err
	}
	c.salted = pbkdf2HMACSHA256([]byte(c.password), salt, iterations, sha256Size)

	cb := base64.StdEncoding.EncodeToString([]byte("n,,"))
	messageWOP := "c=" + cb + ",r=" + fullNonce
	c.authMessage = strings.Join([]string{c.clientFirstBare, serverFirst, messageWOP}, ",")

	clientKey := ComputeClientKey(c.salted)
	storedKey := hashSHA256(clientKey)
	clientSignature := hMAC(storedKey, []byte(c.authMessage))
	proof := xorBytes(clientKey, clientSignature)
	clientFinal := messageWOP + ",p=" + b64(proof)

	serverKey := ComputeServerKey(c.salted)
	expectedServerSig := hMAC(serverKey, []byte(c.authMessage))
	return clientFinal, fullNonce, expectedServerSig, nil
}

func parseIter(s string) (int, error) {
	var n int
	for _, r := range s {
		if r < '0' || r > '9' {
			return 0, ErrSCRAMMalformed
		}
		n = n*10 + int(r-'0')
	}
	if n <= 0 {
		return 0, ErrSCRAMMalformed
	}
	return n, nil
}

func newTestAuthenticator() *SCRAMAuthenticator {
	salt := []byte("server-salt-0123456789")
	cred := DeriveCredential("deviceA", "correct horse", salt, 4096)
	return NewSCRAMAuthenticator(NewMemoryStore(cred))
}

func TestSCRAMFullExchangeSuccess(t *testing.T) {
	auth := newTestAuthenticator()
	client := newScramTestClient("deviceA", "correct horse", "client-nonce-xyz")

	session, serverFirst, err := auth.Start(client.clientFirst)
	if err != nil {
		t.Fatalf("Start: %v", err)
	}
	if session.State() != ScramStateFirst {
		t.Fatalf("state after Start = %s", session.State())
	}

	clientFinal, fullNonce, expectedSig, err := client.final(string(serverFirst))
	if err != nil {
		t.Fatalf("client final build: %v", err)
	}
	if !strings.HasPrefix(string(serverFirst), "r="+fullNonce) {
		t.Fatal("server nonce must extend client nonce")
	}

	serverFinal, err := session.HandleClientFinal(clientFinal)
	if err != nil {
		t.Fatalf("HandleClientFinal: %v", err)
	}
	if session.State() != ScramStateSuccess {
		t.Fatalf("state after final = %s", session.State())
	}

	// Client-side verification of the server signature and salt.
	serverKey := ComputeServerKey(client.salted)
	if err := VerifyServerSignature(string(serverFinal), client.authMessage, serverKey); err != nil {
		t.Fatalf("VerifyServerSignature: %v", err)
	}
	storedSalt := session.cred.Salt
	if err := VerifySalt(storedSalt, storedSalt); err != nil {
		t.Fatalf("VerifySalt equal: %v", err)
	}
	if err := VerifySalt(storedSalt, []byte("different-salt!!")); !errors.Is(err, ErrSCRAMSalt) {
		t.Fatalf("VerifySalt mismatch err = %v, want ErrSCRAMSalt", err)
	}
	if !hmac.Equal(expectedSig, hMAC(serverKey, []byte(client.authMessage))) {
		t.Fatal("server signature mismatch")
	}
}

func TestSCRAMRejectsWrongPassword(t *testing.T) {
	auth := newTestAuthenticator()
	client := newScramTestClient("deviceA", "wrong password", "client-nonce-1")
	session, serverFirst, err := auth.Start(client.clientFirst)
	if err != nil {
		t.Fatalf("Start: %v", err)
	}
	clientFinal, _, _, err := client.final(string(serverFirst))
	if err != nil {
		t.Fatalf("client final: %v", err)
	}
	if _, err := session.HandleClientFinal(clientFinal); !errors.Is(err, ErrSCRAMProof) {
		t.Fatalf("wrong password err = %v, want ErrSCRAMProof", err)
	}
	if session.State() != ScramStateFailed {
		t.Fatalf("state = %s, want failed", session.State())
	}
}

func TestSCRAMRejectsNonceTampering(t *testing.T) {
	auth := newTestAuthenticator()
	client := newScramTestClient("deviceA", "correct horse", "client-nonce-2")
	session, serverFirst, err := auth.Start(client.clientFirst)
	if err != nil {
		t.Fatalf("Start: %v", err)
	}
	clientFinal, _, _, err := client.final(string(serverFirst))
	if err != nil {
		t.Fatalf("client final: %v", err)
	}
	// Tamper with the nonce in the client-final message.
	tampered := strings.Replace(clientFinal, "r="+session.fullNonce, "r=forged-nonce", 1)
	if _, err := session.HandleClientFinal(tampered); !errors.Is(err, ErrSCRAMNonce) {
		t.Fatalf("nonce tamper err = %v, want ErrSCRAMNonce", err)
	}
}

func TestSCRAMRejectsMalformedAndUnknownUser(t *testing.T) {
	auth := newTestAuthenticator()
	if _, _, err := auth.Start("y,,n=x,r=1"); !errors.Is(err, ErrSCRAMMalformed) {
		t.Fatalf("bad GS2 err = %v, want ErrSCRAMMalformed", err)
	}
	if _, _, err := auth.Start("n,,n=ghost,r=1"); !errors.Is(err, ErrSCRAMProof) {
		t.Fatalf("unknown user err = %v, want generic ErrSCRAMProof", err)
	}

	client := newScramTestClient("deviceA", "correct horse", "client-nonce-3")
	session, serverFirst, err := auth.Start(client.clientFirst)
	if err != nil {
		t.Fatalf("Start: %v", err)
	}
	// Sending a second first-message instead of a client-final is rejected.
	if _, err := session.HandleClientFinal(string(serverFirst)); err == nil {
		t.Fatal("expected error for malformed client-final")
	}
	// Once failed, the session rejects further use.
	clientFinal, _, _, _ := client.final(string(serverFirst))
	if _, err := session.HandleClientFinal(clientFinal); err == nil {
		t.Fatal("failed session must reject reuse")
	}
}
