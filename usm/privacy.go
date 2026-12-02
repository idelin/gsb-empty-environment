package usm

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/des"
	"crypto/rand"
)

// PrivacyProtocol is the USM privacy transform used by authPriv messages.
type PrivacyProtocol interface {
	Encrypt(key, plaintext []byte, timing Timing) (ciphertext, privacyParameters []byte, err error)
	Decrypt(key, ciphertext, privacyParameters []byte, timing Timing) ([]byte, error)
}

// AES128Privacy implements RFC 3826 AES-128-CFB. The IV is
// EngineBoots(4) || EngineTime(4) || salt(8). Set Salt to a fixed 8-byte
// value for deterministic tests; otherwise a random salt is generated.
type AES128Privacy struct {
	Salt []byte
}

func (p *AES128Privacy) salt() ([]byte, error) {
	if len(p.Salt) == 8 {
		return append([]byte(nil), p.Salt...), nil
	}
	salt := make([]byte, 8)
	if _, err := rand.Read(salt); err != nil {
		return nil, err
	}
	return salt, nil
}

func aesIV(timing Timing, salt []byte) []byte {
	iv := make([]byte, aes.BlockSize)
	iv[0] = byte(timing.Boots >> 24)
	iv[1] = byte(timing.Boots >> 16)
	iv[2] = byte(timing.Boots >> 8)
	iv[3] = byte(timing.Boots)
	iv[4] = byte(timing.Time >> 24)
	iv[5] = byte(timing.Time >> 16)
	iv[6] = byte(timing.Time >> 8)
	iv[7] = byte(timing.Time)
	copy(iv[8:16], salt)
	return iv
}

func (p *AES128Privacy) Encrypt(key, plaintext []byte, timing Timing) ([]byte, []byte, error) {
	if len(key) < 16 {
		return nil, nil, ErrPrivacyParameter
	}
	salt, err := p.salt()
	if err != nil {
		return nil, nil, err
	}
	block, err := aes.NewCipher(key[:16])
	if err != nil {
		return nil, nil, err
	}
	ciphertext := make([]byte, len(plaintext))
	cipher.NewCFBEncrypter(block, aesIV(timing, salt)).XORKeyStream(ciphertext, plaintext)
	return ciphertext, salt, nil
}

func (p *AES128Privacy) Decrypt(key, ciphertext, privacyParameters []byte, timing Timing) ([]byte, error) {
	if len(key) < 16 || len(privacyParameters) != 8 {
		return nil, ErrPrivacyParameter
	}
	block, err := aes.NewCipher(key[:16])
	if err != nil {
		return nil, err
	}
	plaintext := make([]byte, len(ciphertext))
	cipher.NewCFBDecrypter(block, aesIV(timing, privacyParameters)).XORKeyStream(plaintext, ciphertext)
	return plaintext, nil
}

// DESPrivacy implements RFC 3414 CBC-DES. The first eight key octets are the
// DES key and the next eight are the pre-IV; the transmitted eight-byte salt is
// XORed with the pre-IV to form the CBC IV. Zero padding is added and ignored
// by BER parsing of the decrypted ScopedPDU.
type DESPrivacy struct {
	Salt []byte
}

func (p *DESPrivacy) salt() ([]byte, error) {
	if len(p.Salt) == 8 {
		return append([]byte(nil), p.Salt...), nil
	}
	salt := make([]byte, 8)
	if _, err := rand.Read(salt); err != nil {
		return nil, err
	}
	return salt, nil
}

func desIV(key, salt []byte) ([]byte, error) {
	if len(key) < 16 || len(salt) != 8 {
		return nil, ErrPrivacyParameter
	}
	iv := make([]byte, des.BlockSize)
	for i := range iv {
		iv[i] = key[8+i] ^ salt[i]
	}
	return iv, nil
}

func zeroPadBlock(plaintext []byte, blockSize int) []byte {
	padding := (blockSize - len(plaintext)%blockSize) % blockSize
	padded := make([]byte, len(plaintext)+padding)
	copy(padded, plaintext)
	return padded
}

func (p *DESPrivacy) Encrypt(key, plaintext []byte, timing Timing) ([]byte, []byte, error) {
	_ = timing
	salt, err := p.salt()
	if err != nil {
		return nil, nil, err
	}
	iv, err := desIV(key, salt)
	if err != nil {
		return nil, nil, err
	}
	block, err := des.NewCipher(key[:8])
	if err != nil {
		return nil, nil, err
	}
	padded := zeroPadBlock(plaintext, des.BlockSize)
	ciphertext := make([]byte, len(padded))
	cipher.NewCBCEncrypter(block, iv).CryptBlocks(ciphertext, padded)
	return ciphertext, salt, nil
}

func (p *DESPrivacy) Decrypt(key, ciphertext, privacyParameters []byte, timing Timing) ([]byte, error) {
	_ = timing
	iv, err := desIV(key, privacyParameters)
	if err != nil {
		return nil, err
	}
	if len(ciphertext)%des.BlockSize != 0 {
		return nil, ErrPrivacyParameter
	}
	block, err := des.NewCipher(key[:8])
	if err != nil {
		return nil, err
	}
	plaintext := make([]byte, len(ciphertext))
	cipher.NewCBCDecrypter(block, iv).CryptBlocks(plaintext, ciphertext)
	return plaintext, nil
}
