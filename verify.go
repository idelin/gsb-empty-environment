package certverify

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"fmt"
	"math/big"
	"net/netip"
	"sort"
	"strings"
	"time"
)

// VerifyOptions describes the authentication context and local trust policy.
type VerifyOptions struct {
	// ExpectedType is required. User certificates cannot be used for host
	// authentication and host certificates cannot be used for user login.
	ExpectedType CertificateType

	// Principal is the exact username (user certificate) or hostname
	// (host certificate) being authenticated.
	Principal string

	// Now defaults to time.Now when zero.
	Now time.Time

	// MaxValidity limits valid_before-valid_after. The value is interpreted
	// in whole seconds. Zero disables the duration cap.
	MaxValidity time.Duration

	// TrustedCAs is the role-scoped CA key list. UserCAs and HostCAs are
	// convenience alternatives; all matching sources are considered.
	TrustedCAs map[CertificateType][]crypto.PublicKey
	UserCAs    []crypto.PublicKey
	HostCAs    []crypto.PublicKey

	// SourceAddress is the connecting IPv4 or IPv6 address. It is required
	// when the certificate has a source-address critical option.
	SourceAddress string

	// RequireSourceAddress additionally requires every certificate to carry
	// a matching source-address critical option.
	RequireSourceAddress bool
}

// VerifyConfig is a compatibility alias for VerifyOptions.
type VerifyConfig = VerifyOptions

// VerifyCertificate parses and fully verifies a certificate.
func VerifyCertificate(data []byte, options VerifyOptions) (*Certificate, error) {
	cert, err := ParseCertificate(data)
	if err != nil {
		return nil, err
	}
	if err := cert.verifyParsed(options); err != nil {
		return nil, err
	}
	return cert, nil
}

// VerifyBytes is an alias for VerifyCertificate.
func VerifyBytes(data []byte, options VerifyOptions) (*Certificate, error) {
	return VerifyCertificate(data, options)
}

// Verify validates the CA signature and all zero-trust authorization policy
// constraints. It does not mutate the certificate.
func (c *Certificate) Verify(options VerifyOptions) error {
	if c == nil {
		return fmt.Errorf("%w: nil certificate", ErrMalformedCertificate)
	}
	if len(c.raw) == 0 {
		return fmt.Errorf("%w: certificate was not produced by ParseCertificate", ErrMalformedCertificate)
	}

	// Re-parse the immutable wire snapshot so mutations to exported policy
	// fields cannot authorize data that was not covered by the CA signature.
	parsed, err := ParseCertificate(c.raw)
	if err != nil {
		return err
	}
	return parsed.verifyParsed(options)
}

func (c *Certificate) verifyParsed(options VerifyOptions) error {
	if options.ExpectedType != CertificateTypeUser && options.ExpectedType != CertificateTypeHost {
		return fmt.Errorf("%w: expected type must be user or host", ErrCertificateTypeMismatch)
	}
	if c.Type != options.ExpectedType {
		return fmt.Errorf("%w: certificate is %s but context requires %s", ErrCertificateTypeMismatch, c.Type, options.ExpectedType)
	}

	if !trustedCAFor(options, c.Type, c.SignatureKey) {
		return fmt.Errorf("%w: no %s CA matches the certificate signature key", ErrUntrustedCA, c.Type)
	}
	if err := c.verifySignature(); err != nil {
		return err
	}
	if err := c.checkValidity(options); err != nil {
		return err
	}
	if err := checkPrincipals(c.ValidPrincipals, options.Principal); err != nil {
		return err
	}
	if err := checkCriticalOptions(c.CriticalOptions, options); err != nil {
		return err
	}
	return nil
}

// Verify is a package-level convenience function for an already parsed
// certificate.
func Verify(cert *Certificate, options VerifyOptions) error {
	if cert == nil {
		return fmt.Errorf("%w: nil certificate", ErrMalformedCertificate)
	}
	return cert.Verify(options)
}

func trustedCAFor(options VerifyOptions, typ CertificateType, key any) bool {
	candidates := make([]crypto.PublicKey, 0, len(options.UserCAs)+len(options.HostCAs))
	if keys := options.TrustedCAs[typ]; len(keys) > 0 {
		candidates = append(candidates, keys...)
	}
	switch typ {
	case CertificateTypeUser:
		candidates = append(candidates, options.UserCAs...)
	case CertificateTypeHost:
		candidates = append(candidates, options.HostCAs...)
	}

	for _, candidate := range candidates {
		if publicKeyEqual(key, candidate) {
			return true
		}
	}
	return false
}

func (c *Certificate) verifySignature() error {
	algorithm := c.SignatureAlgorithm
	if algorithm == "" {
		return fmt.Errorf("%w: empty signature algorithm", ErrMalformedCertificate)
	}

	switch key := c.SignatureKey.(type) {
	case ed25519.PublicKey:
		if algorithm != KeyTypeEd25519 {
			return fmt.Errorf("%w: %q cannot be used with an Ed25519 CA key", ErrUnsupportedSignatureAlgorithm, algorithm)
		}
		if len(key) != ed25519.PublicKeySize || len(c.Signature) != ed25519.SignatureSize {
			return fmt.Errorf("%w: malformed Ed25519 signature", ErrMalformedCertificate)
		}
		if !ed25519.Verify(key, c.SignedData, c.Signature) {
			return ErrInvalidSignature
		}
		return nil

	case *ecdsa.PublicKey:
		if algorithm != KeyTypeECDSA {
			return fmt.Errorf("%w: %q cannot be used with an ECDSA CA key", ErrUnsupportedSignatureAlgorithm, algorithm)
		}
		hash := sha256.Sum256(c.SignedData)
		r, s, err := parseECDSASignature(c.Signature)
		if err == nil && ecdsa.Verify(key, hash[:], r, s) {
			return nil
		}
		// The OpenSSH wire form is mpint r/s. Some legacy certificate
		// producers emit DER instead; accepting it preserves signature
		// strength and interoperability without weakening policy checks.
		if ecdsa.VerifyASN1(key, hash[:], c.Signature) {
			return nil
		}
		return ErrInvalidSignature

	case *rsa.PublicKey:
		var (
			hash   crypto.Hash
			digest []byte
		)
		switch algorithm {
		case "ssh-rsa":
			return fmt.Errorf("%w: ssh-rsa uses deprecated SHA-1", ErrUnsupportedSignatureAlgorithm)
		case "rsa-sha2-256":
			hash = crypto.SHA256
			sum := sha256.Sum256(c.SignedData)
			digest = sum[:]
		case "rsa-sha2-512":
			hash = crypto.SHA512
			sum := sha512.Sum512(c.SignedData)
			digest = sum[:]
		default:
			return fmt.Errorf("%w: %q cannot be used with an RSA CA key", ErrUnsupportedSignatureAlgorithm, algorithm)
		}
		if err := rsa.VerifyPKCS1v15(key, hash, digest, c.Signature); err != nil {
			return fmt.Errorf("%w: %v", ErrInvalidSignature, err)
		}
		return nil

	default:
		return fmt.Errorf("%w: CA key type %T", ErrUnsupportedKeyType, c.SignatureKey)
	}
}

func parseECDSASignature(blob []byte) (*big.Int, *big.Int, error) {
	r := &wireReader{data: blob}
	rawR, err := r.readString()
	if err != nil {
		return nil, nil, err
	}
	rawS, err := r.readString()
	if err != nil {
		return nil, nil, err
	}
	if err := r.done(); err != nil {
		return nil, nil, err
	}
	if len(rawR) == 0 || len(rawS) == 0 || rawR[0]&0x80 != 0 || rawS[0]&0x80 != 0 {
		return nil, nil, fmt.Errorf("%w: ECDSA r/s must be positive mpints", ErrMalformedCertificate)
	}
	rInt := new(big.Int).SetBytes(rawR)
	sInt := new(big.Int).SetBytes(rawS)
	if rInt.Sign() == 0 || sInt.Sign() == 0 {
		return nil, nil, fmt.Errorf("%w: ECDSA r/s must be non-zero", ErrMalformedCertificate)
	}
	return rInt, sInt, nil
}

func (c *Certificate) checkValidity(options VerifyOptions) error {
	if c.ValidAfter > c.ValidBefore {
		return fmt.Errorf("%w: valid_after %d is after valid_before %d", ErrInvalidValidityPeriod, c.ValidAfter, c.ValidBefore)
	}
	if options.MaxValidity < 0 {
		return fmt.Errorf("%w: maximum validity policy is negative", ErrInvalidValidityPeriod)
	}
	if options.MaxValidity > 0 {
		maxSeconds := uint64(options.MaxValidity / time.Second)
		if c.ValidBefore-c.ValidAfter > maxSeconds {
			return fmt.Errorf("%w: validity is %ds, policy allows %ds",
				ErrValidityPeriodTooLong, c.ValidBefore-c.ValidAfter, maxSeconds)
		}
	}

	now := options.Now
	if now.IsZero() {
		now = time.Now()
	}
	nowUnix := now.Unix()
	if nowUnix < 0 {
		return fmt.Errorf("%w: clock is before the Unix epoch", ErrCertificateNotYetValid)
	}
	if uint64(nowUnix) < c.ValidAfter {
		return fmt.Errorf("%w: now %d < valid_after %d", ErrCertificateNotYetValid, nowUnix, c.ValidAfter)
	}
	if uint64(nowUnix) >= c.ValidBefore {
		return fmt.Errorf("%w: now %d >= valid_before %d", ErrCertificateExpired, nowUnix, c.ValidBefore)
	}
	return nil
}

func checkPrincipals(principals []string, target string) error {
	if len(principals) == 0 {
		return ErrEmptyValidPrincipals
	}
	for _, principal := range principals {
		if principal == "" {
			return fmt.Errorf("%w: certificate contains an empty principal", ErrEmptyValidPrincipals)
		}
	}
	for _, principal := range principals {
		if principal == target {
			return nil
		}
	}
	return fmt.Errorf("%w: %q", ErrPrincipalMismatch, target)
}

func checkCriticalOptions(options map[string]string, verifyOptions VerifyOptions) error {
	if len(options) == 0 {
		if verifyOptions.RequireSourceAddress {
			return ErrSourceAddressRequired
		}
		return nil
	}

	names := make([]string, 0, len(options))
	for name := range options {
		names = append(names, name)
	}
	sort.Strings(names)

	for _, name := range names {
		switch name {
		case "source-address", "force-command", "verify-required":
		default:
			return fmt.Errorf("%w: %q", ErrUnknownCriticalOption, name)
		}
	}

	if _, ok := options["source-address"]; ok {
		if verifyOptions.SourceAddress == "" {
			return fmt.Errorf("%w: source-address option present without a source address", ErrSourceAddressRequired)
		}
		if err := matchSourceAddress(options["source-address"], verifyOptions.SourceAddress); err != nil {
			return err
		}
	} else if verifyOptions.RequireSourceAddress {
		return ErrSourceAddressRequired
	}

	if value, ok := options["force-command"]; ok && value == "" {
		return fmt.Errorf("%w: force-command must not be empty", ErrInvalidCriticalOption)
	}
	if value, ok := options["verify-required"]; ok && value != "" {
		return fmt.Errorf("%w: verify-required must have an empty value", ErrInvalidCriticalOption)
	}
	return nil
}

func matchSourceAddress(optionValue, clientValue string) error {
	client, err := netip.ParseAddr(strings.TrimSpace(clientValue))
	if err != nil {
		return fmt.Errorf("%w: invalid client address %q", ErrSourceAddressMismatch, clientValue)
	}

	type sourceRule struct {
		prefix   netip.Prefix
		addr     netip.Addr
		isPrefix bool
	}
	rules := make([]sourceRule, 0, strings.Count(optionValue, ",")+1)
	for _, raw := range strings.Split(optionValue, ",") {
		entry := strings.TrimSpace(raw)
		if entry == "" {
			return fmt.Errorf("%w: empty source-address entry", ErrInvalidCriticalOption)
		}

		if strings.Contains(entry, "/") {
			prefix, err := netip.ParsePrefix(entry)
			if err != nil {
				return fmt.Errorf("%w: invalid source-address CIDR %q", ErrInvalidCriticalOption, entry)
			}
			rules = append(rules, sourceRule{prefix: prefix, isPrefix: true})
			continue
		}

		addr, err := netip.ParseAddr(entry)
		if err != nil {
			return fmt.Errorf("%w: invalid source-address %q", ErrInvalidCriticalOption, entry)
		}
		rules = append(rules, sourceRule{addr: addr})
	}

	for _, rule := range rules {
		if rule.isPrefix {
			if rule.prefix.Contains(client) {
				return nil
			}
			continue
		}
		if rule.addr == client {
			return nil
		}
	}

	return fmt.Errorf("%w: client %s does not match %q", ErrSourceAddressMismatch, client, optionValue)
}
