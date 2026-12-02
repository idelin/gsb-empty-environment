package edhoc

import (
	"crypto"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdh"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"fmt"
	"hash"
	"io"
)

// SignatureAlgorithm identifies the authentication signature algorithm in an
// EDHOC cipher suite.
type SignatureAlgorithm uint8

const (
	SigEd25519 SignatureAlgorithm = iota
	SigES256
)

// AEADFactory allows a host to inject a standard-library AEAD implementation.
// When nil, CryptoSuite.NewAEAD uses the built-in AES-CCM implementation.
type AEADFactory func(key []byte) (cipher.AEAD, error)

// SignatureScheme allows a host to inject a signature implementation. The
// built-in EdDSA and ES256 schemes are selected when this field is nil.
type SignatureScheme interface {
	Sign(rng io.Reader, key crypto.PrivateKey, message []byte) ([]byte, error)
	Verify(key crypto.PublicKey, message, signature []byte) error
}

// CryptoSuite describes the algorithms used by an EDHOC cipher suite. It is
// exported so constrained hosts can inject an equivalent standard-library
// implementation without modifying the state machine.
type CryptoSuite struct {
	ID            int
	Name          string
	Curve         ecdh.Curve
	Hash          func() hash.Hash
	HashSize      int
	PublicKeySize int
	KeySize       int
	NonceSize     int
	TagSize       int
	MACLength     int
	SignatureAlg  SignatureAlgorithm
	AEADFactory   AEADFactory
	Signature     SignatureScheme
}

// NewAEAD constructs the suite AEAD.
func (s *CryptoSuite) NewAEAD(key []byte) (cipher.AEAD, error) {
	if s == nil {
		return nil, fmt.Errorf("%w: nil cipher suite", ErrUnsupportedSuite)
	}
	if len(key) != s.KeySize {
		return nil, fmt.Errorf("%w: wrong AEAD key length", ErrInvalidMessage)
	}
	if s.AEADFactory != nil {
		return s.AEADFactory(key)
	}
	return newCCM(key, s.NonceSize, s.TagSize)
}

func (s *CryptoSuite) validate() error {
	if s.ID < -24 || s.ID > 65535 {
		return fmt.Errorf("%w: cipher-suite identifier out of range", ErrUnsupportedSuite)
	}
	if s.Curve == nil || s.Hash == nil {
		return fmt.Errorf("%w: incomplete cipher suite", ErrUnsupportedSuite)
	}
	if s.Hash().Size() != s.HashSize {
		return fmt.Errorf("%w: hash size does not match constructor", ErrUnsupportedSuite)
	}
	if s.HashSize <= 0 || s.PublicKeySize <= 0 || s.KeySize <= 0 || s.NonceSize < 7 || s.NonceSize > 13 || s.TagSize <= 0 || s.TagSize > 16 || s.MACLength <= 0 {
		return fmt.Errorf("%w: invalid cipher-suite parameters", ErrUnsupportedSuite)
	}
	if s.Signature == nil && s.SignatureAlg != SigEd25519 && s.SignatureAlg != SigES256 {
		return fmt.Errorf("%w: unknown signature algorithm", ErrUnsupportedSuite)
	}
	return nil
}

// BuiltinSuite returns a copy of one of the four RFC 9528 cipher suites.
func BuiltinSuite(id int) (*CryptoSuite, error) {
	switch id {
	case 0:
		return &CryptoSuite{
			ID: 0, Name: "AES-CCM-16-64-128 / SHA-256 / X25519 / EdDSA",
			Curve: ecdh.X25519(), Hash: sha256.New, HashSize: 32,
			PublicKeySize: 32,
			KeySize:       16, NonceSize: 13, TagSize: 8, MACLength: 8, SignatureAlg: SigEd25519,
		}, nil
	case 1:
		return &CryptoSuite{
			ID: 1, Name: "AES-CCM-16-128-128 / SHA-256 / X25519 / EdDSA",
			Curve: ecdh.X25519(), Hash: sha256.New, HashSize: 32,
			PublicKeySize: 32,
			KeySize:       16, NonceSize: 13, TagSize: 16, MACLength: 16, SignatureAlg: SigEd25519,
		}, nil
	case 2:
		return &CryptoSuite{
			ID: 2, Name: "AES-CCM-16-64-128 / SHA-256 / P-256 / ES256",
			Curve: ecdh.P256(), Hash: sha256.New, HashSize: 32,
			PublicKeySize: 65,
			KeySize:       16, NonceSize: 13, TagSize: 8, MACLength: 8, SignatureAlg: SigES256,
		}, nil
	case 3:
		return &CryptoSuite{
			ID: 3, Name: "AES-CCM-16-128-128 / SHA-256 / P-256 / ES256",
			Curve: ecdh.P256(), Hash: sha256.New, HashSize: 32,
			PublicKeySize: 65,
			KeySize:       16, NonceSize: 13, TagSize: 16, MACLength: 16, SignatureAlg: SigES256,
		}, nil
	default:
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedSuite, id)
	}
}

// BuiltinSuites returns copies of all RFC 9528 base suites.
func BuiltinSuites() []*CryptoSuite {
	var out []*CryptoSuite
	for id := 0; id <= 3; id++ {
		s, err := BuiltinSuite(id)
		if err == nil {
			out = append(out, s)
		}
	}
	return out
}

// SuitePolicy defines what the local endpoint is willing to negotiate. Empty
// Methods defaults to all four EDHOC methods. Empty AllowedSuites defaults to
// the four RFC 9528 suites. SuiteDefs can inject a caller-provided suite with
// the same ID.
type SuitePolicy struct {
	AllowedSuites    []int
	PreferredSuites  []int
	Methods          []int
	KnownCriticalEAD []int
	SuiteDefs        map[int]*CryptoSuite
	MaxMessageBytes  int
}

// DefaultSuitePolicy supports the four RFC 9528 suites and all four methods.
func DefaultSuitePolicy() *SuitePolicy {
	return &SuitePolicy{
		AllowedSuites:   []int{0, 1, 2, 3},
		PreferredSuites: []int{0, 1, 2, 3},
		Methods:         []int{0, 1, 2, 3},
		MaxMessageBytes: 16384,
	}
}

func (p *SuitePolicy) normalized() (*SuitePolicy, error) {
	if p == nil {
		p = DefaultSuitePolicy()
	}
	out := *p
	if len(out.AllowedSuites) == 0 {
		out.AllowedSuites = []int{0, 1, 2, 3}
	}
	if len(out.Methods) == 0 {
		out.Methods = []int{0, 1, 2, 3}
	}
	if out.MaxMessageBytes <= 0 {
		out.MaxMessageBytes = 16384
	}
	seenSuite := make(map[int]struct{}, len(out.AllowedSuites))
	for _, id := range out.AllowedSuites {
		if _, ok := seenSuite[id]; ok {
			return nil, fmt.Errorf("%w: duplicate allowed suite %d", ErrUnsupportedSuite, id)
		}
		seenSuite[id] = struct{}{}
		if _, err := out.suite(id); err != nil {
			return nil, err
		}
	}
	seenPreferred := make(map[int]struct{}, len(out.PreferredSuites))
	for _, id := range out.PreferredSuites {
		if _, ok := seenSuite[id]; !ok {
			return nil, fmt.Errorf("%w: preferred suite %d is not allowed", ErrUnsupportedSuite, id)
		}
		if _, ok := seenPreferred[id]; ok {
			return nil, fmt.Errorf("%w: duplicate preferred suite %d", ErrUnsupportedSuite, id)
		}
		seenPreferred[id] = struct{}{}
	}
	seenMethod := make(map[int]struct{}, len(out.Methods))
	for _, method := range out.Methods {
		if method < 0 || method > 3 {
			return nil, fmt.Errorf("%w: method %d", ErrUnsupportedMethod, method)
		}
		if _, ok := seenMethod[method]; ok {
			return nil, fmt.Errorf("%w: duplicate method %d", ErrUnsupportedMethod, method)
		}
		seenMethod[method] = struct{}{}
	}
	seenEAD := make(map[int]struct{}, len(out.KnownCriticalEAD))
	for _, label := range out.KnownCriticalEAD {
		if label >= 0 {
			return nil, fmt.Errorf("%w: known critical EAD label must be negative", ErrCriticalEAD)
		}
		if _, ok := seenEAD[label]; ok {
			return nil, fmt.Errorf("%w: duplicate known critical EAD label %d", ErrCriticalEAD, label)
		}
		seenEAD[label] = struct{}{}
	}
	return &out, nil
}

func (p *SuitePolicy) suite(id int) (*CryptoSuite, error) {
	if p != nil && p.SuiteDefs != nil {
		if s, ok := p.SuiteDefs[id]; ok && s != nil {
			if s.ID != id {
				return nil, fmt.Errorf("%w: injected suite ID mismatch", ErrUnsupportedSuite)
			}
			if err := s.validate(); err != nil {
				return nil, err
			}
			return s, nil
		}
	}
	s, err := BuiltinSuite(id)
	if err != nil {
		return nil, err
	}
	if err := s.validate(); err != nil {
		return nil, err
	}
	return s, nil
}

// SupportsSuite reports whether the policy allows a suite ID.
func (p *SuitePolicy) SupportsSuite(id int) bool {
	if p == nil {
		p = DefaultSuitePolicy()
	}
	for _, allowed := range p.AllowedSuites {
		if allowed == id {
			return true
		}
	}
	return false
}

// SupportsMethod reports whether the policy allows an authentication method.
func (p *SuitePolicy) SupportsMethod(method int) bool {
	if p == nil {
		p = DefaultSuitePolicy()
	}
	if len(p.Methods) == 0 {
		return method >= 0 && method <= 3
	}
	for _, allowed := range p.Methods {
		if allowed == method {
			return true
		}
	}
	return false
}

func (p *SuitePolicy) supportsCriticalEAD(label int64) bool {
	if p == nil {
		return false
	}
	for _, known := range p.KnownCriticalEAD {
		if int64(known) == label {
			return true
		}
	}
	return false
}

func (p *SuitePolicy) maxMessageBytes() int {
	if p == nil || p.MaxMessageBytes <= 0 {
		return 16384
	}
	return p.MaxMessageBytes
}

func (p *SuitePolicy) checkMessageSize(data []byte) error {
	if len(data) > p.maxMessageBytes() {
		return fmt.Errorf("%w: %d bytes", ErrMessageTooLarge, len(data))
	}
	return nil
}

// NegotiateResponse returns the responder's supported SUITES_R when the
// Initiator's selected suite (the final array element) is not supported.
func (p *SuitePolicy) NegotiateResponse(offered []int) (supported []int) {
	for _, id := range offered {
		if p.SupportsSuite(id) {
			supported = append(supported, id)
		}
	}
	return supported
}

// ccmAEAD is a compact constant-time authenticated encryption implementation
// for the CCM parameters used by RFC 9528. It intentionally lives in this
// package to keep the public package dependency-free.
type ccmAEAD struct {
	block     cipher.Block
	nonceSize int
	tagSize   int
}

func newCCM(key []byte, nonceSize, tagSize int) (cipher.AEAD, error) {
	if nonceSize < 7 || nonceSize > 13 {
		return nil, errors.New("edhoc: CCM nonce size must be 7..13")
	}
	if tagSize != 8 && tagSize != 12 && tagSize != 16 {
		return nil, errors.New("edhoc: CCM tag size must be 8, 12, or 16")
	}
	block, err := aes.NewCipher(key)
	if err != nil {
		return nil, err
	}
	return &ccmAEAD{block: block, nonceSize: nonceSize, tagSize: tagSize}, nil
}

func (c *ccmAEAD) NonceSize() int { return c.nonceSize }
func (c *ccmAEAD) Overhead() int  { return c.tagSize }

func (c *ccmAEAD) Seal(dst, nonce, plaintext, additionalData []byte) []byte {
	if len(nonce) != c.nonceSize {
		panic("edhoc: CCM: incorrect nonce length")
	}
	l := 15 - len(nonce)
	if len(plaintext) >= 1<<(8*l) {
		panic("edhoc: CCM: plaintext too large")
	}
	tag := c.cbcMAC(nonce, plaintext, additionalData)
	encryptedTag := make([]byte, c.tagSize)
	c.ctrCrypt(encryptedTag, nonce, tag[:c.tagSize], 0)
	ciphertext := make([]byte, len(plaintext))
	c.ctrCrypt(ciphertext, nonce, plaintext, 1)

	out := make([]byte, len(dst), len(dst)+len(ciphertext)+c.tagSize)
	copy(out, dst)
	out = append(out, ciphertext...)
	out = append(out, encryptedTag...)
	return out
}

func (c *ccmAEAD) Open(dst, nonce, ciphertext, additionalData []byte) ([]byte, error) {
	if len(nonce) != c.nonceSize {
		panic("edhoc: CCM: incorrect nonce length")
	}
	if len(ciphertext) < c.tagSize {
		return nil, errors.New("edhoc: CCM: ciphertext shorter than tag")
	}
	body := ciphertext[:len(ciphertext)-c.tagSize]
	wireTag := ciphertext[len(ciphertext)-c.tagSize:]
	l := 15 - len(nonce)
	if len(body) >= 1<<(8*l) {
		return nil, errors.New("edhoc: CCM: ciphertext too large")
	}
	plaintext := make([]byte, len(body))
	c.ctrCrypt(plaintext, nonce, body, 1)
	tag := c.cbcMAC(nonce, plaintext, additionalData)
	expected := make([]byte, c.tagSize)
	c.ctrCrypt(expected, nonce, tag[:c.tagSize], 0)
	if subtle.ConstantTimeCompare(expected, wireTag) != 1 {
		return nil, errors.New("edhoc: CCM authentication failed")
	}
	out := make([]byte, len(dst), len(dst)+len(plaintext))
	copy(out, dst)
	out = append(out, plaintext...)
	return out, nil
}

func (c *ccmAEAD) cbcMAC(nonce, plaintext, aad []byte) []byte {
	l := 15 - len(nonce)
	b0 := make([]byte, 16)
	flags := byte(l - 1)
	if len(aad) > 0 {
		flags |= 0x40
	}
	flags |= byte(((c.tagSize - 2) / 2) << 3)
	b0[0] = flags
	copy(b0[1:], nonce)
	lengthBytes := make([]byte, 8)
	binary.BigEndian.PutUint64(lengthBytes, uint64(len(plaintext)))
	copy(b0[16-l:], lengthBytes[8-l:])

	state := make([]byte, 16)
	c.macBlock(state, b0)
	if len(aad) > 0 {
		prefix := make([]byte, 16)
		switch {
		case len(aad) < 1<<16-1<<8:
			binary.BigEndian.PutUint16(prefix, uint16(len(aad)))
			prefix = prefix[:2]
		case len(aad) < 1<<32:
			prefix[0], prefix[1] = 0xff, 0xfe
			binary.BigEndian.PutUint32(prefix[2:], uint32(len(aad)))
			prefix = prefix[:6]
		default:
			prefix[0], prefix[1] = 0xff, 0xff
			binary.BigEndian.PutUint64(prefix[2:], uint64(len(aad)))
			prefix = prefix[:10]
		}
		remaining := aad
		first := true
		for len(remaining) > 0 || first {
			block := make([]byte, 16)
			if first {
				n := copy(block, prefix)
				if len(remaining) > 16-n {
					copy(block[n:], remaining[:16-n])
					remaining = remaining[16-n:]
				} else {
					copy(block[n:], remaining)
					remaining = nil
				}
				first = false
			} else {
				nn := copy(block, remaining)
				if nn < 16 {
					remaining = nil
				} else {
					remaining = remaining[nn:]
				}
			}
			c.macBlock(state, block)
		}
		if len(aad)%16 != 0 {
			// The loop above already zero-pads the final block.
		}
	}

	remaining := plaintext
	for len(remaining) > 0 {
		block := make([]byte, 16)
		n := copy(block, remaining)
		if n == 16 {
			remaining = remaining[16:]
		} else {
			remaining = nil
		}
		c.macBlock(state, block)
	}
	return append([]byte(nil), state...)
}

func (c *ccmAEAD) macBlock(state, block []byte) {
	for i := 0; i < 16; i++ {
		state[i] ^= block[i]
	}
	c.block.Encrypt(state, state)
}

func (c *ccmAEAD) ctrCrypt(dst, nonce, src []byte, counter uint64) {
	l := 15 - len(nonce)
	for len(src) > 0 {
		ctr := make([]byte, 16)
		ctr[0] = byte(l - 1)
		copy(ctr[1:], nonce)
		counterBytes := make([]byte, 8)
		binary.BigEndian.PutUint64(counterBytes, counter)
		copy(ctr[16-l:], counterBytes[8-l:])
		stream := make([]byte, 16)
		c.block.Encrypt(stream, ctr)
		n := len(src)
		if n > 16 {
			n = 16
		}
		for i := 0; i < n; i++ {
			dst[i] = src[i] ^ stream[i]
		}
		dst = dst[n:]
		src = src[n:]
		counter++
	}
}

func hkdfExtract(h func() hash.Hash, salt, ikm []byte) []byte {
	if salt == nil {
		salt = make([]byte, h().Size())
	}
	mac := hmac.New(h, salt)
	mac.Write(ikm)
	return mac.Sum(nil)
}

func hkdfExpand(h func() hash.Hash, prk, info []byte, length int) ([]byte, error) {
	if length < 0 {
		return nil, errors.New("edhoc: negative HKDF length")
	}
	hashLen := h().Size()
	if length > 255*hashLen {
		return nil, errors.New("edhoc: HKDF output too long")
	}
	var out []byte
	var prev []byte
	for counter := byte(1); len(out) < length; counter++ {
		mac := hmac.New(h, prk)
		mac.Write(prev)
		mac.Write(info)
		mac.Write([]byte{counter})
		prev = mac.Sum(nil)
		out = append(out, prev...)
	}
	return out[:length], nil
}
