package stirshaken

import (
	"crypto/x509"
	"encoding/asn1"
	"encoding/pem"
	"errors"
	"fmt"
	"sync"
	"time"
)

// CertSource resolves the certificate chain published at an x5u/info URI.
// In an SBC deployment this is backed by the x5u cache populated by the
// operator (or a fetch-and-cache layer); the package itself never performs
// network access.
type CertSource interface {
	CertChain(x5u string) ([]*x509.Certificate, error)
}

// MemoryCertCache is an in-memory, goroutine-safe CertSource keyed by the
// exact x5u/info URI string. Chains are stored leaf-first.
type MemoryCertCache struct {
	mu     sync.RWMutex
	chains map[string][]*x509.Certificate
}

// NewMemoryCertCache creates an empty certificate cache.
func NewMemoryCertCache() *MemoryCertCache {
	return &MemoryCertCache{chains: make(map[string][]*x509.Certificate)}
}

// Put stores an already-parsed chain (leaf first) for x5u.
func (c *MemoryCertCache) Put(x5u string, chain ...*x509.Certificate) {
	c.mu.Lock()
	defer c.mu.Unlock()
	cp := make([]*x509.Certificate, len(chain))
	copy(cp, chain)
	c.chains[x5u] = cp
}

// PutPEM parses one or more PEM CERTIFICATE blocks (leaf first) and stores
// them for x5u.
func (c *MemoryCertCache) PutPEM(x5u string, pemChain []byte) error {
	certs, err := ParsePEMCertificateChain(pemChain)
	if err != nil {
		return err
	}
	c.Put(x5u, certs...)
	return nil
}

// PutDER stores raw DER certificates (leaf first) for x5u.
func (c *MemoryCertCache) PutDER(x5u string, ders ...[]byte) error {
	certs := make([]*x509.Certificate, 0, len(ders))
	for i, der := range ders {
		cert, err := x509.ParseCertificate(der)
		if err != nil {
			return fmt.Errorf("stirshaken: parse DER certificate %d: %w", i, err)
		}
		certs = append(certs, cert)
	}
	c.Put(x5u, certs...)
	return nil
}

// CertChain returns a copy of the chain cached for x5u.
func (c *MemoryCertCache) CertChain(x5u string) ([]*x509.Certificate, error) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	chain, ok := c.chains[x5u]
	if !ok || len(chain) == 0 {
		return nil, fmt.Errorf("%w: %s", ErrCertUnavailable, x5u)
	}
	out := make([]*x509.Certificate, len(chain))
	copy(out, chain)
	return out, nil
}

// Len returns the number of cached x5u entries (useful for tests/metrics).
func (c *MemoryCertCache) Len() int {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return len(c.chains)
}

// ParsePEMCertificateChain decodes all CERTIFICATE PEM blocks in data.
func ParsePEMCertificateChain(data []byte) ([]*x509.Certificate, error) {
	var certs []*x509.Certificate
	rest := data
	for {
		var block *pem.Block
		block, rest = pem.Decode(rest)
		if block == nil {
			break
		}
		if block.Type != "CERTIFICATE" {
			continue
		}
		cert, err := x509.ParseCertificate(block.Bytes)
		if err != nil {
			return nil, fmt.Errorf("stirshaken: parse PEM certificate: %w", err)
		}
		certs = append(certs, cert)
	}
	if len(certs) == 0 {
		return nil, fmt.Errorf("stirshaken: no CERTIFICATE PEM blocks found")
	}
	return certs, nil
}

// EKUConfig controls the Extended Key Usage gate for the signing leaf.
//
// By default a leaf without an EKU extension is accepted (RFC 5280 treats an
// absent EKU as unrestricted); a present EKU must contain anyExtendedKeyUsage,
// serverAuth or clientAuth, or one of ExtraAllowedEKU OIDs.
type EKUConfig struct {
	// ExtraAllowedEKU lists additional permitted EKU OIDs (for example a
	// deployment-specific STIR signing EKU).
	ExtraAllowedEKU []asn1.ObjectIdentifier
	// RequireDigitalSignature enforces the keyUsage digitalSignature bit when
	// a keyUsage extension is present. Defaults to true.
	RequireDigitalSignature bool
}

// ValidateCertificateChain verifies chain (leaf first) against roots at now,
// checks validity period (via x509 verification), EKU/keyUsage and parses the
// RFC 8226 TNAuthList extension from the leaf.
func ValidateCertificateChain(chain []*x509.Certificate, roots *x509.CertPool, now time.Time, eku *EKUConfig) (*x509.Certificate, *TNAuthList, error) {
	if len(chain) == 0 {
		return nil, nil, fmt.Errorf("%w: empty chain", ErrCertChain)
	}
	leaf := chain[0]
	if leaf == nil {
		return nil, nil, fmt.Errorf("%w: nil leaf certificate", ErrCertChain)
	}
	if roots == nil {
		roots = x509.NewCertPool()
	}

	intermediates := x509.NewCertPool()
	for _, cert := range chain[1:] {
		if cert != nil {
			intermediates.AddCert(cert)
		}
	}

	if _, err := leaf.Verify(x509.VerifyOptions{
		Roots:         roots,
		Intermediates: intermediates,
		CurrentTime:   now,
		KeyUsages:     []x509.ExtKeyUsage{x509.ExtKeyUsageAny},
	}); err != nil {
		return nil, nil, classifyCertVerifyError(err)
	}

	if err := checkLeafKeyUsage(leaf, eku); err != nil {
		return nil, nil, err
	}

	tnList, err := TNAuthListFromCertificate(leaf)
	if err != nil {
		return nil, nil, err
	}
	return leaf, tnList, nil
}

func classifyCertVerifyError(err error) error {
	var invalid x509.CertificateInvalidError
	if errors.As(err, &invalid) {
		if invalid.Reason == x509.Expired {
			return fmt.Errorf("%w: %v", ErrCertExpired, err)
		}
		return fmt.Errorf("%w: %v", ErrCertChain, err)
	}
	var unknown x509.UnknownAuthorityError
	if errors.As(err, &unknown) {
		return fmt.Errorf("%w: %v", ErrCertChain, err)
	}
	return fmt.Errorf("%w: %v", ErrCertChain, err)
}

func checkLeafKeyUsage(leaf *x509.Certificate, cfg *EKUConfig) error {
	requireDS := true
	var extra []asn1.ObjectIdentifier
	if cfg != nil {
		requireDS = cfg.RequireDigitalSignature
		extra = cfg.ExtraAllowedEKU
	}

	if requireDS && leaf.KeyUsage != 0 && leaf.KeyUsage&x509.KeyUsageDigitalSignature == 0 {
		return fmt.Errorf("%w: leaf keyUsage lacks digitalSignature", ErrEKUNotPermitted)
	}

	if len(leaf.ExtKeyUsage) == 0 && len(leaf.UnknownExtKeyUsage) == 0 {
		return nil // no EKU extension: unrestricted per RFC 5280
	}

	for _, usage := range leaf.ExtKeyUsage {
		switch usage {
		case x509.ExtKeyUsageAny, x509.ExtKeyUsageServerAuth, x509.ExtKeyUsageClientAuth:
			return nil
		}
	}
	for _, oid := range leaf.UnknownExtKeyUsage {
		for _, allowed := range extra {
			if oid.Equal(allowed) {
				return nil
			}
		}
	}
	return fmt.Errorf("%w: leaf EKU %v does not include any/server/client/STIR purpose", ErrEKUNotPermitted, leaf.ExtKeyUsage)
}
