package crlmerge

import (
	"crypto/x509/pkix"
	"encoding/asn1"
	"math/big"
	"testing"
	"time"
)

func TestIDPRelativeNameScope(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	// Build an IDP that uses nameRelativeToCRLIssuer instead of fullName.
	rdn := pkix.RDNSequence{
		{{Type: asn1.ObjectIdentifier{2, 5, 4, 3}, Value: "partition-cn"}},
	}
	rdnDER, err := asn1.Marshal(rdn)
	if err != nil {
		t.Fatal(err)
	}
	var rdnRaw asn1.RawValue
	if _, err := asn1.Unmarshal(rdnDER, &rdnRaw); err != nil {
		t.Fatal(err)
	}
	// nameRelativeToCRLIssuer is [1]; wrap the RDN body, then the IDP [0].
	relativeElement := appendImplicitTag(1, rdnRaw.Bytes)
	idpNameElement := appendImplicitTag(0, relativeElement)

	idpValue := issuingDistributionPointASN1{
		DistributionPoint: asn1.RawValue{FullBytes: idpNameElement},
	}
	idpExt := mustExt(t, oidIssuingDistributionPoint, true, idpValue)

	spec := baseSpec(now)
	spec.IDP = nil
	exts := []extension{
		mustExt(t, oidAuthorityKeyIdentifier, false, authorityKeyIdentifierASN1{
			KeyIdentifier: ca.cert.SubjectKeyId,
		}),
		mustExt(t, oidCRLNumber, false, big.NewInt(spec.Number)),
		idpExt,
	}
	der := buildCRLWithExtensions(t, ca, spec, exts)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("parse relative-name IDP CRL: %v", err)
	}
	if crl.IDP == nil || crl.IDP.DistributionPoint == nil ||
		len(crl.IDP.DistributionPoint.RelativeName.FullBytes) == 0 {
		t.Fatal("relative name IDP not parsed")
	}

	// Certificate DP carrying the same relative name must match.
	dpValue, err := asn1.Marshal([]distributionPointASN1{{
		DistributionPoint: asn1.RawValue{FullBytes: idpNameElement},
	}})
	if err != nil {
		t.Fatal(err)
	}
	dps, err := parseDPsFromValue(t, dpValue)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScopeWithDPs(false, dps); err != nil {
		t.Fatalf("matching relative name should pass: %v", err)
	}

	// A different relative name must not match.
	otherRDN := pkix.RDNSequence{
		{{Type: asn1.ObjectIdentifier{2, 5, 4, 3}, Value: "other-partition"}},
	}
	otherDER, err := asn1.Marshal(otherRDN)
	if err != nil {
		t.Fatal(err)
	}
	var otherRaw asn1.RawValue
	if _, err := asn1.Unmarshal(otherDER, &otherRaw); err != nil {
		t.Fatal(err)
	}
	otherValue, err := asn1.Marshal([]distributionPointASN1{{
		DistributionPoint: asn1.RawValue{
			FullBytes: appendImplicitTag(0, appendImplicitTag(1, otherRaw.Bytes)),
		},
	}})
	if err != nil {
		t.Fatal(err)
	}
	otherDPs, err := parseDPsFromValue(t, otherValue)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScopeWithDPs(false, otherDPs); err == nil {
		t.Fatal("different relative name must not match")
	}
}

func parseDPsFromValue(t testingHelper, value []byte) ([]CertDistributionPoint, error) {
	t.Helper()
	var dps []distributionPointASN1
	if rest, err := asn1.Unmarshal(value, &dps); err != nil {
		return nil, err
	} else if len(rest) != 0 {
		t.Fatal("trailing bytes in DP value")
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
