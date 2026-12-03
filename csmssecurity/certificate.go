package csmssecurity

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"fmt"
	"math/big"
	"net"
	"net/url"
	"time"
)

var rotationProofDomain = []byte("csmssecurity/certificate-rotation-proof/v1\x00")

// IssuedCertificate is the result of a successful CSR signature.
type IssuedCertificate struct {
	Certificate *x509.Certificate
	DER         []byte
}

// CertificateAuthority issues client-auth device certificates from a
// trusted CA key. It never copies requested CA constraints or key usages from
// a CSR.
type CertificateAuthority struct {
	root   *x509.Certificate
	signer crypto.Signer
	now    func() time.Time
}

// NewCertificateAuthority validates a CA certificate and matching signer.
func NewCertificateAuthority(root *x509.Certificate, signer crypto.Signer) (*CertificateAuthority, error) {
	return NewCertificateAuthorityWithClock(root, signer, time.Now)
}

// NewCertificateAuthorityWithClock is NewCertificateAuthority with an
// injectable clock for deterministic certificate validity tests.
func NewCertificateAuthorityWithClock(root *x509.Certificate, signer crypto.Signer, now func() time.Time) (*CertificateAuthority, error) {
	if root == nil || signer == nil {
		return nil, fmt.Errorf("%w: CA certificate and signer are required", ErrInvalidConfiguration)
	}
	if now == nil {
		now = time.Now
	}
	if !root.BasicConstraintsValid || !root.IsCA {
		return nil, fmt.Errorf("%w: root certificate is not a CA", ErrInvalidConfiguration)
	}
	if root.KeyUsage != 0 && root.KeyUsage&x509.KeyUsageCertSign == 0 {
		return nil, fmt.Errorf("%w: root certificate cannot sign certificates", ErrInvalidConfiguration)
	}
	if root.Raw == nil || len(root.Raw) == 0 {
		return nil, fmt.Errorf("%w: root certificate has no DER encoding", ErrInvalidConfiguration)
	}
	if !publicKeysEqual(root.PublicKey, signer.Public()) {
		return nil, fmt.Errorf("%w: CA signer does not match the root certificate", ErrInvalidConfiguration)
	}
	if current := now(); current.Before(root.NotBefore) || current.After(root.NotAfter) {
		return nil, fmt.Errorf("%w: root certificate is outside its validity interval", ErrInvalidConfiguration)
	}

	return &CertificateAuthority{
		root:   root,
		signer: signer,
		now:    now,
	}, nil
}

// RootPool returns a fresh pool containing only this CA trust anchor.
func (ca *CertificateAuthority) RootPool() *x509.CertPool {
	if ca == nil || ca.root == nil {
		return nil
	}
	pool := x509.NewCertPool()
	pool.AddCert(ca.root)
	return pool
}

// IssueCSR validates a CSR and signs a client-auth device certificate. The
// CSR subject common name must exactly match deviceID.
func (ca *CertificateAuthority) IssueCSR(csrBytes []byte, deviceID string, validity time.Duration) (*IssuedCertificate, error) {
	if ca == nil || ca.root == nil || ca.signer == nil {
		return nil, fmt.Errorf("%w: uninitialized certificate authority", ErrInvalidConfiguration)
	}
	if err := validateStationID(deviceID); err != nil {
		return nil, err
	}
	if validity <= 0 {
		return nil, fmt.Errorf("%w: certificate validity must be positive", ErrInvalidConfiguration)
	}

	csr, err := parseCertificateRequest(csrBytes)
	if err != nil {
		return nil, err
	}
	if err := csr.CheckSignature(); err != nil {
		return nil, fmt.Errorf("%w: CSR signature is invalid: %v", ErrCertificateIssuance, err)
	}
	if csr.Subject.CommonName != deviceID {
		return nil, fmt.Errorf("%w: CSR common name does not match device identity", ErrCertificateIssuance)
	}
	if err := validateCSRIdentities(csr, deviceID); err != nil {
		return nil, err
	}
	if err := validateDevicePublicKey(csr.PublicKey); err != nil {
		return nil, err
	}

	now := ca.now()
	if now.Before(ca.root.NotBefore) || now.After(ca.root.NotAfter) {
		return nil, fmt.Errorf("%w: CA root is outside its validity interval", ErrCertificateExpired)
	}
	notBefore := now.Add(-time.Minute)
	if notBefore.Before(ca.root.NotBefore) {
		notBefore = ca.root.NotBefore
	}
	notAfter := now.Add(validity)
	if notAfter.After(ca.root.NotAfter) {
		notAfter = ca.root.NotAfter
	}
	if !notAfter.After(notBefore) {
		return nil, fmt.Errorf("%w: requested validity is outside the CA lifetime", ErrCertificateExpired)
	}

	serial, err := randomSerialNumber()
	if err != nil {
		return nil, fmt.Errorf("%w: cannot generate certificate serial: %v", ErrCertificateIssuance, err)
	}
	publicDER, err := x509.MarshalPKIXPublicKey(csr.PublicKey)
	if err != nil {
		return nil, fmt.Errorf("%w: unsupported device public key: %v", ErrCertificateIssuance, err)
	}
	subjectKeyID := sha256.Sum256(publicDER)

	template := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               csr.Subject,
		DNSNames:              append([]string(nil), csr.DNSNames...),
		EmailAddresses:        append([]string(nil), csr.EmailAddresses...),
		IPAddresses:           append([]net.IP(nil), csr.IPAddresses...),
		URIs:                  append([]*url.URL(nil), csr.URIs...),
		NotBefore:             notBefore,
		NotAfter:              notAfter,
		KeyUsage:              x509.KeyUsageDigitalSignature,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth},
		BasicConstraintsValid: true,
		IsCA:                  false,
		SubjectKeyId:          subjectKeyID[:20],
		AuthorityKeyId:        append([]byte(nil), ca.root.SubjectKeyId...),
	}

	der, err := x509.CreateCertificate(rand.Reader, template, ca.root, csr.PublicKey, ca.signer)
	if err != nil {
		return nil, fmt.Errorf("%w: signing failed: %v", ErrCertificateIssuance, err)
	}
	leaf, err := x509.ParseCertificate(der)
	if err != nil {
		return nil, fmt.Errorf("%w: issued certificate is malformed: %v", ErrCertificateIssuance, err)
	}
	if err := validateLeafAgainstRoot(leaf, ca.root, deviceID, now); err != nil {
		return nil, err
	}
	return &IssuedCertificate{Certificate: leaf, DER: append([]byte(nil), der...)}, nil
}

// ValidateDeviceCertificate validates a DER-encoded device certificate
// against supplied trust roots and binds it to deviceID. It is exported for
// callers that persist certificates separately from the state manager.
func ValidateDeviceCertificate(der []byte, roots *x509.CertPool, deviceID string, now time.Time) (*x509.Certificate, error) {
	if len(der) == 0 {
		return nil, fmt.Errorf("%w: empty certificate", ErrInvalidInput)
	}
	if roots == nil {
		return nil, fmt.Errorf("%w: trust roots are required", ErrInvalidConfiguration)
	}
	if now.IsZero() {
		now = time.Now()
	}
	leaf, err := x509.ParseCertificate(der)
	if err != nil {
		return nil, fmt.Errorf("%w: malformed certificate: %v", ErrClientCertificate, err)
	}
	chains, err := leaf.Verify(x509.VerifyOptions{
		Roots:       roots,
		KeyUsages:   []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth},
		CurrentTime: now,
	})
	if err != nil {
		if errCertificateExpired(err) {
			return nil, fmt.Errorf("%w: %v", ErrCertificateExpired, err)
		}
		return nil, fmt.Errorf("%w: certificate chain verification failed: %v", ErrClientCertificate, err)
	}
	if len(chains) == 0 {
		return nil, fmt.Errorf("%w: no verified certificate chain", ErrClientCertificate)
	}
	if !certificateBindsIdentity(leaf, deviceID) {
		return nil, fmt.Errorf("%w: certificate identity does not match %q", ErrClientCertificate, deviceID)
	}
	return leaf, nil
}

// CertificateRotationProofMessage returns the canonical bytes that the device
// must sign with its currently active private key before rotating. The
// challenge is one-time and is issued by CertificateManager.RotationChallenge.
func CertificateRotationProofMessage(deviceID, oldSerial string, newPublicKeyDER, challenge []byte) ([]byte, error) {
	if deviceID == "" || oldSerial == "" || len(newPublicKeyDER) == 0 || len(challenge) < 16 {
		return nil, fmt.Errorf("%w: incomplete rotation proof fields", ErrInvalidInput)
	}
	message := append([]byte(nil), rotationProofDomain...)
	var err error
	message, err = appendWireString(message, deviceID)
	if err != nil {
		return nil, err
	}
	message, err = appendWireString(message, oldSerial)
	if err != nil {
		return nil, err
	}
	message, err = appendWireString(message, string(newPublicKeyDER))
	if err != nil {
		return nil, err
	}
	message, err = appendWireString(message, string(challenge))
	if err != nil {
		return nil, err
	}
	return message, nil
}

func parseCertificateRequest(input []byte) (*x509.CertificateRequest, error) {
	der := input
	if block, _ := pem.Decode(input); block != nil {
		if block.Type != "CERTIFICATE REQUEST" && block.Type != "NEW CERTIFICATE REQUEST" {
			return nil, fmt.Errorf("%w: PEM block is not a certificate request", ErrCertificateIssuance)
		}
		der = block.Bytes
	}
	csr, err := x509.ParseCertificateRequest(der)
	if err != nil {
		return nil, fmt.Errorf("%w: malformed CSR: %v", ErrCertificateIssuance, err)
	}
	return csr, nil
}

func validateDevicePublicKey(publicKey crypto.PublicKey) error {
	switch key := publicKey.(type) {
	case ed25519.PublicKey:
		if len(key) != ed25519.PublicKeySize {
			return fmt.Errorf("%w: invalid Ed25519 public key", ErrCertificateIssuance)
		}
	case *ecdsa.PublicKey:
		if key == nil || key.Curve == nil {
			return fmt.Errorf("%w: invalid ECDSA public key", ErrCertificateIssuance)
		}
		bits := key.Curve.Params().BitSize
		if bits != 256 && bits != 384 && bits != 521 {
			return fmt.Errorf("%w: unsupported ECDSA curve", ErrCertificateIssuance)
		}
	case *rsa.PublicKey:
		if key == nil || key.N == nil || key.N.BitLen() < 2048 {
			return fmt.Errorf("%w: RSA keys must be at least 2048 bits", ErrCertificateIssuance)
		}
	default:
		return fmt.Errorf("%w: unsupported device public key type", ErrCertificateIssuance)
	}
	return nil
}

func validateCSRIdentities(csr *x509.CertificateRequest, deviceID string) error {
	for _, name := range csr.DNSNames {
		if name != deviceID {
			return fmt.Errorf("%w: CSR contains a conflicting DNS identity", ErrCertificateIssuance)
		}
	}
	for _, email := range csr.EmailAddresses {
		if email != deviceID {
			return fmt.Errorf("%w: CSR contains a conflicting email identity", ErrCertificateIssuance)
		}
	}
	for _, ip := range csr.IPAddresses {
		if ip.String() != deviceID {
			return fmt.Errorf("%w: CSR contains a conflicting IP identity", ErrCertificateIssuance)
		}
	}
	for _, uri := range csr.URIs {
		if uri == nil || uri.String() != deviceID {
			return fmt.Errorf("%w: CSR contains a conflicting URI identity", ErrCertificateIssuance)
		}
	}
	return nil
}

func validateLeafAgainstRoot(leaf, root *x509.Certificate, deviceID string, now time.Time) error {
	if leaf == nil || root == nil {
		return fmt.Errorf("%w: missing certificate", ErrCertificateIssuance)
	}
	pool := x509.NewCertPool()
	pool.AddCert(root)
	chains, err := leaf.Verify(x509.VerifyOptions{
		Roots:       pool,
		KeyUsages:   []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth},
		CurrentTime: now,
	})
	if err != nil {
		if errCertificateExpired(err) {
			return fmt.Errorf("%w: %v", ErrCertificateExpired, err)
		}
		return fmt.Errorf("%w: issued certificate does not verify: %v", ErrCertificateIssuance, err)
	}
	if len(chains) == 0 {
		return fmt.Errorf("%w: issued certificate has no verified chain", ErrCertificateIssuance)
	}
	if !certificateBindsIdentity(leaf, deviceID) {
		return fmt.Errorf("%w: issued certificate identity mismatch", ErrCertificateIssuance)
	}
	if leaf.IsCA {
		return fmt.Errorf("%w: issued certificate must not be a CA", ErrCertificateIssuance)
	}
	return nil
}

func errCertificateExpired(err error) bool {
	var invalid x509.CertificateInvalidError
	if !errors.As(err, &invalid) {
		return false
	}
	return invalid.Reason == x509.Expired
}

func randomSerialNumber() (*big.Int, error) {
	limit := new(big.Int).Lsh(big.NewInt(1), 128)
	serial, err := rand.Int(rand.Reader, limit)
	if err != nil {
		return nil, err
	}
	if serial.Sign() == 0 {
		serial.SetInt64(1)
	}
	return serial, nil
}

func publicKeysEqual(a, b crypto.PublicKey) bool {
	aDER, err := x509.MarshalPKIXPublicKey(a)
	if err != nil {
		return false
	}
	bDER, err := x509.MarshalPKIXPublicKey(b)
	if err != nil {
		return false
	}
	return bytes.Equal(aDER, bDER)
}

func verifyCertificateProof(cert *x509.Certificate, message, signature []byte) error {
	if cert == nil || len(signature) == 0 {
		return ErrRotationProof
	}
	digest := sha256.Sum256(message)
	switch key := cert.PublicKey.(type) {
	case ed25519.PublicKey:
		if len(key) != ed25519.PublicKeySize || !ed25519.Verify(key, message, signature) {
			return ErrRotationProof
		}
	case *ecdsa.PublicKey:
		if key == nil || !ecdsa.VerifyASN1(key, digest[:], signature) {
			return ErrRotationProof
		}
	case *rsa.PublicKey:
		if key == nil {
			return ErrRotationProof
		}
		if err := rsa.VerifyPKCS1v15(key, crypto.SHA256, digest[:], signature); err == nil {
			return nil
		}
		if err := rsa.VerifyPSS(key, crypto.SHA256, digest[:], signature, nil); err == nil {
			return nil
		}
		return ErrRotationProof
	default:
		return ErrRotationProof
	}
	return nil
}
