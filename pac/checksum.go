package pac

import (
	"crypto/aes"
	"crypto/hmac"
	"crypto/md5"
	"crypto/sha1"
	"encoding/binary"
	"fmt"
)

// DK is the Kerberos key-derivation primitive shared by RFC 3961/3962:
//
//	DK(baseKey, constant) = HMAC-SHA1(baseKey, constant)
//
// For the AES Kerberos profiles the random-to-key step is effectively the
// identity/truncation operation because the protocol keys are already
// 16 (AES-128) or 32 (AES-256) octets.
func DK(baseKey, constant []byte) []byte {
	mac := hmac.New(sha1.New, baseKey)
	mac.Write(constant)
	return mac.Sum(nil)
}

// UsageConstant encodes a Kerberos key usage number as its four-octet
// big-endian representation (RFC 3961 key-derivation input).
func UsageConstant(usage uint32) []byte {
	constant := make([]byte, 4)
	binary.BigEndian.PutUint32(constant, usage)
	return constant
}

// DeriveUsageKey derives the specific key for a key-usage-tagged Kerberos
// operation: DK(protocolKey, uint32-be(usage)). MS-PAC mandates the
// KERB_NON_KERB_CKSUM_SALT (17) usage for PAC signature operations.
func DeriveUsageKey(protocolKey []byte, usage uint32) []byte {
	return DK(protocolKey, UsageConstant(usage))
}

// PBKDF2SHA1 is PBKDF2-HMAC-SHA1 (PKCS #5 v2.0 / RFC 2898), the password
// key-stretching building block used by the RFC 3962 AES string-to-key
// derivation. It is provided so the audit service can derive long-term AES
// keys from secret material without third-party modules.
func PBKDF2SHA1(password, salt []byte, iterations, keyLength int) []byte {
	if iterations <= 0 {
		iterations = 1
	}
	hashLength := sha1.Size
	blocks := (keyLength + hashLength - 1) / hashLength
	output := make([]byte, 0, blocks*hashLength)

	prf := hmac.New(sha1.New, password)
	for block := 1; block <= blocks; block++ {
		blockInput := make([]byte, len(salt)+4)
		copy(blockInput, salt)
		binary.BigEndian.PutUint32(blockInput[len(salt):], uint32(block))

		prf.Reset()
		prf.Write(blockInput)
		u := prf.Sum(nil)
		t := append([]byte(nil), u...)

		for iteration := 1; iteration < iterations; iteration++ {
			prf.Reset()
			prf.Write(u)
			u = prf.Sum(nil)
			for i := range t {
				t[i] ^= u[i]
			}
		}
		output = append(output, t...)
	}
	return output[:keyLength]
}

// StringToKeyAES derives an RFC 3962 AES long-term key from a password and
// salt (the Kerberos salt already encodes realm and principal per MS-KILE).
// keySize must be 16 (AES-128) or 32 (AES-256).
func StringToKeyAES(password, salt []byte, iterations, keySize int) ([]byte, error) {
	if keySize != 16 && keySize != 32 {
		return nil, fmt.Errorf("%w: AES key size must be 16 or 32 bytes, got %d", ErrBadKeyLength, keySize)
	}
	return PBKDF2SHA1(password, salt, iterations, keySize), nil
}

// validateAESProtocolKey confirms the supplied key is a valid AES key using
// the standard-library AES cipher (16/24/32 octets).
func validateAESProtocolKey(key []byte) error {
	if _, err := aes.NewCipher(key); err != nil {
		return fmt.Errorf("%w: %v", ErrBadKeyLength, err)
	}
	return nil
}

// ChecksumHMACSHA196 computes the RFC 3962 HMAC-SHA1-96 tag: the first 12
// octets of HMAC-SHA1(key, data). Per RFC 3961 the HMAC is computed with the
// protocol key in protocol-key form. For PAC signatures that key is the
// long-term key the KDC shares with the service (PAC_SERVER_CHECKSUM, type 6)
// or the KDC/krbtgt key (PAC_PRIVSVR_CHECKSUM, type 7); the MS-PAC mandated
// KERB_NON_KERB_CKSUM_SALT (17) is the Kerberos key-usage context under which
// the KDC invokes the checksum, while the HMAC-SHA1-96-AES profile itself uses
// the AES protocol key directly (the same construction used by Windows,
// Impacket, Rubeus and Metasploit PAC signers). DK/PBKDF2 helpers below are
// provided for deriving those long-term AES keys from secret material.
func ChecksumHMACSHA196(key, data []byte) []byte {
	mac := hmac.New(sha1.New, key)
	mac.Write(data)
	full := mac.Sum(nil)
	tag := make([]byte, sigTagSize96)
	copy(tag, full[:sigTagSize96])
	return tag
}

// ChecksumHMACMD5 computes the RFC 4757 / MS-PAC RC4-HMAC-MD5 16-byte tag.
func ChecksumHMACMD5(key, data []byte) []byte {
	mac := hmac.New(md5.New, key)
	mac.Write(data)
	return mac.Sum(nil)
}

// ChecksumForType computes the PAC signature tag for the given
// PAC_SIGNATURE_DATA SignatureType and validates that the key length matches
// the cryptosystem.
func ChecksumForType(signatureType uint32, key, data []byte) ([]byte, error) {
	switch signatureType {
	case SigTypeHMACSHA196AES128:
		if len(key) != 16 {
			return nil, fmt.Errorf("%w: AES128 signature requires a 16-byte key, got %d",
				ErrBadKeyLength, len(key))
		}
		if err := validateAESProtocolKey(key); err != nil {
			return nil, err
		}
		return ChecksumHMACSHA196(key, data), nil
	case SigTypeHMACSHA196AES256:
		if len(key) != 32 {
			return nil, fmt.Errorf("%w: AES256 signature requires a 32-byte key, got %d",
				ErrBadKeyLength, len(key))
		}
		if err := validateAESProtocolKey(key); err != nil {
			return nil, err
		}
		return ChecksumHMACSHA196(key, data), nil
	case SigTypeHMACMD5RC4:
		if len(key) != 16 {
			return nil, fmt.Errorf("%w: RC4-HMAC-MD5 signature requires a 16-byte key, got %d",
				ErrBadKeyLength, len(key))
		}
		return ChecksumHMACMD5(key, data), nil
	default:
		return nil, fmt.Errorf("%w: signature type 0x%08x", ErrUnsupportedSig, signatureType)
	}
}

// ConstantTimeEqual compares two tags in constant time.
func ConstantTimeEqual(a, b []byte) bool {
	return hmac.Equal(a, b)
}
