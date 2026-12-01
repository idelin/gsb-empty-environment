package ocspverify

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/rsa"
	"crypto/subtle"
	"crypto/x509"
	"fmt"
	"time"
)

func verifyOCSPSignature(basic *BasicOCSPResponse, publicKey crypto.PublicKey) error {
	if basic == nil || publicKey == nil {
		return fmt.Errorf("%w: missing response or public key", ErrSignature)
	}
	oid := basic.SignatureAlgorithm.OID
	signed := basic.TBSResponseData
	signature := basic.Signature

	switch {
	case oid.Equal(OIDSHA1WithRSA), oid.Equal(OIDSHA256WithRSA), oid.Equal(OIDSHA384WithRSA), oid.Equal(OIDSHA512WithRSA):
		rsaPublicKey, ok := publicKey.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("%w: RSA algorithm used with %T public key", ErrSignature, publicKey)
		}
		hash, err := rsaSignatureHash(oid)
		if err != nil {
			return err
		}
		digest := hashBytes(hash, signed)
		if err := rsa.VerifyPKCS1v15(rsaPublicKey, hash, digest, signature); err != nil {
			return fmt.Errorf("%w: RSA PKCS#1 v1.5 verification failed: %v", ErrSignature, err)
		}
		return nil

	case oid.Equal(OIDECDSAWithSHA1), oid.Equal(OIDECDSAWithSHA256), oid.Equal(OIDECDSAWithSHA384), oid.Equal(OIDECDSAWithSHA512):
		ecdsaPublicKey, ok := publicKey.(*ecdsa.PublicKey)
		if !ok {
			return fmt.Errorf("%w: ECDSA algorithm used with %T public key", ErrSignature, publicKey)
		}
		hash, err := ecdsaSignatureHash(oid)
		if err != nil {
			return err
		}
		digest := hashBytes(hash, signed)
		if !ecdsa.VerifyASN1(ecdsaPublicKey, digest, signature) {
			return fmt.Errorf("%w: ECDSA signature does not match tbsResponseData", ErrSignature)
		}
		return nil

	case oid.Equal(OIDEd25519):
		ed25519PublicKey, ok := publicKey.(ed25519.PublicKey)
		if !ok {
			return fmt.Errorf("%w: Ed25519 algorithm used with %T public key", ErrSignature, publicKey)
		}
		if !ed25519.Verify(ed25519PublicKey, signed, signature) {
			return fmt.Errorf("%w: Ed25519 signature does not match tbsResponseData", ErrSignature)
		}
		return nil

	case oid.Equal(OIDRSAPSS):
		return fmt.Errorf("%w: RSASSA-PSS parameters must be parsed according to RFC 6960 policy", ErrUnsupportedSignature)

	default:
		return fmt.Errorf("%w: OID %s", ErrUnsupportedSignature, oid.String())
	}
}

func rsaSignatureHash(oid OID) (crypto.Hash, error) {
	switch {
	case oid.Equal(OIDSHA1WithRSA):
		return crypto.SHA1, nil
	case oid.Equal(OIDSHA256WithRSA):
		return crypto.SHA256, nil
	case oid.Equal(OIDSHA384WithRSA):
		return crypto.SHA384, nil
	case oid.Equal(OIDSHA512WithRSA):
		return crypto.SHA512, nil
	default:
		return 0, fmt.Errorf("%w: %s", ErrUnsupportedSignature, oid.String())
	}
}

func ecdsaSignatureHash(oid OID) (crypto.Hash, error) {
	switch {
	case oid.Equal(OIDECDSAWithSHA1):
		return crypto.SHA1, nil
	case oid.Equal(OIDECDSAWithSHA256):
		return crypto.SHA256, nil
	case oid.Equal(OIDECDSAWithSHA384):
		return crypto.SHA384, nil
	case oid.Equal(OIDECDSAWithSHA512):
		return crypto.SHA512, nil
	default:
		return 0, fmt.Errorf("%w: %s", ErrUnsupportedSignature, oid.String())
	}
}

func hasOCSPSigningEKU(certificate *x509.Certificate) bool {
	for _, usage := range certificate.ExtKeyUsage {
		if usage == x509.ExtKeyUsageOCSPSigning {
			return true
		}
	}
	for _, oid := range certificate.UnknownExtKeyUsage {
		if OID(oid).Equal(OIDEKUOCSPSigning) {
			return true
		}
	}
	return false
}

func authorizeDelegatedResponder(responder, issuer *x509.Certificate, now time.Time) error {
	if responder == nil || issuer == nil {
		return fmt.Errorf("%w: responder and issuer certificates are required", ErrCertificateChain)
	}
	if !bytes.Equal(responder.RawIssuer, issuer.RawSubject) {
		return fmt.Errorf("%w: responder issuer Name does not match configured issuer", ErrCertificateChain)
	}
	if !issuer.IsCA {
		return fmt.Errorf("%w: configured issuer certificate is not a CA", ErrCertificateChain)
	}
	if issuer.KeyUsage != 0 && issuer.KeyUsage&x509.KeyUsageCertSign == 0 {
		return fmt.Errorf("%w: configured issuer lacks keyCertSign", ErrCertificateChain)
	}
	if err := issuer.CheckSignature(responder.SignatureAlgorithm, responder.RawTBSCertificate, responder.Signature); err != nil {
		return fmt.Errorf("%w: %v", ErrCertificateChain, err)
	}
	if now.Before(responder.NotBefore) || now.After(responder.NotAfter) {
		return fmt.Errorf("%w: responder validity %s..%s does not cover %s",
			ErrCertificateValidity, responder.NotBefore.Format("2006-01-02T15:04:05Z"),
			responder.NotAfter.Format("2006-01-02T15:04:05Z"), now.Format("2006-01-02T15:04:05Z"))
	}
	if responder.IsCA {
		return fmt.Errorf("%w: delegated responder certificate has CA basic constraint", ErrUnauthorizedResponder)
	}
	if !hasOCSPSigningEKU(responder) {
		return fmt.Errorf("%w: certificate lacks EKU %s", ErrUnauthorizedResponder, OIDEKUOCSPSigning.String())
	}
	return nil
}

func responderIDMatches(identity ResponderID, certificate *x509.Certificate) error {
	if certificate == nil {
		return fmt.Errorf("%w: nil signing certificate", ErrResponderIdentity)
	}
	switch identity.Kind {
	case ResponderByName:
		if !bytes.Equal(identity.NameDER, certificate.RawSubject) {
			return fmt.Errorf("%w: byName %s does not equal signer subject %s",
				ErrResponderIdentity, string(identity.NameDER), string(certificate.RawSubject))
		}
		return nil

	case ResponderByKey:
		expected, err := responderKeyHash(certificate)
		if err != nil {
			return fmt.Errorf("%w: %v", ErrResponderIdentity, err)
		}
		if subtle.ConstantTimeCompare(identity.KeyHash, expected) != 1 {
			return fmt.Errorf("%w: byKey hash does not match signer public key", ErrResponderIdentity)
		}
		return nil

	default:
		return fmt.Errorf("%w: unknown ResponderID kind %d", ErrResponderIdentity, identity.Kind)
	}
}
