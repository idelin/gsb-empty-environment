package tls13

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/sha256"
	"crypto/sha512"
	"fmt"
	"hash"
)

// CipherSuite is a TLS 1.3 cipher suite codepoint.
type CipherSuite uint16

const (
	TLS_AES_128_GCM_SHA256 CipherSuite = 0x1301
	TLS_AES_256_GCM_SHA384 CipherSuite = 0x1302
)

var supportedCipherSuites = [...]CipherSuite{
	TLS_AES_128_GCM_SHA256,
	TLS_AES_256_GCM_SHA384,
}

// SupportedCipherSuites returns the cipher suites implemented by this package.
func SupportedCipherSuites() []CipherSuite {
	return []CipherSuite{TLS_AES_128_GCM_SHA256, TLS_AES_256_GCM_SHA384}
}

// Valid reports whether s is a supported TLS 1.3 cipher suite.
func (s CipherSuite) Valid() bool {
	return s == TLS_AES_128_GCM_SHA256 || s == TLS_AES_256_GCM_SHA384
}

// Hash returns the transcript hash constructor for s.
func (s CipherSuite) Hash() func() hash.Hash {
	switch s {
	case TLS_AES_128_GCM_SHA256:
		return sha256.New
	case TLS_AES_256_GCM_SHA384:
		return sha512.New384
	default:
		return nil
	}
}

// NewHash returns a new transcript hash for s.
func (s CipherSuite) NewHash() hash.Hash {
	if h := s.Hash(); h != nil {
		return h()
	}
	return nil
}

func (s CipherSuite) HashSize() int {
	switch s {
	case TLS_AES_128_GCM_SHA256:
		return sha256.Size
	case TLS_AES_256_GCM_SHA384:
		return sha512.Size384
	default:
		return 0
	}
}

func (s CipherSuite) KeySize() int {
	switch s {
	case TLS_AES_128_GCM_SHA256:
		return 16
	case TLS_AES_256_GCM_SHA384:
		return 32
	default:
		return 0
	}
}

func (s CipherSuite) IVSize() int {
	if s.Valid() {
		return 12
	}
	return 0
}

func (s CipherSuite) TagSize() int {
	if s.Valid() {
		return 16
	}
	return 0
}

func (s CipherSuite) String() string {
	switch s {
	case TLS_AES_128_GCM_SHA256:
		return "TLS_AES_128_GCM_SHA256"
	case TLS_AES_256_GCM_SHA384:
		return "TLS_AES_256_GCM_SHA384"
	default:
		return fmt.Sprintf("CipherSuite(0x%04x)", uint16(s))
	}
}

// NewAEAD constructs the record-protection AEAD for s with key.
func (s CipherSuite) NewAEAD(key []byte) (cipher.AEAD, error) {
	if !s.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	if len(key) != s.KeySize() {
		return nil, fmt.Errorf("%w: AEAD key is %d bytes, want %d", ErrInvalidLength, len(key), s.KeySize())
	}
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	return cipher.NewGCM(block)
}

// ParseCipherSuite validates a TLS cipher suite codepoint.
func ParseCipherSuite(v uint16) (CipherSuite, error) {
	s := CipherSuite(v)
	if !s.Valid() {
		return 0, fmt.Errorf("%w: 0x%04x", ErrInvalidCipherSuite, v)
	}
	return s, nil
}
