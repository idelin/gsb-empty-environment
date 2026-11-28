// Package crlmerge implements strict, dependency-free parsing, verification,
// scope checking and RFC 5280 section 5.2.4 merging of X.509 v2 Base CRLs and
// Delta CRLs.
//
// All CRL extension decoding and merge decisions are implemented on top of
// encoding/asn1. The crypto/x509 package is only used to consume the issuer
// certificate public material (public key, subject key identifier, key usage)
// and to describe queried certificates; there are no external dependencies.
//
// # Security properties
//
// ParseCRL only accepts X.509 v2 CRLs (version == 1) and rejects trailing
// DER bytes, duplicate extensions, negative CRL numbers, a non-critical
// deltaCRLIndicator or issuingDistributionPoint, and any unknown critical
// extension. Verify enforces the cRLSign key usage, issuer DN/AKI binding,
// the thisUpdate <= now < nextUpdate freshness window (a missing nextUpdate
// is rejected, blocking frozen-CRL replay), and a signature over the original
// TBSCertList DER using RSA PKCS#1 v1.5 or ECDSA with SHA-256/384/512.
//
// Merge refuses cross-generation or rolled-back deltas (Base.cRLNumber >=
// Delta.baseCRLNumber and Delta.cRLNumber > Base.cRLNumber) and requires
// identical issuer DN, AKI and IDP scope. A removeFromCRL (reason 8) entry
// only releases a certificate that the Base CRL placed on certificateHold;
// attempting to un-revoke a permanently revoked certificate is recorded in
// MergedCRL.Violations while the entry stays revoked.
//
// CheckScope / CheckCertificate enforce the IDP certificate-type flags,
// indirect-CRL authorization and onlySomeReasons coverage so a partitioned
// CRL cannot be used to fabricate a "not revoked" answer.
//
// # Typical flow
//
//	merged, err := crlmerge.VerifyAndMerge(baseDER, deltaDER, issuerCert, now)
//	if err != nil {
//	    // classify with errors.Is(err, crlmerge.ErrExpiredCRL), ...
//	}
//	status, err := merged.CheckCertificate(leafCert)
//	if err != nil {
//	    // scope mismatch: do not treat the certificate as good
//	}
//	// status.State is crlmerge.StateGood, StateHold or StateRevoked.
package crlmerge
