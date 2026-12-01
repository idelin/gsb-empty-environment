// Package ocspverify verifies RFC 6960 OCSP responses with only the Go
// standard library.
//
// It contains a strict hand-written DER decoder for OCSP structures, parses
// OCSPResponse, BasicOCSPResponse and ResponseData, independently recomputes
// CertID issuer name/key hashes and serial numbers, verifies either the
// issuing CA or an authorized delegated OCSP responder, and enforces the
// response time window and optional request Nonce.
//
// Typical use:
//
//	responseDER := stapledOCSPResponse
//	leaf, _ := x509.ParseCertificate(leafDER)
//	issuer, _ := x509.ParseCertificate(issuerDER)
//	policy := ocspverify.DefaultPolicy()
//	policy.ExpectedNonce = requestNonce // empty when the request had no Nonce
//	result, err := ocspverify.VerifyResponse(responseDER, leaf, issuer, policy)
//	if err != nil {
//	    // Reject the stapled or fetched response.
//	}
//	switch result.Status {
//	case ocspverify.CertGood:
//	    // Certificate is not revoked.
//	case ocspverify.CertRevoked:
//	    // Use result.SingleResponse.Status.RevokedAt and Reason.
//	case ocspverify.CertUnknown:
//	    // Treat according to policy.
//	}
package ocspverify
