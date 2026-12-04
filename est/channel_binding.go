package est

import (
	"crypto/subtle"
	"crypto/x509"
	"errors"
	"fmt"
)

var (
	// ErrChannelBindingMismatch is returned when the CSR challengePassword does
	// not match the tls-unique channel binding of the TLS connection.
	ErrChannelBindingMismatch = errors.New("est: challengePassword does not match tls-unique channel binding")

	// ErrEmptyChannelBinding is returned when the TLS layer cannot provide a
	// tls-unique value, so proof-of-possession binding cannot be evaluated.
	ErrEmptyChannelBinding = errors.New("est: empty tls-unique channel binding")
)

// VerifyChannelBinding implements the EST proof-of-possession channel binding
// of RFC 7030 Section 3.7. The CSR must carry a challengePassword attribute
// whose value is the Base64 encoding of the tls-unique channel binding data
// (RFC 5929) for the connection carrying the request. Comparison runs in
// constant time so attackers cannot probe prefixes of the binding value.
//
// For TLS 1.2, tlsUnique is the Finished message from the first handshake; for
// TLS 1.3 the tls-unique construct is not defined and an explicit binder (for
// example one derived from the exporter per RFC 9266) should be supplied
// instead. The caller obtains tlsUnique from the TLS session and passes it in.
func VerifyChannelBinding(csrDER []byte, tlsUnique []byte) error {
	csr, err := ParseCSR(csrDER)
	if err != nil {
		return err
	}
	return VerifyCSRChannelBinding(csr, tlsUnique)
}

// VerifyCSRChannelBinding is VerifyChannelBinding for an already parsed CSR.
func VerifyCSRChannelBinding(csr *x509.CertificateRequest, tlsUnique []byte) error {
	if len(tlsUnique) == 0 {
		return ErrEmptyChannelBinding
	}

	challenge, err := ChallengePassword(csr)
	if err != nil {
		return err
	}

	decoded, err := decodeBase64Challenge(challenge)
	if err != nil {
		return fmt.Errorf("%w: challengePassword is not base64: %v", ErrChannelBindingMismatch, err)
	}

	if subtle.ConstantTimeCompare(decoded, tlsUnique) != 1 {
		return ErrChannelBindingMismatch
	}
	return nil
}

// decodeBase64Challenge allows standard and URL Base64, with or without
// padding; the shared decoder already covers all four encodings.
func decodeBase64Challenge(value string) ([]byte, error) {
	return decodeBase64DER([]byte(value))
}
