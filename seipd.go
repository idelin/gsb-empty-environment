package openpgp

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/des"
	"crypto/sha1"
	"crypto/subtle"
	"encoding/binary"
	"fmt"
	"time"
)

// SymmetricAlgorithm is an OpenPGP symmetric cipher identifier.
type SymmetricAlgorithm uint8

const (
	SymmetricTripleDES SymmetricAlgorithm = 2
	SymmetricAES128    SymmetricAlgorithm = 7
	SymmetricAES192    SymmetricAlgorithm = 8
	SymmetricAES256    SymmetricAlgorithm = 9
)

// CipherForAlgorithm returns the standard-library block cipher for the
// algorithms supported by this package.
func CipherForAlgorithm(alg SymmetricAlgorithm, key []byte) (cipher.Block, error) {
	switch alg {
	case SymmetricTripleDES:
		if len(key) != 24 {
			return nil, fmt.Errorf("%w: 3DES key length %d", ErrInvalidCipher, len(key))
		}
		return des.NewTripleDESCipher(key)
	case SymmetricAES128:
		if len(key) != 16 {
			return nil, fmt.Errorf("%w: AES-128 key length %d", ErrInvalidCipher, len(key))
		}
		return aes.NewCipher(key)
	case SymmetricAES192:
		if len(key) != 24 {
			return nil, fmt.Errorf("%w: AES-192 key length %d", ErrInvalidCipher, len(key))
		}
		return aes.NewCipher(key)
	case SymmetricAES256:
		if len(key) != 32 {
			return nil, fmt.Errorf("%w: AES-256 key length %d", ErrInvalidCipher, len(key))
		}
		return aes.NewCipher(key)
	default:
		return nil, fmt.Errorf("%w: algorithm %d", ErrInvalidCipher, alg)
	}
}

// DecryptSEIPD decrypts a Tag 18 SEIPD v1 packet and returns plaintext only
// after the complete MDC has been verified. There is intentionally no API that
// streams or returns pre-MDC plaintext.
func DecryptSEIPD(p Packet, block cipher.Block) ([]byte, error) {
	if p.Tag == TagSymmetricEncryptedData {
		return nil, ErrInsecureTag9
	}
	if p.Tag != TagSEIPD {
		return nil, ErrNotSEIPD
	}
	if len(p.Body) < 1 {
		return nil, fmt.Errorf("%w: empty body", ErrInvalidPacket)
	}
	if p.Body[0] != 1 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedSEIPDVersion, p.Body[0])
	}
	if block == nil {
		return nil, ErrInvalidCipher
	}
	blockSize := block.BlockSize()
	if blockSize <= 0 {
		return nil, ErrInvalidCipher
	}
	ciphertext := p.Body[1:]
	prefixLen := blockSize + 2
	if len(ciphertext) < prefixLen+22 {
		return nil, ErrMissingMDC
	}

	plaintext := make([]byte, len(ciphertext))
	cipher.NewCFBDecrypter(block, make([]byte, blockSize)).XORKeyStream(plaintext, ciphertext)

	if subtle.ConstantTimeCompare(plaintext[:2], plaintext[blockSize:blockSize+2]) != 1 {
		return nil, ErrSEIPDCheckBytes
	}

	mdcStart := len(plaintext) - 22
	if plaintext[mdcStart] != 0xd3 || plaintext[mdcStart+1] != 0x14 {
		return nil, ErrMissingMDC
	}
	h := sha1.New()
	h.Write(plaintext[:mdcStart])
	h.Write([]byte{0xd3, 0x14})
	computed := h.Sum(nil)
	if subtle.ConstantTimeCompare(computed, plaintext[mdcStart+2:]) != 1 {
		return nil, ErrMDCMismatch
	}
	out := make([]byte, mdcStart-prefixLen)
	copy(out, plaintext[prefixLen:mdcStart])
	return out, nil
}

// DecryptSEIPDWithKey is DecryptSEIPD with key setup from an OpenPGP symmetric
// algorithm identifier.
func DecryptSEIPDWithKey(p Packet, alg SymmetricAlgorithm, key []byte) ([]byte, error) {
	block, err := CipherForAlgorithm(alg, key)
	if err != nil {
		return nil, err
	}
	return DecryptSEIPD(p, block)
}

// ParseMDC validates a standalone MDC packet and returns its 20-octet digest.
func ParseMDC(p Packet) ([]byte, error) {
	if p.Tag != TagMDC {
		return nil, fmt.Errorf("%w: got tag %d", ErrInvalidPacket, p.Tag)
	}
	if len(p.Body) != 20 {
		return nil, fmt.Errorf("%w: MDC length %d", ErrInvalidPacket, len(p.Body))
	}
	return append([]byte(nil), p.Body...), nil
}

// LiteralData is a parsed Literal Data packet.
type LiteralData struct {
	Format   byte
	Filename string
	ModTime  time.Time
	Data     []byte
}

// ParseLiteralData parses a Tag 11 packet.
func ParseLiteralData(p Packet) (*LiteralData, error) {
	if p.Tag != TagLiteralData {
		return nil, fmt.Errorf("%w: got tag %d", ErrInvalidPacket, p.Tag)
	}
	if len(p.Body) < 6 {
		return nil, fmt.Errorf("%w: literal data too short", ErrTruncated)
	}
	format := p.Body[0]
	switch format {
	case 'b', 't', 'u', 'l', '1', 'm':
	default:
		return nil, fmt.Errorf("%w: literal format %q", ErrInvalidPacket, format)
	}
	nameLen := int(p.Body[1])
	if 2+nameLen+4 > len(p.Body) {
		return nil, fmt.Errorf("%w: literal filename truncated", ErrTruncated)
	}
	name := string(p.Body[2 : 2+nameLen])
	off := 2 + nameLen
	modTime := time.Unix(int64(binary.BigEndian.Uint32(p.Body[off:off+4])), 0).UTC()
	off += 4
	return &LiteralData{
		Format:   format,
		Filename: name,
		ModTime:  modTime,
		Data:     append([]byte(nil), p.Body[off:]...),
	}, nil
}

// DecryptAndParseSEIPD performs full MDC verification and then parses the
// authenticated inner packet stream.
func DecryptAndParseSEIPD(p Packet, block cipher.Block, opts ...Option) ([]Packet, error) {
	plaintext, err := DecryptSEIPD(p, block)
	if err != nil {
		return nil, err
	}
	return ParsePackets(plaintext, opts...)
}
