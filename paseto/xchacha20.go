package paseto

import (
	"encoding/binary"
	"errors"
)

// XChaCha20 is implemented from scratch on top of the RFC 8439 ChaCha20
// construction and the HChaCha20 step from draft-irtf-cfrg-xchacha. No
// third-party code is used.

func quarterRound(x *[16]uint32, a, b, c, d int) {
	x[a] += x[b]
	x[d] = rotl32(x[d]^x[a], 16)
	x[c] += x[d]
	x[b] = rotl32(x[b]^x[c], 12)
	x[a] += x[b]
	x[d] = rotl32(x[d]^x[a], 8)
	x[c] += x[d]
	x[b] = rotl32(x[b]^x[c], 7)
}

func rotl32(x uint32, n uint) uint32 { return (x << n) | (x >> (32 - n)) }

// chacha20Block computes one 64-byte keystream block for the given 32-byte
// key, 12-byte nonce and 32-bit block counter (RFC 8439, counter as word 12).
func chacha20Block(key [32]byte, nonce [12]byte, counter uint32) [64]byte {
	var s [16]uint32
	s[0], s[1], s[2], s[3] = 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574
	for i := 0; i < 8; i++ {
		s[4+i] = binary.LittleEndian.Uint32(key[4*i:])
	}
	s[12] = counter
	s[13] = binary.LittleEndian.Uint32(nonce[0:4])
	s[14] = binary.LittleEndian.Uint32(nonce[4:8])
	s[15] = binary.LittleEndian.Uint32(nonce[8:12])

	x := s
	for i := 0; i < 10; i++ {
		quarterRound(&x, 0, 4, 8, 12)
		quarterRound(&x, 1, 5, 9, 13)
		quarterRound(&x, 2, 6, 10, 14)
		quarterRound(&x, 3, 7, 11, 15)
		quarterRound(&x, 0, 5, 10, 15)
		quarterRound(&x, 1, 6, 11, 12)
		quarterRound(&x, 2, 7, 8, 13)
		quarterRound(&x, 3, 4, 9, 14)
	}

	var block [64]byte
	for i := 0; i < 16; i++ {
		binary.LittleEndian.PutUint32(block[4*i:], x[i]+s[i])
	}
	return block
}

// chacha20XOR encrypts/decrypts dst (which must have the same length as src)
// using IETF ChaCha20 with the given key/nonce, starting at block counter 1.
func chacha20XOR(dst, src []byte, key [32]byte, nonce [12]byte) {
	counter := uint32(1)
	for len(src) > 0 {
		block := chacha20Block(key, nonce, counter)
		n := len(src)
		if n > 64 {
			n = 64
		}
		for i := 0; i < n; i++ {
			dst[i] = src[i] ^ block[i]
		}
		dst, src = dst[n:], src[n:]
		counter++
	}
}

// hChaCha20 derives a 32-byte subkey (draft-irtf-cfrg-xchacha, section 2.2).
func hChaCha20(key [32]byte, nonce [16]byte) [32]byte {
	var x [16]uint32
	x[0], x[1], x[2], x[3] = 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574
	for i := 0; i < 8; i++ {
		x[4+i] = binary.LittleEndian.Uint32(key[4*i:])
	}
	for i := 0; i < 4; i++ {
		x[12+i] = binary.LittleEndian.Uint32(nonce[4*i:])
	}

	for i := 0; i < 10; i++ {
		quarterRound(&x, 0, 4, 8, 12)
		quarterRound(&x, 1, 5, 9, 13)
		quarterRound(&x, 2, 6, 10, 14)
		quarterRound(&x, 3, 7, 11, 15)
		quarterRound(&x, 0, 5, 10, 15)
		quarterRound(&x, 1, 6, 11, 12)
		quarterRound(&x, 2, 7, 8, 13)
		quarterRound(&x, 3, 4, 9, 14)
	}

	var out [32]byte
	for i := 0; i < 4; i++ {
		binary.LittleEndian.PutUint32(out[4*i:], x[i])
		binary.LittleEndian.PutUint32(out[16+4*i:], x[12+i])
	}
	return out
}

// xChaCha20XOR applies XChaCha20 (24-byte nonce): HChaCha20 key extension
// followed by IETF ChaCha20 over a 12-byte nonce with a zeroed counter word.
func xChaCha20XOR(dst, src []byte, key [32]byte, nonce [24]byte) error {
	if len(dst) < len(src) {
		return errors.New("paseto: XChaCha20 destination buffer too short")
	}
	var hNonce [16]byte
	copy(hNonce[:], nonce[:16])
	subkey := hChaCha20(key, hNonce)

	var ietfNonce [12]byte
	// First word is zero; the remaining 8 bytes are the last half of the
	// XChaCha20 nonce (draft-irtf-cfrg-xchacha, section 2.3).
	copy(ietfNonce[4:], nonce[16:24])

	chacha20XOR(dst[:len(src)], src, subkey, ietfNonce)
	return nil
}
