package amt

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"sync"
	"sync/atomic"
)

// SecretGeneration is one local relay Response MAC key generation.
type SecretGeneration struct {
	Epoch uint64
	Key   []byte
}

// KeyRing holds exactly two active generations: the current key used to mint
// new MACs and the previous key retained only during the smooth-rotation
// grace period. Rotating again drops the previous generation permanently.
type KeyRing struct {
	mu       sync.RWMutex
	current  SecretGeneration
	previous *SecretGeneration
	epochSeq atomic.Uint64
}

// NewKeyRing creates a ring with one current key and no grace key.
func NewKeyRing(current []byte) (*KeyRing, error) {
	if len(current) < 16 {
		return nil, errors.New("amt: MAC key must be at least 16 bytes")
	}
	r := &KeyRing{}
	r.epochSeq.Store(1)
	r.current = SecretGeneration{Epoch: 1, Key: append([]byte(nil), current...)}
	return r, nil
}

// MustNewKeyRing creates a ring or panics when the key is too short. It is
// intended for tests and process startup with validated configuration.
func MustNewKeyRing(current []byte) *KeyRing {
	r, err := NewKeyRing(current)
	if err != nil {
		panic(err)
	}
	return r
}

// NewKeyRingWithGenerations creates a ring containing current and previous
// grace keys. A nil previous key is allowed.
func NewKeyRingWithGenerations(current, previous []byte) (*KeyRing, error) {
	r, err := NewKeyRing(current)
	if err != nil {
		return nil, err
	}
	if len(previous) > 0 {
		if len(previous) < 16 {
			return nil, errors.New("amt: previous MAC key must be at least 16 bytes")
		}
		r.previous = &SecretGeneration{Epoch: 0, Key: append([]byte(nil), previous...)}
	}
	return r, nil
}

// GenerateKey returns a cryptographically random 32-byte MAC key.
func GenerateKey() ([]byte, error) {
	key := make([]byte, 32)
	if _, err := rand.Read(key); err != nil {
		return nil, err
	}
	return key, nil
}

// Rotate installs next as the current generation and shifts the old current
// generation into the previous grace slot. The older previous generation is
// discarded and can no longer verify MACs.
func (r *KeyRing) Rotate(next []byte) (newEpoch uint64, previousEpoch uint64, err error) {
	if len(next) < 16 {
		return 0, 0, errors.New("amt: new MAC key must be at least 16 bytes")
	}
	newEpoch = r.epochSeq.Add(1)
	keyCopy := append([]byte(nil), next...)

	r.mu.Lock()
	defer r.mu.Unlock()
	old := r.current
	previous := old
	r.previous = &previous
	r.current = SecretGeneration{Epoch: newEpoch, Key: keyCopy}
	return newEpoch, old.Epoch, nil
}

// CurrentEpoch returns the current key generation number.
func (r *KeyRing) CurrentEpoch() uint64 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.current.Epoch
}

// PreviousEpoch returns the grace-key epoch, or zero when absent.
func (r *KeyRing) PreviousEpoch() uint64 {
	r.mu.RLock()
	defer r.mu.RUnlock()
	if r.previous == nil {
		return 0
	}
	return r.previous.Epoch
}

// MACInput writes the canonical MAC input: normalized source IP bytes,
// big-endian source UDP port and big-endian 32-bit Request Nonce.
func MACInput(w io.Writer, sourceIP net.IP, sourcePort uint16, nonce uint32) error {
	ip := sourceIP
	if v4 := ip.To4(); v4 != nil {
		ip = v4
	} else if ip != nil {
		ip = ip.To16()
	}
	if len(ip) != net.IPv4len && len(ip) != net.IPv6len {
		return fmt.Errorf("amt: invalid source IP %q", sourceIP.String())
	}
	if _, err := w.Write(ip); err != nil {
		return err
	}
	var tail [NonceSize + 2]byte
	binary.BigEndian.PutUint16(tail[:2], sourcePort)
	binary.BigEndian.PutUint32(tail[2:], nonce)
	_, err := w.Write(tail[:])
	return err
}

// ResponseMAC computes HMAC-SHA-256 over the canonical tuple/nonce input and
// returns the high-order 48 bits.
func ResponseMAC(key []byte, sourceIP net.IP, sourcePort uint16, nonce uint32) ([MACSize]byte, error) {
	h := hmac.New(sha256.New, key)
	if err := MACInput(h, sourceIP, sourcePort, nonce); err != nil {
		return [MACSize]byte{}, err
	}
	sum := h.Sum(nil)
	var mac [MACSize]byte
	copy(mac[:], sum[:MACSize])
	return mac, nil
}

// CurrentResponseMAC mints a MAC with the current generation.
func (r *KeyRing) CurrentResponseMAC(sourceIP net.IP, sourcePort uint16, nonce uint32) ([MACSize]byte, error) {
	r.mu.RLock()
	key := append([]byte(nil), r.current.Key...)
	r.mu.RUnlock()
	return ResponseMAC(key, sourceIP, sourcePort, nonce)
}

// VerifyResponseMAC checks a 48-bit MAC against both the current and previous
// grace generations. Every candidate comparison is constant time and the
// method does not early-return on a mismatch.
func (r *KeyRing) VerifyResponseMAC(received []byte, sourceIP net.IP, sourcePort uint16, nonce uint32) bool {
	if len(received) != MACSize {
		return false
	}
	var got [MACSize]byte
	copy(got[:], received)

	r.mu.RLock()
	currentKey := append([]byte(nil), r.current.Key...)
	var previousKey []byte
	if r.previous != nil {
		previousKey = append([]byte(nil), r.previous.Key...)
	}
	r.mu.RUnlock()

	currentMAC, err := ResponseMAC(currentKey, sourceIP, sourcePort, nonce)
	if err != nil {
		return false
	}
	matched := subtle.ConstantTimeCompare(got[:], currentMAC[:])

	if previousKey != nil {
		previousMAC, err := ResponseMAC(previousKey, sourceIP, sourcePort, nonce)
		if err == nil {
			matched |= subtle.ConstantTimeCompare(got[:], previousMAC[:])
		}
	}
	return matched == 1
}
