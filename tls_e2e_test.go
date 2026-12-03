package dane_test

import (
	"bytes"
	"crypto/tls"
	"net"
	"strings"
	"testing"

	dane "formal.local/w04-f7a0b3d236"
)

// gsbPipeTLSHandshake runs a real TLS handshake over an in-memory net.Pipe
// with the given client config and a server presenting the PKI chain. It
// returns the client ConnectionState when the client handshake succeeds.
func gsbPipeTLSHandshake(t *testing.T, pki *gsbPKI, clientConfig *tls.Config) (*tls.ConnectionState, error) {
	t.Helper()
	clientPipe, serverPipe := net.Pipe()

	serverConfig := &tls.Config{
		Certificates: []tls.Certificate{{
			Certificate: [][]byte{pki.leafCert.Raw, pki.intCert.Raw, pki.rootCert.Raw},
			PrivateKey:  pki.leafKey,
		}},
	}
	serverTLS := tls.Server(serverPipe, serverConfig)
	clientTLS := tls.Client(clientPipe, clientConfig)

	serverErr := make(chan error, 1)
	go func() {
		serverErr <- serverTLS.Handshake()
	}()

	clientErr := clientTLS.Handshake()
	if clientErr != nil {
		_ = clientPipe.Close()
		_ = serverPipe.Close()
		<-serverErr
		return nil, clientErr
	}
	state := clientTLS.ConnectionState()
	serverHandshakeErr := <-serverErr
	// Close the raw in-memory pipes. Calling tls.Conn.Close here would try
	// to send close_notify and block on the unread pipe until its 5s write
	// deadline, since the server handshake goroutine has already exited.
	_ = clientPipe.Close()
	_ = serverPipe.Close()
	if serverHandshakeErr != nil {
		return nil, serverHandshakeErr
	}
	return &state, nil
}

// TestTLSEndToEndDANEEEOverPipe verifies the documented
// InsecureSkipVerify + VerifyConnection wiring: a DANE-EE(3) SPKI/SHA-256
// pin authenticates a real TLS handshake carrying the generated chain.
func TestTLSEndToEndDANEEEOverPipe(t *testing.T) {
	pki := newGSBPKI(t, "e2ee")
	recordSet := gsbSecureSet(pki.owner(), gsbTLSARecord(t, pki.leafCert,
		dane.UsageDANEEE, dane.SelectorSPKI, dane.MatchingSHA256))

	clientConfig := &tls.Config{
		ServerName:         pki.serverName(),
		InsecureSkipVerify: true, // DANE layer owns the trust decision
		VerifyConnection: func(state tls.ConnectionState) error {
			_, err := dane.VerifyTLSConnection(recordSet, state, dane.Options{})
			return err
		},
	}
	state, err := gsbPipeTLSHandshake(t, pki, clientConfig)
	if err != nil {
		t.Fatalf("DANE-EE TLS handshake failed: %v", err)
	}
	if !state.HandshakeComplete || len(state.PeerCertificates) == 0 {
		t.Fatalf("unexpected connection state: %+v", state)
	}
	if got := state.PeerCertificates[0].Raw; !bytes.Equal(got, pki.leafCert.Raw) {
		t.Fatal("handshake presented a different leaf certificate")
	}
}

// TestTLSEndToEndPKIXEEWithNormalVerificationOverPipe exercises the coexistence
// of Go's normal PKIX verification (RootCAs) and a PKIX-EE(1) TLSA check in
// VerifyConnection.
func TestTLSEndToEndPKIXEEWithNormalVerificationOverPipe(t *testing.T) {
	pki := newGSBPKI(t, "e2pkix")
	recordSet := gsbSecureSet(pki.owner(), gsbTLSARecord(t, pki.leafCert,
		dane.UsagePKIXEE, dane.SelectorCertificate, dane.MatchingSHA256))

	clientConfig := &tls.Config{
		ServerName: pki.serverName(),
		RootCAs:    pki.rootsPool(),
		VerifyConnection: func(state tls.ConnectionState) error {
			_, err := dane.VerifyTLSConnection(recordSet, state, dane.Options{
				Roots: pki.rootsPool(),
			})
			return err
		},
	}
	if _, err := gsbPipeTLSHandshake(t, pki, clientConfig); err != nil {
		t.Fatalf("PKIX-EE TLS handshake failed: %v", err)
	}
}

// TestTLSEndToEndDANEMismatchAbortsHandshake proves a mismatched secure TLSA
// binding aborts the real TLS handshake via the VerifyConnection error.
func TestTLSEndToEndDANEMismatchAbortsHandshake(t *testing.T) {
	pinned := newGSBPKI(t, "e2bad")
	rogue := newGSBPKI(t, "e2bad")
	mismatch := gsbSecureSet(pinned.owner(), gsbTLSARecord(t, pinned.leafCert,
		dane.UsageDANEEE, dane.SelectorCertificate, dane.MatchingExact))

	clientConfig := &tls.Config{
		ServerName:         pinned.serverName(),
		InsecureSkipVerify: true,
		VerifyConnection: func(state tls.ConnectionState) error {
			_, err := dane.VerifyTLSConnection(mismatch, state, dane.Options{})
			return err
		},
	}
	_, err := gsbPipeTLSHandshake(t, rogue, clientConfig)
	if err == nil {
		t.Fatal("handshake with mismatched DANE binding must fail")
	}
	if !strings.Contains(err.Error(), "dane") {
		t.Fatalf("handshake error should originate from the DANE verifier, got: %v", err)
	}
}
