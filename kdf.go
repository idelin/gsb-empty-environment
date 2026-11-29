package kerberos

import (
	"crypto/aes"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/binary"
	"fmt"
)

// KeyUsagePACChecksum is KERB_NON_KERB_CKSUM_SALT, the key usage used for
// MS-PAC server and KDC signatures.
const KeyUsagePACChecksum uint32 = 17

// DeriveKerberosChecksumKey derives the checksum key Kc for an AES Kerberos
// enctype.  It supports aes128-cts-hmac-sha1-96 (etype 17),
// aes256-cts-hmac-sha1-96 (etype 18), and the RFC 8009
// aes128-cts-hmac-sha256-128 checksum key (etype 19).
func DeriveKerberosChecksumKey(etype int32, baseKey []byte, usage uint32) ([]byte, error) {
	switch etype {
	case ETypeAES128CTSHMACSHA1:
		if len(baseKey) != 16 {
			return nil, fmt.Errorf("%w: aes128 key must be 16 bytes", ErrInvalidEType)
		}
		return deriveAESChecksumKey(baseKey, usage)
	case ETypeAES256CTSHMACSHA1:
		if len(baseKey) != 32 {
			return nil, fmt.Errorf("%w: aes256 key must be 32 bytes", ErrInvalidEType)
		}
		return deriveAESChecksumKey(baseKey, usage)
	case ETypeAES128CTSHMACSHA256:
		if len(baseKey) != 16 {
			return nil, fmt.Errorf("%w: aes128-sha256 key must be 16 bytes", ErrInvalidEType)
		}
		return deriveHMACSHA256ChecksumKey(baseKey, usage)
	default:
		return nil, fmt.Errorf("%w: no PAC checksum KDF for etype %d", ErrInvalidEType, etype)
	}
}

func deriveAESChecksumKey(baseKey []byte, usage uint32) ([]byte, error) {
	var constant [5]byte
	binary.BigEndian.PutUint32(constant[:4], usage)
	constant[4] = 0x99
	folded, err := nfold(constant[:], 128)
	if err != nil {
		return nil, err
	}
	block, err := aes.NewCipher(baseKey)
	if err != nil {
		return nil, fmt.Errorf("%w: AES key: %v", ErrInvalidEType, err)
	}
	out := make([]byte, 0, len(baseKey))
	previous := make([]byte, aes.BlockSize)
	block.Encrypt(previous, folded)
	out = append(out, previous...)
	for len(out) < len(baseKey) {
		next := make([]byte, aes.BlockSize)
		block.Encrypt(next, previous)
		out = append(out, next...)
		previous = next
	}
	return out[:len(baseKey)], nil
}

func deriveHMACSHA256ChecksumKey(baseKey []byte, usage uint32) ([]byte, error) {
	var constant [5]byte
	binary.BigEndian.PutUint32(constant[:4], usage)
	constant[4] = 0x99
	var message [14]byte
	binary.BigEndian.PutUint32(message[0:4], 1)
	copy(message[4:9], constant[:])
	message[9] = 0
	binary.BigEndian.PutUint32(message[10:14], uint32(len(baseKey))*8)
	mac := hmac.New(sha256.New, baseKey)
	_, _ = mac.Write(message[:])
	return mac.Sum(nil)[:len(baseKey)], nil
}

// nfold implements the RFC 3961 n-fold operation.  outputBits must be a
// positive multiple of 8.
func nfold(input []byte, outputBits int) ([]byte, error) {
	if len(input) == 0 || outputBits <= 0 || outputBits%8 != 0 {
		return nil, fmt.Errorf("%w: invalid n-fold parameters", ErrDER)
	}
	inputBits := len(input) * 8
	g := gcd(inputBits, outputBits)
	totalBits := inputBits / g * outputBits
	if totalBits > 1<<20 {
		return nil, fmt.Errorf("%w: n-fold input is too large", ErrDER)
	}

	bits := make([]byte, inputBits)
	for i, b := range input {
		for bit := 0; bit < 8; bit++ {
			bits[i*8+bit] = (b >> uint(7-bit)) & 1
		}
	}

	expanded := make([]byte, 0, totalBits)
	for i := 0; i < totalBits/inputBits; i++ {
		rotated := rotateRightBits(bits, (13*i)%inputBits)
		expanded = append(expanded, rotated...)
	}

	acc := make([]byte, outputBits)
	for offset := 0; offset < totalBits; offset += outputBits {
		onesComplementAdd(acc, expanded[offset:offset+outputBits])
	}
	return bitsToBytes(acc), nil
}

func rotateRightBits(bits []byte, n int) []byte {
	if len(bits) == 0 {
		return nil
	}
	n %= len(bits)
	out := make([]byte, len(bits))
	copy(out, bits[len(bits)-n:])
	copy(out[n:], bits[:len(bits)-n])
	return out
}

func onesComplementAdd(acc, addend []byte) {
	n := len(acc)
	carry := byte(0)
	for i := n - 1; i >= 0; i-- {
		sum := acc[i] + addend[i] + carry
		acc[i] = sum & 1
		carry = sum >> 1
	}
	for carry != 0 {
		carry = 0
		for i := n - 1; i >= 0; i-- {
			sum := acc[i] + 1
			acc[i] = sum & 1
			carry = sum >> 1
			if carry == 0 {
				break
			}
		}
	}
}

func bitsToBytes(bits []byte) []byte {
	out := make([]byte, len(bits)/8)
	for i := range out {
		for bit := 0; bit < 8; bit++ {
			out[i] = (out[i] << 1) | bits[i*8+bit]
		}
	}
	return out
}

func gcd(a, b int) int {
	for b != 0 {
		a, b = b, a%b
	}
	return a
}
