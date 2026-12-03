package csmssecurity

import (
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"strings"
	"time"
)

const (
	// OCPP201Subprotocol is the WebSocket subprotocol required by OCPP 2.0.1.
	OCPP201Subprotocol = "ocpp2.0.1"

	// OCPP16Subprotocol is recognized only so a legacy offer can be rejected
	// explicitly in diagnostics. It is never negotiated by this package.
	OCPP16Subprotocol = "ocpp1.6"
)

// SecurityProfile identifies an OCPP transport security profile.
type SecurityProfile uint8

const (
	// Profile1 is plaintext WebSocket with Basic authentication. It is
	// intentionally unsupported by the CSMS gateway policy.
	Profile1 SecurityProfile = 1

	// Profile2 requires TLS and a verified Basic credential.
	Profile2 SecurityProfile = 2

	// Profile3 requires mutually authenticated TLS with a device certificate
	// bound to the station identity.
	Profile3 SecurityProfile = 3
)

func (p SecurityProfile) String() string {
	switch p {
	case Profile1:
		return "security-profile-1"
	case Profile2:
		return "security-profile-2"
	case Profile3:
		return "security-profile-3"
	default:
		return fmt.Sprintf("security-profile-%d", uint8(p))
	}
}

// RecommendedTLSCipherSuites returns the AEAD cipher suites accepted by a
// policy that leaves AllowedCipherSuites unset. The returned slice is a copy.
func RecommendedTLSCipherSuites() []uint16 {
	return append([]uint16(nil), recommendedTLSCipherSuites...)
}

var recommendedTLSCipherSuites = []uint16{
	tls.TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
	tls.TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
	tls.TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
	tls.TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
	tls.TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
	tls.TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
	tls.TLS_AES_128_GCM_SHA256,
	tls.TLS_AES_256_GCM_SHA384,
	tls.TLS_CHACHA20_POLY1305_SHA256,
}

// TransportPolicy defines the minimum transport posture accepted by the
// gateway. A zero-value policy is invalid; start with DefaultTransportPolicy
// and adjust the fields that apply to the deployment.
type TransportPolicy struct {
	// MinProfile prevents a station from using a lower profile. Set it to
	// Profile3 for stations whose certificate-based identity is mandatory.
	MinProfile SecurityProfile
	// MaxProfile limits the strongest profile this endpoint accepts. It must
	// be Profile2 or Profile3.
	MaxProfile SecurityProfile

	// MinTLSVersion defaults to TLS 1.2. TLS 1.2 with non-AEAD suites is
	// rejected even when the protocol version itself is acceptable.
	MinTLSVersion uint16
	// AllowedCipherSuites overrides the AEAD default when non-nil. An empty,
	// non-nil slice rejects every cipher suite.
	AllowedCipherSuites []uint16

	// BasicAuthenticator verifies Profile 2 credentials. A nil authenticator
	// makes Profile 2 fail closed.
	BasicAuthenticator BasicAuthenticator

	// ClientRoots contains the trust anchors for Profile 3 device
	// certificates. It is mandatory when MinProfile is Profile3.
	ClientRoots *x509.CertPool

	// ActiveCertificateVerifier optionally enforces certificate lifecycle
	// state after chain verification. Set this to a *CertificateManager so a
	// superseded or revoked certificate is rejected even if its CA signature
	// is still cryptographically valid.
	ActiveCertificateVerifier ActiveCertificateVerifier

	// Now is used for certificate validity checks. It defaults to time.Now.
	Now func() time.Time
}

// ActiveCertificateVerifier checks whether a device certificate is the
// current one authorized by the credential state machine.
type ActiveCertificateVerifier interface {
	VerifyActiveCertificate(deviceID string, der []byte) (*x509.Certificate, error)
}

// DefaultTransportPolicy returns the strict baseline used by a new CSMS
// gateway: TLS 1.2 or newer, AEAD-only cipher suites, OCPP 2.0.1 only,
// Security Profile 2 or 3.
func DefaultTransportPolicy() TransportPolicy {
	return TransportPolicy{
		MinProfile:    Profile2,
		MaxProfile:    Profile3,
		MinTLSVersion: tls.VersionTLS12,
	}
}

// Validate checks policy invariants. It is called automatically by
// NegotiateTransport.
func (p TransportPolicy) Validate() error {
	if p.MinProfile < Profile2 || p.MinProfile > Profile3 {
		return fmt.Errorf("%w: minimum profile must be Profile2 or Profile3", ErrInvalidConfiguration)
	}
	if p.MaxProfile < p.MinProfile || p.MaxProfile > Profile3 {
		return fmt.Errorf("%w: maximum profile must be between minimum profile and Profile3", ErrInvalidConfiguration)
	}
	if p.MinTLSVersion != 0 && p.MinTLSVersion < tls.VersionTLS12 {
		return fmt.Errorf("%w: TLS 1.0 and 1.1 are not permitted", ErrInvalidConfiguration)
	}
	if p.MinProfile == Profile3 && p.ClientRoots == nil {
		return fmt.Errorf("%w: Profile3 requires client certificate trust roots", ErrInvalidConfiguration)
	}
	if p.AllowedCipherSuites != nil && len(p.AllowedCipherSuites) == 0 {
		return fmt.Errorf("%w: no TLS cipher suites are allowed", ErrInvalidConfiguration)
	}
	return nil
}

// TransportRequest is the security-relevant portion of a WebSocket upgrade.
type TransportRequest struct {
	StationID     string
	Subprotocols  []string
	TLS           *tls.ConnectionState
	Authorization string
}

// TransportDecision records the profile and identity accepted by
// NegotiateTransport.
type TransportDecision struct {
	Profile           SecurityProfile
	Subprotocol       string
	BasicUsername     string
	ClientCertificate *x509.Certificate
}

// NegotiateTransport enforces OCPP 2.0.1 and Security Profile 2/3 transport
// requirements.
//
// It fails closed instead of trying another authentication mode after a
// client certificate is presented but invalid. That prevents a failed Profile
// 3 attempt from silently degrading to Profile 2 Basic authentication.
func NegotiateTransport(policy TransportPolicy, request TransportRequest) (TransportDecision, error) {
	if err := policy.Validate(); err != nil {
		return TransportDecision{}, err
	}
	if err := validateStationID(request.StationID); err != nil {
		return TransportDecision{}, err
	}

	subprotocol, ok := selectOCPPSubprotocol(request.Subprotocols)
	if !ok {
		return TransportDecision{}, fmt.Errorf("%w: offer must contain %q", ErrSubprotocol, OCPP201Subprotocol)
	}

	if request.TLS == nil {
		return TransportDecision{}, fmt.Errorf("%w: TLS is required for %s", ErrInsecureTransport, policy.MinProfile)
	}
	if !request.TLS.HandshakeComplete {
		return TransportDecision{}, fmt.Errorf("%w: TLS handshake is incomplete", ErrInsecureTransport)
	}

	minTLS := policy.MinTLSVersion
	if minTLS == 0 {
		minTLS = tls.VersionTLS12
	}
	if request.TLS.Version < minTLS {
		return TransportDecision{}, fmt.Errorf("%w: negotiated TLS version 0x%x is below 0x%x", ErrInsecureTransport, request.TLS.Version, minTLS)
	}
	if !policy.allowsCipherSuite(request.TLS.CipherSuite) {
		return TransportDecision{}, fmt.Errorf("%w: negotiated cipher suite 0x%x is not allowed", ErrInsecureTransport, request.TLS.CipherSuite)
	}

	now := time.Now
	if policy.Now != nil {
		now = policy.Now
	}

	if len(request.TLS.PeerCertificates) > 0 && policy.MaxProfile >= Profile3 {
		leaf, err := verifyDeviceClientCertificate(policy.ClientRoots, request.TLS, request.StationID, now())
		if err != nil {
			return TransportDecision{}, err
		}
		if policy.ActiveCertificateVerifier != nil {
			active, err := policy.ActiveCertificateVerifier.VerifyActiveCertificate(request.StationID, leaf.Raw)
			if err != nil {
				return TransportDecision{}, fmt.Errorf("%w: %v", ErrClientCertificate, err)
			}
			leaf = active
		}
		return TransportDecision{
			Profile:           Profile3,
			Subprotocol:       subprotocol,
			ClientCertificate: leaf,
		}, nil
	}

	if policy.MinProfile == Profile3 {
		return TransportDecision{}, fmt.Errorf("%w: a verified device certificate is required for Profile3", ErrSecurityDowngrade)
	}

	if policy.BasicAuthenticator == nil {
		return TransportDecision{}, fmt.Errorf("%w: no Basic authenticator is configured", ErrAuthentication)
	}
	username, password, err := ParseBasicAuthorization(request.Authorization)
	if err != nil {
		return TransportDecision{}, err
	}
	if !policy.BasicAuthenticator.Authenticate(request.StationID, username, password) {
		return TransportDecision{}, fmt.Errorf("%w: Basic credential rejected", ErrAuthentication)
	}

	return TransportDecision{
		Profile:       Profile2,
		Subprotocol:   subprotocol,
		BasicUsername: username,
	}, nil
}

func (p TransportPolicy) allowsCipherSuite(cipherSuite uint16) bool {
	allowed := p.AllowedCipherSuites
	if allowed == nil {
		allowed = recommendedTLSCipherSuites
	}
	for _, candidate := range allowed {
		if candidate == cipherSuite {
			return true
		}
	}
	return false
}

func selectOCPPSubprotocol(offered []string) (string, bool) {
	for _, raw := range offered {
		for _, token := range strings.Split(raw, ",") {
			if strings.TrimSpace(token) == OCPP201Subprotocol {
				return OCPP201Subprotocol, true
			}
		}
	}
	return "", false
}

func verifyDeviceClientCertificate(roots *x509.CertPool, state *tls.ConnectionState, stationID string, now time.Time) (*x509.Certificate, error) {
	if len(state.PeerCertificates) == 0 {
		return nil, fmt.Errorf("%w: no device certificate presented", ErrClientCertificate)
	}
	if roots == nil {
		return nil, fmt.Errorf("%w: no client trust roots configured", ErrClientCertificate)
	}

	leaf := state.PeerCertificates[0]
	if leaf == nil {
		return nil, fmt.Errorf("%w: empty device certificate", ErrClientCertificate)
	}
	if leaf.IsCA {
		return nil, fmt.Errorf("%w: device certificate must not be a CA", ErrClientCertificate)
	}

	intermediates := x509.NewCertPool()
	for _, cert := range state.PeerCertificates[1:] {
		if cert != nil {
			intermediates.AddCert(cert)
		}
	}
	chains, err := leaf.Verify(x509.VerifyOptions{
		Roots:         roots,
		Intermediates: intermediates,
		KeyUsages:     []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth},
		CurrentTime:   now,
	})
	if err != nil {
		return nil, fmt.Errorf("%w: certificate chain verification failed: %v", ErrClientCertificate, err)
	}
	if len(chains) == 0 {
		return nil, fmt.Errorf("%w: no verified certificate chain", ErrClientCertificate)
	}
	if !certificateBindsIdentity(leaf, stationID) {
		return nil, fmt.Errorf("%w: certificate identity does not match station %q", ErrClientCertificate, stationID)
	}
	return leaf, nil
}

func certificateBindsIdentity(cert *x509.Certificate, stationID string) bool {
	if cert.Subject.CommonName != "" {
		return cert.Subject.CommonName == stationID
	}
	for _, dnsName := range cert.DNSNames {
		if dnsName == stationID {
			return true
		}
	}
	for _, uri := range cert.URIs {
		if uri != nil && uri.String() == stationID {
			return true
		}
	}
	return false
}

func validateStationID(stationID string) error {
	if stationID == "" {
		return fmt.Errorf("%w: station identity is empty", ErrInvalidInput)
	}
	if len(stationID) > maxIdentityLength {
		return fmt.Errorf("%w: station identity is too long", ErrInvalidInput)
	}
	if strings.ContainsAny(stationID, "\x00\r\n") {
		return fmt.Errorf("%w: station identity contains control characters", ErrInvalidInput)
	}
	return nil
}

// IsOCPPSubprotocolError reports whether err was caused by a missing or
// unsupported WebSocket subprotocol. It is a convenience for gateway
// diagnostics.
func IsOCPPSubprotocolError(err error) bool {
	return errors.Is(err, ErrSubprotocol)
}
