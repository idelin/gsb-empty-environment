package openpgp

import (
	"bytes"
	"crypto/ed25519"
	"fmt"
	"time"
)

type validatedKey struct {
	key        *PublicKey
	flags      uint8
	hasFlags   bool
	expiration uint32
	hasExpiry  bool
	revoked    bool
}

type validatedSubkey struct {
	key     *validatedKey
	bound   bool
	binding *Signature
	crossOK bool
	cross   *Signature
}

type validatedCertificate struct {
	primary *validatedKey
	subkeys []*validatedSubkey
}

// Validate authenticates the certificate's self-signatures, subkey bindings,
// cross-signatures, revocation signatures, and primary-key validity metadata.
// A signature by an expired or revoked primary key is always rejected. Subkeys
// are retained in the result so callers can reject only the signing subkey that
// is revoked, expired, unbound, or lacks signing capability.
func (c *Certificate) Validate(now time.Time) error {
	validated, err := c.validate(now)
	if err != nil {
		return err
	}
	if validated.primary.revoked {
		return fmt.Errorf("%w: primary key", ErrRevokedKey)
	}
	if keyExpired(validated.primary, now) {
		return fmt.Errorf("%w: primary key", ErrExpiredKey)
	}
	return nil
}

// VerifyDetached verifies an RFC 4880/9580 binary detached signature.
//
// signature must contain exactly one Signature packet. A zero now uses the
// current local time; supplying a fixed time is recommended for offline
// gateways.
func (c *Certificate) VerifyDetached(data, signature []byte, now time.Time) error {
	sig, err := ParseSignature(signature)
	if err != nil {
		return err
	}
	return c.VerifyDetachedSignature(data, sig, now)
}

// VerifyDetachedSignature verifies an already parsed binary detached signature.
func (c *Certificate) VerifyDetachedSignature(data []byte, sig *Signature, now time.Time) error {
	if sig == nil {
		return fmt.Errorf("%w: nil signature", ErrInvalidSignature)
	}
	validated, err := c.validate(normalizeNow(now))
	if err != nil {
		return err
	}
	if sig.Type != SigTypeBinary {
		return fmt.Errorf("%w: detached verification requires a binary signature, got type %#x", ErrInvalidSignature, sig.Type)
	}
	return verifyWithValidatedKey(validated, data, sig, SigTypeBinary, normalizeNow(now))
}

// VerifyMessage verifies a strictly laid-out signed message of exactly one
// Literal Data packet followed by exactly one Signature packet. The signature
// covers the literal packet contents; every byte in message must be part of
// that two-packet structure.
func (c *Certificate) VerifyMessage(message []byte, now time.Time) (*LiteralData, error) {
	literal, sig, err := ParseSignedMessage(message)
	if err != nil {
		return nil, err
	}
	if literal.Format != 'b' {
		return nil, fmt.Errorf("%w: only binary literal data is accepted", ErrInvalidSignature)
	}
	validated, err := c.validate(normalizeNow(now))
	if err != nil {
		return nil, err
	}
	if err := verifyWithValidatedKey(validated, literal.Data, sig, SigTypeBinary, normalizeNow(now)); err != nil {
		return nil, err
	}
	return literal, nil
}

// VerifyDetached is a convenience wrapper for a parsed certificate and encoded
// detached signature.
func VerifyDetached(cert *Certificate, data, signature []byte, now time.Time) error {
	if cert == nil {
		return fmt.Errorf("%w: nil certificate", ErrMalformedPacket)
	}
	return cert.VerifyDetached(data, signature, now)
}

// VerifyMessage is a convenience wrapper for a parsed certificate and encoded
// signed message.
func VerifyMessage(cert *Certificate, message []byte, now time.Time) (*LiteralData, error) {
	if cert == nil {
		return nil, fmt.Errorf("%w: nil certificate", ErrMalformedPacket)
	}
	return cert.VerifyMessage(message, now)
}

// ParseSignedMessage enforces the only accepted inline signed-message layout:
// Literal Data followed by Signature, with no additional packets or trailing
// bytes.
func ParseSignedMessage(message []byte) (*LiteralData, *Signature, error) {
	packets, err := DecodePackets(message)
	if err != nil {
		return nil, nil, err
	}
	if len(packets) != 2 {
		return nil, nil, fmt.Errorf("%w: signed message must contain exactly two packets", ErrUnsignedPayload)
	}
	if packets[0].Header.Tag != TagLiteralData {
		return nil, nil, fmt.Errorf("%w: signed message must begin with literal data", ErrUnsignedPayload)
	}
	if packets[1].Header.Tag != TagSignature {
		return nil, nil, fmt.Errorf("%w: signed message must end with a signature", ErrUnsignedPayload)
	}
	literal, err := ParseLiteralDataBody(packets[0].Body)
	if err != nil {
		return nil, nil, err
	}
	sig, err := ParseSignatureBody(packets[1].Body)
	if err != nil {
		return nil, nil, err
	}
	return literal, sig, nil
}

func (c *Certificate) validate(now time.Time) (*validatedCertificate, error) {
	now = normalizeNow(now)
	if c == nil || c.Primary == nil {
		return nil, fmt.Errorf("%w: missing primary key", ErrMalformedPacket)
	}
	if err := checkKeyUsable(c.Primary, now); err != nil {
		return nil, err
	}

	out := &validatedCertificate{primary: &validatedKey{key: c.Primary}}

	latestSelf, err := c.latestPrimaryMetadata(now)
	if err != nil {
		return nil, err
	}
	if latestSelf != nil {
		out.primary.flags = latestSelf.KeyFlags
		out.primary.hasFlags = latestSelf.HasKeyFlags
		out.primary.expiration = latestSelf.KeyExpirationSeconds
		out.primary.hasExpiry = latestSelf.HasKeyExpiration
	}

	for _, revocation := range c.Revocations {
		if revocation.Type != SigTypeKeyRevocation {
			continue
		}
		if verifySignatureWithKey(c.Primary, c.Primary.Body, revocation, SigTypeKeyRevocation, now) == nil {
			out.primary.revoked = true
			break
		}
	}

	for _, subkey := range c.Subkeys {
		state, err := c.validateSubkey(subkey, now)
		if err != nil {
			return nil, err
		}
		out.subkeys = append(out.subkeys, state)
	}
	return out, nil
}

func (c *Certificate) latestPrimaryMetadata(now time.Time) (*Signature, error) {
	var latest *Signature
	consider := func(sig *Signature, signedData []byte, expectedType uint8) error {
		if sig.Type != expectedType {
			return nil
		}
		if verifySignatureWithKey(c.Primary, signedData, sig, expectedType, now) != nil {
			return nil
		}
		if latest == nil || sig.CreationTime.After(latest.CreationTime) {
			latest = sig
			return nil
		}
		if sig.CreationTime.Equal(latest.CreationTime) && !sameKeyMetadata(latest, sig) {
			return fmt.Errorf("%w: conflicting self-signatures at the same creation time", ErrInvalidBinding)
		}
		return nil
	}

	for _, uid := range c.UserIDs {
		for _, sig := range uid.Certifications {
			switch sig.Type {
			case SigTypeGenericCert, SigTypePersonaCert, SigTypeCasualCert, SigTypePositiveCert:
				data := append(cloneBytes(c.Primary.Body), uid.ID...)
				if err := consider(sig, data, sig.Type); err != nil {
					return nil, err
				}
			}
		}
	}
	for _, sig := range c.DirectSignatures {
		if err := consider(sig, c.Primary.Body, SigTypeDirectKey); err != nil {
			return nil, err
		}
	}
	return latest, nil
}

func (c *Certificate) validateSubkey(subkey *Subkey, now time.Time) (*validatedSubkey, error) {
	if subkey == nil || subkey.Key == nil {
		return nil, fmt.Errorf("%w: nil subkey", ErrMalformedPacket)
	}
	if err := checkKeyUsable(subkey.Key, now); err != nil {
		return nil, err
	}

	state := &validatedSubkey{key: &validatedKey{key: subkey.Key}}
	bindingData := append(cloneBytes(c.Primary.Body), subkey.Key.Body...)

	for _, revocation := range subkey.Revocations {
		if verifySignatureWithKey(c.Primary, bindingData, revocation, SigTypeSubkeyRevocation, now) == nil {
			state.key.revoked = true
			break
		}
	}

	var latestBinding *Signature
	for _, binding := range subkey.Bindings {
		if verifySignatureWithKey(c.Primary, bindingData, binding, SigTypeSubkeyBinding, now) != nil {
			continue
		}
		if latestBinding == nil || binding.CreationTime.After(latestBinding.CreationTime) {
			latestBinding = binding
			continue
		}
		if binding.CreationTime.Equal(latestBinding.CreationTime) && !sameKeyMetadata(latestBinding, binding) {
			return nil, fmt.Errorf("%w: conflicting subkey bindings at the same creation time", ErrInvalidBinding)
		}
	}
	if latestBinding != nil {
		state.bound = true
		state.binding = latestBinding
		state.key.flags = latestBinding.KeyFlags
		state.key.hasFlags = latestBinding.HasKeyFlags
		state.key.expiration = latestBinding.KeyExpirationSeconds
		state.key.hasExpiry = latestBinding.HasKeyExpiration
	}

	var crossCandidates []*Signature
	if latestBinding != nil && latestBinding.EmbeddedSignature != nil &&
		latestBinding.EmbeddedSignature.Type == SigTypePrimaryBinding {
		crossCandidates = append(crossCandidates, latestBinding.EmbeddedSignature)
	}
	crossCandidates = append(crossCandidates, subkey.CrossSignatures...)

	for _, cross := range crossCandidates {
		if cross == nil || cross.Type != SigTypePrimaryBinding {
			continue
		}
		if verifySignatureWithKey(subkey.Key, bindingData, cross, SigTypePrimaryBinding, now) != nil {
			continue
		}
		state.crossOK = true
		state.cross = cross
		if latestBinding == nil || !cross.CreationTime.Before(latestBinding.CreationTime) {
			break
		}
	}
	return state, nil
}

func verifyWithValidatedKey(cert *validatedCertificate, signedData []byte, sig *Signature, expectedType uint8, now time.Time) error {
	if sig == nil {
		return fmt.Errorf("%w: nil signature", ErrInvalidSignature)
	}
	if len(sig.IssuerFingerprint) == 0 {
		return fmt.Errorf("%w: missing hashed issuer fingerprint", ErrUnauthenticatedSubpacket)
	}
	if cert.primary.revoked {
		return fmt.Errorf("%w: primary key", ErrRevokedKey)
	}

	var signer *validatedKey
	var subkey *validatedSubkey

	switch {
	case bytes.Equal(sig.IssuerFingerprint, cert.primary.key.Fingerprint):
		signer = cert.primary

	default:
		for _, candidate := range cert.subkeys {
			if bytes.Equal(sig.IssuerFingerprint, candidate.key.key.Fingerprint) {
				if signer != nil {
					return fmt.Errorf("%w: ambiguous issuer fingerprint", ErrInvalidSignature)
				}
				signer = candidate.key
				subkey = candidate
			}
		}
	}
	if signer == nil {
		return fmt.Errorf("%w: issuer is not present in the certificate", ErrInvalidSignature)
	}

	if signer.revoked {
		return fmt.Errorf("%w: signing key", ErrRevokedKey)
	}
	if keyExpired(signer, now) {
		return fmt.Errorf("%w: signing key", ErrExpiredKey)
	}
	if signer.hasFlags && signer.flags&KeyFlagSign == 0 {
		return fmt.Errorf("%w: key lacks the sign-data flag", ErrInvalidBinding)
	}
	if subkey != nil {
		if !subkey.bound {
			return fmt.Errorf("%w: signer subkey has no authenticated primary-key binding", ErrInvalidBinding)
		}
		if !subkey.key.hasFlags || subkey.key.flags&KeyFlagSign == 0 {
			return fmt.Errorf("%w: signer subkey lacks a hashed sign-data key flag", ErrInvalidBinding)
		}
		if !subkey.crossOK {
			return fmt.Errorf("%w: signer subkey has no valid primary-key cross-signature", ErrInvalidBinding)
		}
	}
	return verifySignatureWithKey(signer.key, signedData, sig, expectedType, now)
}

func verifySignatureWithKey(key *PublicKey, signedData []byte, sig *Signature, expectedType uint8, now time.Time) error {
	if sig == nil {
		return fmt.Errorf("%w: nil signature", ErrInvalidSignature)
	}
	if key == nil || len(key.Ed25519) != ed25519.PublicKeySize {
		return fmt.Errorf("%w: key cannot verify Ed25519 signatures", ErrInvalidSignature)
	}
	if sig.Type != expectedType {
		return fmt.Errorf("%w: signature type %#x, expected %#x", ErrInvalidSignature, sig.Type, expectedType)
	}
	if sig.PublicKeyAlgorithm != key.Algorithm {
		return fmt.Errorf("%w: signature algorithm does not match key algorithm", ErrInvalidSignature)
	}
	if sig.HashAlgorithm != HashAlgoSHA256 && sig.HashAlgorithm != HashAlgoSHA512 {
		return fmt.Errorf("%w: hash algorithm %d", ErrUnsupportedPacket, sig.HashAlgorithm)
	}
	if !sig.HasCreationTime {
		return fmt.Errorf("%w: missing hashed signature creation time", ErrUnauthenticatedSubpacket)
	}
	if sig.CreationTime.After(now) {
		return fmt.Errorf("%w: signature creation time is in the future", ErrInvalidSignature)
	}
	if key.Created.After(sig.CreationTime) {
		return fmt.Errorf("%w: signature predates its key", ErrInvalidSignature)
	}
	if sig.HasSignatureExpiration && sig.SignatureExpiration != 0 {
		expires := sig.CreationTime.Add(time.Duration(sig.SignatureExpiration) * time.Second)
		if !now.Before(expires) {
			return fmt.Errorf("%w", ErrExpiredSignature)
		}
	}
	if len(sig.IssuerFingerprint) == 0 {
		return fmt.Errorf("%w: missing hashed issuer fingerprint", ErrUnauthenticatedSubpacket)
	}
	if !bytes.Equal(sig.IssuerFingerprint, key.Fingerprint) {
		return fmt.Errorf("%w: issuer fingerprint mismatch", ErrInvalidSignature)
	}
	if sig.HasIssuerKeyID && sig.IssuerKeyID != key.KeyID {
		return fmt.Errorf("%w: issuer key ID mismatch", ErrInvalidSignature)
	}

	digest, err := sig.digest(signedData)
	if err != nil {
		return err
	}
	if len(digest) < 2 || !bytes.Equal(digest[:2], sig.SignedHashPrefix[:]) {
		return fmt.Errorf("%w: signed-hash prefix mismatch", ErrInvalidSignature)
	}
	if len(sig.SignatureMaterial) != ed25519.SignatureSize {
		return fmt.Errorf("%w: Ed25519 signature length %d", ErrInvalidSignature, len(sig.SignatureMaterial))
	}
	if !ed25519.Verify(key.Ed25519, digest, sig.SignatureMaterial) {
		return fmt.Errorf("%w: Ed25519 verification failed", ErrInvalidSignature)
	}
	return nil
}

func checkKeyUsable(key *PublicKey, now time.Time) error {
	if key == nil {
		return fmt.Errorf("%w: nil key", ErrMalformedPacket)
	}
	if len(key.Ed25519) != ed25519.PublicKeySize {
		return fmt.Errorf("%w: invalid Ed25519 key", ErrMalformedPacket)
	}
	if key.Created.After(now) {
		return fmt.Errorf("%w: key creation time is in the future", ErrExpiredKey)
	}
	return nil
}

func keyExpired(key *validatedKey, now time.Time) bool {
	if key == nil || !key.hasExpiry || key.expiration == 0 {
		return false
	}
	expires := key.key.Created.Add(time.Duration(key.expiration) * time.Second)
	return !now.Before(expires)
}

func sameKeyMetadata(a, b *Signature) bool {
	if a.HasKeyFlags != b.HasKeyFlags || a.KeyFlags != b.KeyFlags {
		return false
	}
	if a.HasKeyExpiration != b.HasKeyExpiration || a.KeyExpirationSeconds != b.KeyExpirationSeconds {
		return false
	}
	return true
}

func normalizeNow(now time.Time) time.Time {
	if now.IsZero() {
		return time.Now().UTC()
	}
	return now.UTC()
}
