package csmssecurity

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"errors"
	"strings"
	"testing"
	"time"
)

func TestNegotiateTransportProfile2(t *testing.T) {
	record, err := newCredentialRecord("CP-001", "station", "password", MinPBKDF2Iterations)
	if err != nil {
		t.Fatal(err)
	}
	store := NewCredentialStore()
	if err := store.Add(record); err != nil {
		t.Fatal(err)
	}
	policy := DefaultTransportPolicy()
	policy.BasicAuthenticator = store

	decision, err := NegotiateTransport(policy, TransportRequest{
		StationID:    "CP-001",
		Subprotocols: []string{"ocpp1.6, " + OCPP201Subprotocol},
		TLS: &tls.ConnectionState{
			Version:           tls.VersionTLS12,
			HandshakeComplete: true,
			CipherSuite:       tls.TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
		},
		Authorization: "Basic " + base64.StdEncoding.EncodeToString([]byte("station:password")),
	})
	if err != nil {
		t.Fatal(err)
	}
	if decision.Profile != Profile2 || decision.Subprotocol != OCPP201Subprotocol || decision.BasicUsername != "station" {
		t.Fatalf("unexpected decision: %+v", decision)
	}
}

func TestNegotiateTransportProfile3(t *testing.T) {
	now := time.Now()
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	clientCert, _ := makeClientCertificate(t, root, rootKey, "CP-003", now.Add(-time.Minute), now.Add(time.Hour))
	roots := x509.NewCertPool()
	roots.AddCert(root)

	policy := DefaultTransportPolicy()
	policy.MinProfile = Profile3
	policy.ClientRoots = roots
	decision, err := NegotiateTransport(policy, TransportRequest{
		StationID:    "CP-003",
		Subprotocols: []string{OCPP201Subprotocol},
		TLS: &tls.ConnectionState{
			Version:           tls.VersionTLS13,
			HandshakeComplete: true,
			CipherSuite:       tls.TLS_AES_128_GCM_SHA256,
			PeerCertificates:  []*x509.Certificate{clientCert},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	if decision.Profile != Profile3 || decision.ClientCertificate == nil || decision.ClientCertificate.Subject.CommonName != "CP-003" {
		t.Fatalf("unexpected decision: %+v", decision)
	}
}

func TestNegotiateTransportRejectsDowngradeAndFallback(t *testing.T) {
	now := time.Now()
	root, _ := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	roots := x509.NewCertPool()
	roots.AddCert(root)

	record, err := newCredentialRecord("CP-003", "station", "password", MinPBKDF2Iterations)
	if err != nil {
		t.Fatal(err)
	}
	store := NewCredentialStore()
	if err := store.Add(record); err != nil {
		t.Fatal(err)
	}
	policy := DefaultTransportPolicy()
	policy.MinProfile = Profile3
	policy.ClientRoots = roots
	policy.BasicAuthenticator = store

	_, err = NegotiateTransport(policy, TransportRequest{
		StationID:    "CP-003",
		Subprotocols: []string{OCPP201Subprotocol},
		TLS: &tls.ConnectionState{
			Version:           tls.VersionTLS13,
			HandshakeComplete: true,
			CipherSuite:       tls.TLS_AES_128_GCM_SHA256,
		},
		Authorization: "Basic " + base64.StdEncoding.EncodeToString([]byte("station:password")),
	})
	if !errors.Is(err, ErrSecurityDowngrade) {
		t.Fatalf("minimum-profile downgrade error = %v, want ErrSecurityDowngrade", err)
	}

	rogueRoot, rogueKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	rogueCert, _ := makeClientCertificate(t, rogueRoot, rogueKey, "CP-003", now.Add(-time.Minute), now.Add(time.Hour))
	_, err = NegotiateTransport(policy, TransportRequest{
		StationID:    "CP-003",
		Subprotocols: []string{OCPP201Subprotocol},
		TLS: &tls.ConnectionState{
			Version:           tls.VersionTLS13,
			HandshakeComplete: true,
			CipherSuite:       tls.TLS_AES_128_GCM_SHA256,
			PeerCertificates:  []*x509.Certificate{rogueCert},
		},
		Authorization: "Basic " + base64.StdEncoding.EncodeToString([]byte("station:password")),
	})
	if !errors.Is(err, ErrClientCertificate) {
		t.Fatalf("invalid-certificate fallback error = %v, want ErrClientCertificate", err)
	}
}

func TestNegotiateTransportRejectsInsecureTransport(t *testing.T) {
	record, err := newCredentialRecord("CP-001", "station", "password", MinPBKDF2Iterations)
	if err != nil {
		t.Fatal(err)
	}
	store := NewCredentialStore()
	if err := store.Add(record); err != nil {
		t.Fatal(err)
	}
	policy := DefaultTransportPolicy()
	policy.BasicAuthenticator = store
	auth := "Basic " + base64.StdEncoding.EncodeToString([]byte("station:password"))

	tests := []struct {
		name string
		tls  *tls.ConnectionState
	}{
		{"missing TLS", nil},
		{"incomplete handshake", &tls.ConnectionState{Version: tls.VersionTLS13, CipherSuite: tls.TLS_AES_128_GCM_SHA256}},
		{"TLS 1.1", &tls.ConnectionState{Version: tls.VersionTLS11, HandshakeComplete: true, CipherSuite: tls.TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256}},
		{"weak CBC suite", &tls.ConnectionState{Version: tls.VersionTLS12, HandshakeComplete: true, CipherSuite: tls.TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA}},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			_, err := NegotiateTransport(policy, TransportRequest{
				StationID:     "CP-001",
				Subprotocols:  []string{OCPP201Subprotocol},
				TLS:           test.tls,
				Authorization: auth,
			})
			if !errors.Is(err, ErrInsecureTransport) {
				t.Fatalf("error = %v, want ErrInsecureTransport", err)
			}
		})
	}
}

func TestNegotiateTransportRejectsBadOffersAndCredentials(t *testing.T) {
	record, err := newCredentialRecord("CP-001", "station", "password", MinPBKDF2Iterations)
	if err != nil {
		t.Fatal(err)
	}
	store := NewCredentialStore()
	if err := store.Add(record); err != nil {
		t.Fatal(err)
	}
	policy := DefaultTransportPolicy()
	policy.BasicAuthenticator = store
	tlsState := &tls.ConnectionState{
		Version:           tls.VersionTLS12,
		HandshakeComplete: true,
		CipherSuite:       tls.TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
	}
	badAuth := "Basic " + base64.StdEncoding.EncodeToString([]byte("station:wrong"))

	tests := []struct {
		name string
		req  TransportRequest
		want error
	}{
		{"legacy protocol only", TransportRequest{StationID: "CP-001", Subprotocols: []string{OCPP16Subprotocol}, TLS: tlsState, Authorization: badAuth}, ErrSubprotocol},
		{"missing protocol", TransportRequest{StationID: "CP-001", Subprotocols: []string{"ocpp2.0"}, TLS: tlsState, Authorization: badAuth}, ErrSubprotocol},
		{"wrong password", TransportRequest{StationID: "CP-001", Subprotocols: []string{OCPP201Subprotocol}, TLS: tlsState, Authorization: badAuth}, ErrAuthentication},
		{"malformed authorization", TransportRequest{StationID: "CP-001", Subprotocols: []string{OCPP201Subprotocol}, TLS: tlsState, Authorization: "Basic !!!"}, ErrAuthentication},
		{"empty station", TransportRequest{StationID: "", Subprotocols: []string{OCPP201Subprotocol}, TLS: tlsState, Authorization: badAuth}, ErrInvalidInput},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			_, err := NegotiateTransport(policy, test.req)
			if !errors.Is(err, test.want) {
				t.Fatalf("error = %v, want %v", err, test.want)
			}
		})
	}
}

func TestNegotiateTransportBindsCertificateIdentity(t *testing.T) {
	now := time.Now()
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	clientCert, _ := makeClientCertificate(t, root, rootKey, "CP-OTHER", now.Add(-time.Minute), now.Add(time.Hour))
	roots := x509.NewCertPool()
	roots.AddCert(root)
	policy := DefaultTransportPolicy()
	policy.MinProfile = Profile3
	policy.ClientRoots = roots

	_, err := NegotiateTransport(policy, TransportRequest{
		StationID:    "CP-001",
		Subprotocols: []string{OCPP201Subprotocol},
		TLS: &tls.ConnectionState{
			Version:           tls.VersionTLS13,
			HandshakeComplete: true,
			CipherSuite:       tls.TLS_AES_128_GCM_SHA256,
			PeerCertificates:  []*x509.Certificate{clientCert},
		},
	})
	if !errors.Is(err, ErrClientCertificate) {
		t.Fatalf("identity mismatch error = %v, want ErrClientCertificate", err)
	}
}

func TestNegotiateTransportEnforcesActiveCertificateState(t *testing.T) {
	now := time.Date(2026, 12, 4, 12, 0, 0, 0, time.UTC)
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	ca, err := NewCertificateAuthorityWithClock(root, rootKey, func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	manager, err := NewCertificateManagerWithConfig(ca, CertificateManagerConfig{
		Validity: 24 * time.Hour,
		Now:      func() time.Time { return now },
	})
	if err != nil {
		t.Fatal(err)
	}
	_, deviceKey, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	issued, err := manager.Issue("CP-001", makeCSR(t, "CP-001", deviceKey))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := manager.Activate("CP-001"); err != nil {
		t.Fatal(err)
	}

	policy := DefaultTransportPolicy()
	policy.MinProfile = Profile3
	policy.ClientRoots = ca.RootPool()
	policy.ActiveCertificateVerifier = manager
	policy.Now = func() time.Time { return now }
	request := TransportRequest{
		StationID:    "CP-001",
		Subprotocols: []string{OCPP201Subprotocol},
		TLS: &tls.ConnectionState{
			Version:           tls.VersionTLS13,
			HandshakeComplete: true,
			CipherSuite:       tls.TLS_AES_128_GCM_SHA256,
			PeerCertificates:  []*x509.Certificate{issued.Certificate},
		},
	}
	if _, err := NegotiateTransport(policy, request); err != nil {
		t.Fatalf("active certificate was rejected: %v", err)
	}
	if _, err := manager.Revoke("CP-001"); err != nil {
		t.Fatal(err)
	}
	if _, err := NegotiateTransport(policy, request); !errors.Is(err, ErrClientCertificate) {
		t.Fatalf("revoked certificate transport error = %v, want ErrClientCertificate", err)
	}
}

func TestTransportPolicyValidation(t *testing.T) {
	tests := []struct {
		name   string
		policy TransportPolicy
	}{
		{"zero value", TransportPolicy{}},
		{"profile 1", TransportPolicy{MinProfile: Profile1, MaxProfile: Profile2}},
		{"max below min", TransportPolicy{MinProfile: Profile3, MaxProfile: Profile2}},
		{"profile 3 without roots", TransportPolicy{MinProfile: Profile3, MaxProfile: Profile3}},
		{"old TLS minimum", TransportPolicy{MinProfile: Profile2, MaxProfile: Profile3, MinTLSVersion: tls.VersionTLS11}},
		{"empty cipher list", TransportPolicy{MinProfile: Profile2, MaxProfile: Profile3, AllowedCipherSuites: []uint16{}}},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if err := test.policy.Validate(); !errors.Is(err, ErrInvalidConfiguration) {
				t.Fatalf("Validate error = %v, want ErrInvalidConfiguration", err)
			}
		})
	}
}

func TestCertificateBindsDNSSAN(t *testing.T) {
	now := time.Now()
	root, rootKey := makeRootCA(t, now.Add(-time.Hour), now.Add(48*time.Hour))
	clientCert, _ := makeClientCertificate(t, root, rootKey, "", now.Add(-time.Minute), now.Add(time.Hour))
	clientCert.DNSNames = []string{"CP-DNS"}
	if !certificateBindsIdentity(clientCert, "CP-DNS") {
		t.Fatal("DNS identity binding was not recognized")
	}
	if certificateBindsIdentity(clientCert, "CP-OTHER") {
		t.Fatal("unrelated station identity matched")
	}

	clientCert.Subject.CommonName = "CP-OTHER"
	clientCert.DNSNames = []string{"CP-DNS"}
	if certificateBindsIdentity(clientCert, "CP-DNS") {
		t.Fatal("SAN was allowed to override a conflicting common name")
	}
}

func TestTransportErrorsAreDiagnosable(t *testing.T) {
	err := fmtWrap(ErrSubprotocol, "legacy")
	if !IsOCPPSubprotocolError(err) {
		t.Fatal("wrapped subprotocol error was not diagnosable")
	}
	if !strings.Contains(err.Error(), "legacy") {
		t.Fatalf("error lost diagnostic context: %v", err)
	}
}

func fmtWrap(target error, message string) error {
	return errors.Join(target, errors.New(message))
}
