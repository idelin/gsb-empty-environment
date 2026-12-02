package usm

import (
	"crypto/hmac"
	"crypto/sha256"
	"hash"
)

// RFC3414PasswordKey expands a passphrase with the RFC 3414 Appendix A
// repetition construction and applies the supplied digest. For the required
// HMAC-SHA-256 profile, pass sha256.New.
func RFC3414PasswordKey(password string, newHash func() hash.Hash) []byte {
	if newHash == nil {
		newHash = sha256.New
	}
	digest := newHash()
	passwordBytes := []byte(password)
	if len(passwordBytes) == 0 {
		return digest.Sum(nil)
	}

	const chunkSize = 64 * 1024
	chunk := make([]byte, chunkSize)
	for written := 0; written < PasswordExpansionOctets; {
		count := chunkSize
		if remaining := PasswordExpansionOctets - written; remaining < count {
			count = remaining
		}
		for i := 0; i < count; i++ {
			chunk[i] = passwordBytes[(written+i)%len(passwordBytes)]
		}
		digest.Write(chunk[:count])
		written += count
	}
	return digest.Sum(nil)
}

// PasswordToKeySHA256 returns Ku, the 32-byte intermediate key produced by the
// RFC 3414/RFC 7860 one-mebibyte password expansion and SHA-256.
func PasswordToKeySHA256(password string) []byte {
	return RFC3414PasswordKey(password, sha256.New)
}

// LocalizeKey applies the RFC 3414 envelope Kul = H(Ku || EngineID || Ku).
func LocalizeKey(key, engineID []byte, newHash func() hash.Hash) []byte {
	if newHash == nil {
		newHash = sha256.New
	}
	digest := newHash()
	digest.Write(key)
	digest.Write(engineID)
	digest.Write(key)
	return digest.Sum(nil)
}

// LocalizeKeySHA256 returns the SHA-256 localized key Kul.
func LocalizeKeySHA256(ku, engineID []byte) []byte {
	return LocalizeKey(ku, engineID, sha256.New)
}

// DeriveLocalizedKeySHA256 implements the complete password-to-Kul derivation
// used by the HMAC-SHA-256 USM profile.
func DeriveLocalizedKeySHA256(password string, engineID []byte) []byte {
	ku := PasswordToKeySHA256(password)
	return LocalizeKeySHA256(ku, engineID)
}

// LocalizeKeyHMACSHA256 derives an EngineID-diversified key with
// HMAC-SHA-256(Ku, EngineID). The default USM pipeline uses the RFC 3414
// envelope in LocalizeKeySHA256; this helper supports deployments that explicitly
// require an HMAC-based localization profile.
func LocalizeKeyHMACSHA256(ku, engineID []byte) []byte {
	return HMACSHA256(ku, engineID)
}

// DeriveLocalizedKeyHMACSHA256 performs password expansion followed by the
// explicit HMAC-SHA-256 EngineID diversification variant.
func DeriveLocalizedKeyHMACSHA256(password string, engineID []byte) []byte {
	ku := PasswordToKeySHA256(password)
	return LocalizeKeyHMACSHA256(ku, engineID)
}

// HMACSHA256 computes the keyed digest used for USM authentication.
func HMACSHA256(key, message []byte) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(message)
	return mac.Sum(nil)
}

// ComputeAuthDigest computes the USM authentication value over a complete
// message whose msgAuthenticationParameters field contains zeros.
func ComputeAuthDigest(authKey, zeroedWholeMessage []byte) []byte {
	return HMACSHA256(authKey, zeroedWholeMessage)
}
