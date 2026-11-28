package crlmerge

import (
	"bytes"
	"crypto/x509"
	"encoding/asn1"
	"fmt"
	"math/big"
)

// GeneralName tag values from RFC 5280 4.2.1.6 used for distribution point
// name comparison. Only the uniformResourceIdentifier tag is needed by the
// scope checks in this package.
const gnUniformURI = 6

// CertDistributionPoint is one entry of a certificate's
// cRLDistributionPoints extension (2.5.29.31), decoded by this package.
type CertDistributionPoint struct {
	FullName     []asn1.RawValue
	RelativeName asn1.RawValue
	Reasons      ReasonSet
	hasReasons   bool
	CRLIssuer    []asn1.RawValue
}

// ParseCRLDistributionPoints extracts the cRLDistributionPoints extension from
// a parsed certificate. A certificate without the extension returns nil and
// no error; scope checks against a named IDP will then fail closed.
func ParseCRLDistributionPoints(cert *x509.Certificate) ([]CertDistributionPoint, error) {
	if cert == nil {
		return nil, fmt.Errorf("%w: nil certificate", ErrScopeMismatch)
	}
	for _, ext := range cert.Extensions {
		if !ext.Id.Equal(oidCRLDistributionPoints) {
			continue
		}
		var dps []distributionPointASN1
		if rest, err := asn1.Unmarshal(ext.Value, &dps); err != nil {
			return nil, fmt.Errorf("%w: cRLDistributionPoints: %v", ErrMalformedCRL, err)
		} else if len(rest) != 0 {
			return nil, fmt.Errorf("%w: cRLDistributionPoints: trailing bytes", ErrMalformedCRL)
		}
		out := make([]CertDistributionPoint, 0, len(dps))
		for _, dp := range dps {
			var dpn parsedDPN
			if len(dp.DistributionPoint.FullBytes) != 0 {
				parsed, err := parseDistributionPointName(dp.DistributionPoint.Bytes)
				if err != nil {
					return nil, err
				}
				dpn = parsed
			}
			entry := CertDistributionPoint{
				FullName:     dpn.fullName,
				RelativeName: dpn.relativeName,
				CRLIssuer:    dp.CRLIssuer,
			}
			if dp.Reason.BitLength > 0 {
				entry.Reasons = bitStringToReasonSet(dp.Reason)
				entry.hasReasons = true
			}
			out = append(out, entry)
		}
		return out, nil
	}
	return nil, nil
}

// CheckScope verifies that cert may be validated against this CRL according
// to the CRL's issuingDistributionPoint and the certificate's
// cRLDistributionPoints. It rejects:
//   - onlyContainsCACerts/userCerts/attributeCerts mismatches;
//   - certificates whose distribution points never name this CRL;
//   - indirect CRLs not explicitly authorized by a matching cRLIssuer;
//   - onlySomeReasons partitions that fail to cover every reason the
//     certificate requires.
func (c *CRL) CheckScope(cert *x509.Certificate) error {
	dps, err := ParseCRLDistributionPoints(cert)
	if err != nil {
		return err
	}
	return c.CheckScopeWithDPs(cert.IsCA, dps)
}

// CheckScopeWithDPs is CheckScope for callers that already parsed the
// certificate distribution points.
func (c *CRL) CheckScopeWithDPs(certIsCA bool, dps []CertDistributionPoint) error {
	idp := c.IDP

	// 1. Certificate type flags.
	if idp != nil {
		if idp.OnlyContainsAttributeCerts {
			return fmt.Errorf("%w: CRL only covers attribute certificates", ErrScopeMismatch)
		}
		if idp.OnlyContainsCACerts && !certIsCA {
			return fmt.Errorf("%w: onlyContainsCACerts CRL used for a non-CA certificate", ErrScopeMismatch)
		}
		if idp.OnlyContainsUserCerts && certIsCA {
			return fmt.Errorf("%w: onlyContainsUserCerts CRL used for a CA certificate", ErrScopeMismatch)
		}
	}

	// 2. An IDP without a distributionPointName is scoped to the CRL issuer;
	// name matching is only required when the IDP names a distribution point.
	if idp != nil && idp.DistributionPoint != nil {
		matched := false
		var required ReasonSet
		for _, dp := range dps {
			if !certDPMatchesIDP(idp.DistributionPoint, dp) {
				continue
			}
			// 3. Indirect CRLs require an explicit authorizing cRLIssuer.
			if idp.IndirectCRL {
				if len(dp.CRLIssuer) == 0 {
					return ErrIndirectNotAuthorized
				}
				if !generalNamesIntersect(indirectIssuerNames(idp), dp.CRLIssuer) {
					return fmt.Errorf("%w: cRLIssuer does not name the indirect CRL issuer", ErrIndirectNotAuthorized)
				}
			}
			if dp.hasReasons {
				required |= dp.Reasons
			} else {
				required |= AllReasons()
			}
			matched = true
		}
		if !matched {
			return ErrIDPNameMismatch
		}

		// 4. Reason partition coverage.
		if idp.hasOnlySomeReasons {
			missing := required &^ idp.OnlySomeReasons
			if missing != 0 {
				return fmt.Errorf("%w: missing reason bits %#x (required %#x, covered %#x)",
					ErrReasonsNotCovered, uint16(missing), uint16(required), uint16(idp.OnlySomeReasons))
			}
		}
	}

	return nil
}

// indirectIssuerNames returns the GeneralNames that the certificate's
// cRLIssuer must reference for an indirect CRL. The IDP distribution point
// full name is the authoritative issuer name set in this implementation.
func indirectIssuerNames(idp *IDP) []asn1.RawValue {
	if idp == nil || idp.DistributionPoint == nil {
		return nil
	}
	return idp.DistributionPoint.FullName
}

// CheckCertificate performs scope validation and returns the merged
// revocation state for cert.
func (m *MergedCRL) CheckCertificate(cert *x509.Certificate) (*CertificateStatus, error) {
	if err := m.Base.CheckScope(cert); err != nil {
		return nil, err
	}
	entry := m.Lookup(cert.SerialNumber)
	if entry == nil {
		return &CertificateStatus{State: StateGood, Reason: ReasonUnspecified}, nil
	}
	status := &CertificateStatus{
		Entry:  entry,
		Reason: entry.Reason,
	}
	if entry.Reason == ReasonCertificateHold {
		status.State = StateHold
	} else {
		status.State = StateRevoked
	}
	return status, nil
}

func generalNamesIntersect(a, b []asn1.RawValue) bool {
	for _, x := range a {
		for _, y := range b {
			if x.Tag == y.Tag && x.Class == y.Class && bytes.Equal(x.FullBytes, y.FullBytes) {
				return true
			}
		}
	}
	return false
}

// certDPMatchesIDP compares an IDP distribution point name with a parsed
// certificate distribution point name.
func certDPMatchesIDP(idpName *DistributionPointName, dp CertDistributionPoint) bool {
	if idpName == nil {
		return false
	}
	if len(idpName.FullName) > 0 || len(dp.FullName) > 0 {
		return generalNamesIntersect(idpName.FullName, dp.FullName)
	}
	return bytes.Equal(idpName.RelativeName.FullBytes, dp.RelativeName.FullBytes) &&
		len(idpName.RelativeName.FullBytes) > 0
}

// URIGeneralName builds a uniformResourceIdentifier GeneralName for tests and
// for callers constructing IDP/DP structures directly.
func URIGeneralName(uri string) (asn1.RawValue, error) {
	der, err := asn1.MarshalWithParams(uri, "tag:6")
	if err != nil {
		return asn1.RawValue{}, err
	}
	var rv asn1.RawValue
	if _, err := asn1.Unmarshal(der, &rv); err != nil {
		return asn1.RawValue{}, err
	}
	return rv, nil
}

// LookupOnCRL searches a single (unmerged) CRL for serial. It is mainly useful
// when only a Base CRL is deployed.
func (c *CRL) LookupOnCRL(serial *big.Int) *RevokedEntry {
	if c == nil {
		return nil
	}
	for i := range c.Entries {
		if c.Entries[i].SerialNumber.Cmp(serial) == 0 {
			e := c.Entries[i]
			return &e
		}
	}
	return nil
}
