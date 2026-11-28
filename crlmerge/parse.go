package crlmerge

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"fmt"
	"hash"
	"math/big"
	"time"
)

const x509KeyUsageCRLSign = x509.KeyUsageCRLSign

// ParseCRL parses a DER-encoded X.509 v2 CRL and performs structural and
// extension validation. Signature verification and freshness are performed
// separately by Verify so callers can inspect rejected material if needed.
func ParseCRL(der []byte) (*CRL, error) {
	var outer certificateList
	rest, err := asn1.Unmarshal(der, &outer)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrMalformedCRL, err)
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("%w: trailing bytes after CertificateList", ErrMalformedCRL)
	}

	tbs := outer.TBSCertList

	// RFC 5280 5.1.2.1: this profile requires v2, encoded as INTEGER 1.
	if tbs.Version != 1 {
		return nil, fmt.Errorf("%w: got version %d", ErrUnsupportedVersion, tbs.Version)
	}
	if len(tbs.Issuer.FullBytes) == 0 {
		return nil, fmt.Errorf("%w: empty issuer", ErrMalformedCRL)
	}
	if tbs.NextUpdate.IsZero() {
		return nil, ErrMissingNextUpdate
	}
	if tbs.NextUpdate.Before(tbs.ThisUpdate) {
		return nil, fmt.Errorf("%w: nextUpdate before thisUpdate", ErrMalformedCRL)
	}

	if !algorithmIDEqual(tbs.Signature, outer.SignatureAlgorithm) {
		return nil, fmt.Errorf("%w: inner/outer signature algorithm mismatch", ErrMalformedCRL)
	}
	if len(tbs.Extensions) == 0 {
		return nil, fmt.Errorf("%w: v2 CRL must carry CRL extensions", ErrMalformedCRL)
	}

	crl := &CRL{
		Raw:                append([]byte(nil), der...),
		RawTBS:             append([]byte(nil), tbs.Raw...),
		ThisUpdate:         tbs.ThisUpdate,
		NextUpdate:         tbs.NextUpdate,
		Issuer:             tbs.Issuer,
		signatureAlgorithm: outer.SignatureAlgorithm,
		signature:          bitStringFullBytes(outer.SignatureValue),
	}

	seen := make(map[string]bool, len(tbs.Extensions))
	var sawCRLNumber bool
	for i := range tbs.Extensions {
		ext := &tbs.Extensions[i]
		oidStr := ext.Id.String()
		if seen[oidStr] {
			return nil, fmt.Errorf("%w: duplicate extension %s", ErrMalformedCRL, oidStr)
		}
		seen[oidStr] = true

		switch {
		case ext.Id.Equal(oidCRLNumber):
			num := new(big.Int)
			if err := unmarshalExtensionValue(ext, &num); err != nil {
				return nil, err
			}
			if num.Sign() < 0 {
				return nil, fmt.Errorf("%w: cRLNumber must be non-negative", ErrMalformedCRL)
			}
			crl.CRLNumber = num
			sawCRLNumber = true
		case ext.Id.Equal(oidDeltaCRLIndicator):
			if !ext.Critical {
				return nil, fmt.Errorf("%w: deltaCRLIndicator must be critical", ErrMalformedCRL)
			}
			baseNum := new(big.Int)
			if err := unmarshalExtensionValue(ext, &baseNum); err != nil {
				return nil, err
			}
			if baseNum.Sign() < 0 {
				return nil, fmt.Errorf("%w: baseCRLNumber must be non-negative", ErrMalformedCRL)
			}
			crl.IsDelta = true
			crl.BaseCRLNumber = baseNum
		case ext.Id.Equal(oidIssuingDistributionPoint):
			if !ext.Critical {
				return nil, fmt.Errorf("%w: issuingDistributionPoint must be critical", ErrMalformedCRL)
			}
			idp, err := parseIDP(ext)
			if err != nil {
				return nil, err
			}
			crl.IDP = idp
		case ext.Id.Equal(oidAuthorityKeyIdentifier):
			aki, err := parseAKI(ext)
			if err != nil {
				return nil, err
			}
			crl.AKI = aki
		default:
			if ext.Critical {
				return nil, fmt.Errorf("%w: OID %s", ErrUnknownCriticalExtension, oidStr)
			}
		}
	}

	if !sawCRLNumber {
		return nil, fmt.Errorf("%w: missing cRLNumber extension", ErrMalformedCRL)
	}

	crl.Entries = make([]RevokedEntry, 0, len(tbs.RevokedCertificates))
	for _, rc := range tbs.RevokedCertificates {
		if rc.SerialNumber == nil || rc.SerialNumber.Sign() < 0 {
			return nil, fmt.Errorf("%w: revoked entry has invalid serial", ErrMalformedCRL)
		}
		entry := RevokedEntry{
			SerialNumber:   new(big.Int).Set(rc.SerialNumber),
			RevocationDate: rc.RevocationDate,
			Reason:         ReasonUnspecified,
		}
		for _, ext := range rc.Extensions {
			switch {
			case ext.Id.Equal(oidCRLReason):
				var reason asn1.Enumerated
				if err := unmarshalExtensionValue(&ext, &reason); err != nil {
					return nil, err
				}
				if !validReasonCode(int(reason)) {
					return nil, fmt.Errorf("%w: invalid CRL reasonCode %d", ErrMalformedCRL, reason)
				}
				entry.Reason = ReasonCode(reason)
			default:
				if ext.Critical {
					return nil, fmt.Errorf("%w: entry OID %s", ErrUnknownCriticalExtension, ext.Id.String())
				}
			}
		}
		crl.Entries = append(crl.Entries, entry)
	}

	return crl, nil
}

// Verify checks the issuer authorization, authority key identifier, freshness
// window and the TBSCertList signature. now must be supplied by the caller so
// replay/freeze detection is testable and independent of hidden clocks.
func (c *CRL) Verify(issuer *IssuerCertificate, now time.Time) error {
	if issuer == nil {
		return errors.New("crlmerge: nil issuer certificate")
	}
	if issuer.KeyUsage != 0 && issuer.KeyUsage&x509KeyUsageCRLSign == 0 {
		return ErrIssuerKeyUsage
	}
	if !bytes.Equal(c.Issuer.FullBytes, issuer.RawSubject) {
		return fmt.Errorf("%w: issuer DN mismatch", ErrIssuerMismatch)
	}
	if c.AKI != nil && len(issuer.SubjectKeyId) > 0 &&
		!bytes.Equal(c.AKI.KeyIdentifier, issuer.SubjectKeyId) {
		return fmt.Errorf("%w: AKI %x vs SKI %x", ErrAKIMismatch, c.AKI.KeyIdentifier, issuer.SubjectKeyId)
	}

	// RFC 5280 5.1.2.4: thisUpdate <= now < nextUpdate.
	if now.Before(c.ThisUpdate) {
		return fmt.Errorf("%w: thisUpdate %s is after now %s", ErrNotYetValid,
			c.ThisUpdate.UTC().Format(time.RFC3339), now.UTC().Format(time.RFC3339))
	}
	if !now.Before(c.NextUpdate) {
		return fmt.Errorf("%w: nextUpdate %s at now %s", ErrExpiredCRL,
			c.NextUpdate.UTC().Format(time.RFC3339), now.UTC().Format(time.RFC3339))
	}

	return c.verifySignature(issuer)
}

func (c *CRL) verifySignature(issuer *IssuerCertificate) error {
	oid := c.signatureAlgorithm.Algorithm
	h, err := hashForOID(oid)
	if err != nil {
		return err
	}
	h.Write(c.RawTBS)
	digest := h.Sum(nil)

	switch pub := issuer.PublicKey.(type) {
	case *rsa.PublicKey:
		if !isRSAOID(oid) {
			return fmt.Errorf("%w: RSA key with non-RSA algorithm %s", ErrInvalidSignature, oid)
		}
		if err := rsa.VerifyPKCS1v15(pub, cryptoHashForOID(oid), digest, c.signature); err != nil {
			return fmt.Errorf("%w: %v", ErrInvalidSignature, err)
		}
	case *ecdsa.PublicKey:
		if !isECDSAOID(oid) {
			return fmt.Errorf("%w: ECDSA key with non-ECDSA algorithm %s", ErrInvalidSignature, oid)
		}
		type ecdsaSig struct {
			R, S *big.Int
		}
		var es ecdsaSig
		if _, err := asn1.Unmarshal(c.signature, &es); err != nil {
			return fmt.Errorf("%w: malformed ECDSA signature: %v", ErrInvalidSignature, err)
		}
		if !ecdsa.Verify(pub, digest, es.R, es.S) {
			return ErrInvalidSignature
		}
	default:
		return fmt.Errorf("%w: issuer public key type %T is not supported", ErrUnsupportedAlgorithm, issuer.PublicKey)
	}
	return nil
}

func hashForOID(oid asn1.ObjectIdentifier) (hash.Hash, error) {
	switch {
	case oid.Equal(oidSHA256WithRSA), oid.Equal(oidECDSAWithSHA256):
		return sha256.New(), nil
	case oid.Equal(oidSHA384WithRSA), oid.Equal(oidECDSAWithSHA384):
		return sha512.New384(), nil
	case oid.Equal(oidSHA512WithRSA), oid.Equal(oidECDSAWithSHA512):
		return sha512.New(), nil
	default:
		return nil, fmt.Errorf("%w: OID %s", ErrUnsupportedAlgorithm, oid)
	}
}

func cryptoHashForOID(oid asn1.ObjectIdentifier) crypto.Hash {
	switch {
	case oid.Equal(oidSHA256WithRSA), oid.Equal(oidECDSAWithSHA256):
		return crypto.SHA256
	case oid.Equal(oidSHA384WithRSA), oid.Equal(oidECDSAWithSHA384):
		return crypto.SHA384
	default:
		return crypto.SHA512
	}
}

func isRSAOID(oid asn1.ObjectIdentifier) bool {
	return oid.Equal(oidSHA256WithRSA) || oid.Equal(oidSHA384WithRSA) || oid.Equal(oidSHA512WithRSA)
}

func isECDSAOID(oid asn1.ObjectIdentifier) bool {
	return oid.Equal(oidECDSAWithSHA256) || oid.Equal(oidECDSAWithSHA384) || oid.Equal(oidECDSAWithSHA512)
}

func parseIDP(ext *extension) (*IDP, error) {
	var raw issuingDistributionPointASN1
	if err := unmarshalExtensionValue(ext, &raw); err != nil {
		return nil, err
	}

	flags := 0
	for _, f := range []bool{
		raw.OnlyContainsUserCerts,
		raw.OnlyContainsCACerts,
		raw.OnlyContainsAttributeCerts,
	} {
		if f {
			flags++
		}
	}
	if flags > 1 {
		return nil, fmt.Errorf("%w: onlyContains* flags are mutually exclusive", ErrMalformedCRL)
	}

	idp := &IDP{
		rawValue:                   append([]byte(nil), ext.Value...),
		OnlyContainsUserCerts:      raw.OnlyContainsUserCerts,
		OnlyContainsCACerts:        raw.OnlyContainsCACerts,
		OnlyContainsAttributeCerts: raw.OnlyContainsAttributeCerts,
		IndirectCRL:                raw.IndirectCRL,
	}
	if len(raw.DistributionPoint.FullBytes) != 0 {
		// raw.DistributionPoint is the implicit [0] DistributionPointName. For
		// fullName its contents are a concatenation of GeneralName elements;
		// for nameRelativeToCRLIssuer ([1]) it is a single RDN sequence.
		dpn, err := parseDistributionPointName(raw.DistributionPoint.Bytes)
		if err != nil {
			return nil, err
		}
		idp.DistributionPoint = &DistributionPointName{
			FullName:     dpn.fullName,
			RelativeName: dpn.relativeName,
		}
	}
	if raw.OnlySomeReasons.BitLength > 0 {
		idp.OnlySomeReasons = bitStringToReasonSet(raw.OnlySomeReasons)
		idp.hasOnlySomeReasons = true
	}
	return idp, nil
}

func parseAKI(ext *extension) (*AKI, error) {
	var raw authorityKeyIdentifierASN1
	if err := unmarshalExtensionValue(ext, &raw); err != nil {
		return nil, err
	}
	return &AKI{
		rawValue:      append([]byte(nil), ext.Value...),
		KeyIdentifier: append([]byte(nil), raw.KeyIdentifier...),
	}, nil
}

// parsedDPN is the internal result of decoding a DistributionPointName CHOICE.
type parsedDPN struct {
	fullName     []asn1.RawValue
	relativeName asn1.RawValue
}

// parseDistributionPointName decodes the contents of an implicit-tagged
// DistributionPointName. fullName is zero or more GeneralName elements;
// nameRelativeToCRLIssuer is a single context [1] RDN sequence.
func parseDistributionPointName(contents []byte) (parsedDPN, error) {
	var out parsedDPN
	rest := contents
	for len(rest) > 0 {
		var rv asn1.RawValue
		var err error
		rest, err = asn1.Unmarshal(rest, &rv)
		if err != nil {
			return out, fmt.Errorf("%w: distributionPointName: %v", ErrMalformedCRL, err)
		}
		// fullName is an inner context [0] constructed element holding the
		// GeneralName sequence; unwrap it to expose the individual names.
		if rv.Class == asn1.ClassContextSpecific && rv.Tag == 0 {
			if len(out.relativeName.FullBytes) != 0 {
				return out, fmt.Errorf("%w: distributionPointName mixes fullName and relativeName", ErrMalformedCRL)
			}
			inner := rv.Bytes
			for len(inner) > 0 {
				var name asn1.RawValue
				inner, err = asn1.Unmarshal(inner, &name)
				if err != nil {
					return out, fmt.Errorf("%w: fullName GeneralName: %v", ErrMalformedCRL, err)
				}
				out.fullName = append(out.fullName, name)
			}
			continue
		}
		if rv.Class == asn1.ClassContextSpecific && rv.Tag == 1 {
			if len(out.fullName) > 0 || len(out.relativeName.FullBytes) != 0 {
				return out, fmt.Errorf("%w: distributionPointName choices are mutually exclusive", ErrMalformedCRL)
			}
			out.relativeName = rv
			continue
		}
		if len(out.relativeName.FullBytes) != 0 {
			return out, fmt.Errorf("%w: distributionPointName mixes fullName and relativeName", ErrMalformedCRL)
		}
		out.fullName = append(out.fullName, rv)
	}
	return out, nil
}

func unmarshalExtensionValue(ext *extension, target any) error {
	rest, err := asn1.Unmarshal(ext.Value, target)
	if err != nil {
		return fmt.Errorf("%w: extension %s: %v", ErrMalformedCRL, ext.Id.String(), err)
	}
	if len(rest) != 0 {
		return fmt.Errorf("%w: extension %s: trailing bytes", ErrMalformedCRL, ext.Id.String())
	}
	return nil
}

func algorithmIDEqual(a, b algorithmIdentifier) bool {
	if !a.Algorithm.Equal(b.Algorithm) {
		return false
	}
	// Absent parameters and explicit NULL both encode "no parameters"; any
	// other parameter value must match byte for byte.
	an := isEmptyAlgorithmParams(a.Parameters)
	bn := isEmptyAlgorithmParams(b.Parameters)
	if an || bn {
		return an == bn
	}
	return bytes.Equal(a.Parameters.FullBytes, b.Parameters.FullBytes)
}

func isEmptyAlgorithmParams(v asn1.RawValue) bool {
	return len(v.FullBytes) == 0 || v.Tag == asn1.TagNull
}

func bitStringFullBytes(bs asn1.BitString) []byte {
	if bs.BitLength == 0 || len(bs.Bytes) == 0 {
		return nil
	}
	return bs.Bytes
}

func validReasonCode(r int) bool {
	switch ReasonCode(r) {
	case ReasonUnspecified,
		ReasonKeyCompromise,
		ReasonCACompromise,
		ReasonAffiliationChanged,
		ReasonSuperseded,
		ReasonCessationOfOperation,
		ReasonCertificateHold,
		ReasonRemoveFromCRL,
		ReasonPrivilegeWithdrawn,
		ReasonAACompromise:
		return true
	}
	return false
}

// bitStringToReasonSet maps an ASN.1 BIT STRING where bit i is reasonCode i
// (RFC 5280 5.2.5 / 4.2.1.13) to a ReasonSet.
func bitStringToReasonSet(bs asn1.BitString) ReasonSet {
	var set ReasonSet
	for bit := 0; bit < bs.BitLength && bit < 16; bit++ {
		if bs.At(bit) != 0 {
			set |= 1 << uint(bit)
		}
	}
	return set
}
