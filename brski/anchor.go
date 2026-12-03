package brski

import (
	"bytes"
	"crypto/tls"
	"crypto/x509"
	"encoding/asn1"
	"encoding/hex"
	"fmt"
	"math/big"
	"strings"
	"time"
)

// oidAuthorityKeyIdentifier is the RFC 5280 Authority Key Identifier
// extension OID (2.5.29.35).
var oidAuthorityKeyIdentifier = asn1.ObjectIdentifier{2, 5, 29, 35}

// authorityKeyIdentifierDER is the ASN.1 structure carried by the AKI
// extension extnValue (RFC 5280 section 4.2.1.1).
type authorityKeyIdentifierDER struct {
	KeyIdentifier []byte `asn1:"optional,tag:0"`
}

// bindIDevID enforces the voucher-to-Pledge identity binding: the
// serial-number must equal the IDevID certificate serial, and when
// idevid-issuer is present it must match the IDevID issuer identifier
// (the Authority Key Identifier per RFC 8366).
func bindIDevID(voucher *Voucher, idevid *x509.Certificate) error {
	if idevid == nil {
		return fmt.Errorf("%w: nil IDevID certificate", ErrInvalidRequest)
	}
	if !serialNumberMatches(voucher.SerialNumber, idevid.SerialNumber) {
		return fmt.Errorf("%w: voucher serial-number %q does not match IDevID serial %s",
			ErrSerialMismatch, voucher.SerialNumber, idevid.SerialNumber.String())
	}
	if len(voucher.IDEVIDIssuer) > 0 {
		if err := idevidIssuerMatches(voucher.IDEVIDIssuer, idevid); err != nil {
			return fmt.Errorf("%w: %v", ErrIssuerMismatch, err)
		}
	}
	return nil
}

// serialNumberMatches compares the voucher serial-number string with the
// X.509 certificate serial number. It accepts the canonical decimal
// encoding produced by big.Int.String() as well as hex forms (with optional
// 0x prefix and ':' / '-' / space separators).
func serialNumberMatches(voucherSerial string, certSerial *big.Int) bool {
	wanted := strings.TrimSpace(voucherSerial)
	if wanted == "" || certSerial == nil {
		return false
	}
	if wanted == certSerial.String() {
		return true
	}
	if decimal, ok := new(big.Int).SetString(wanted, 10); ok && decimal.Cmp(certSerial) == 0 {
		return true
	}
	normalizedHex := strings.NewReplacer(":", "", " ", "", "-", "").Replace(wanted)
	normalizedHex = strings.TrimPrefix(normalizedHex, "0x")
	normalizedHex = strings.TrimPrefix(normalizedHex, "0X")
	if decoded, err := hex.DecodeString(normalizedHex); err == nil {
		if bytes.Equal(decoded, certSerial.Bytes()) {
			return true
		}
	}
	return false
}

// idevidIssuerMatches checks the voucher idevid-issuer binary against the
// Pledge IDevID certificate. RFC 8366 defines the field as the IDevID
// Authority Key Identifier OCTET STRING; implementations have encoded it as
// either the raw keyIdentifier bytes or the full DER AuthorityKeyIdentifier
// extnValue (clarified by rfc8366bis). Both encodings are accepted, along
// with a defensive encoding of the issuer certificate itself.
func idevidIssuerMatches(encodedIssuerID []byte, idevid *x509.Certificate) error {
	if len(encodedIssuerID) == 0 {
		return fmt.Errorf("empty idevid-issuer")
	}

	// Encoding 1: raw keyIdentifier octets (cert.AuthorityKeyId).
	if len(idevid.AuthorityKeyId) > 0 && bytes.Equal(encodedIssuerID, idevid.AuthorityKeyId) {
		return nil
	}

	// Encoding 2: the full AKI extension extnValue DER (the SEQUENCE).
	for _, extension := range idevid.Extensions {
		if extension.Id.Equal(oidAuthorityKeyIdentifier) && bytes.Equal(extension.Value, encodedIssuerID) {
			return nil
		}
	}

	// Encoding 3: a DER AuthorityKeyIdentifier SEQUENCE containing [0] keyIdentifier.
	var aki authorityKeyIdentifierDER
	if rest, err := asn1.Unmarshal(encodedIssuerID, &aki); err == nil && len(rest) == 0 {
		if len(aki.KeyIdentifier) > 0 && bytes.Equal(aki.KeyIdentifier, idevid.AuthorityKeyId) {
			return nil
		}
	}

	// Encoding 4 (defensive superset): idevid-issuer carries the issuer
	// certificate; match the issuer distinguished name.
	if issuerCert, err := x509.ParseCertificate(encodedIssuerID); err == nil {
		if bytes.Equal(idevid.RawIssuer, issuerCert.RawSubject) {
			return nil
		}
	}

	return fmt.Errorf("idevid-issuer does not equal the IDevID Authority Key Identifier")
}

// verifyRegistrarChain validates the Registrar TLS certificate chain (leaf
// first, as presented in tls.ConnectionState.PeerCertificates) against the
// voucher pinned-domain-cert used as the sole trusted domain anchor. This
// blocks a hijacked LAN / fake Registrar whose chain does not belong to the
// domain pinned by MASA.
func verifyRegistrarChain(anchor *x509.Certificate, chain []*x509.Certificate, now time.Time) error {
	if anchor == nil {
		return fmt.Errorf("%w: pinned-domain-cert is nil", ErrDomainAnchorMismatch)
	}
	if len(chain) == 0 || chain[0] == nil {
		return fmt.Errorf("%w: Registrar presented an empty certificate chain", ErrDomainAnchorMismatch)
	}

	roots := x509.NewCertPool()
	roots.AddCert(anchor)

	intermediates := x509.NewCertPool()
	for _, cert := range chain[1:] {
		if cert != nil {
			intermediates.AddCert(cert)
		}
	}

	options := x509.VerifyOptions{
		Roots:         roots,
		Intermediates: intermediates,
		CurrentTime:   now,
		KeyUsages:     []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
	}
	if _, err := chain[0].Verify(options); err != nil {
		return fmt.Errorf("%w: chain does not verify against pinned domain anchor %q: %v",
			ErrDomainAnchorMismatch, anchor.Subject.String(), err)
	}
	return nil
}

// VerifyRegistrarTLSState is the integration helper for a Go TLS server: it
// verifies state.PeerCertificates from a live Registrar TLS connection
// against the pinned domain anchor.
func VerifyRegistrarTLSState(anchor *x509.Certificate, state *tls.ConnectionState, now time.Time) error {
	if state == nil {
		return fmt.Errorf("%w: nil TLS connection state", ErrDomainAnchorMismatch)
	}
	return verifyRegistrarChain(anchor, state.PeerCertificates, now)
}
