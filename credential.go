package edhoc

import (
	"crypto"
	"crypto/ecdh"
	"crypto/sha256"
	"fmt"
	"strconv"
	"sync"
)

// Credential is a trusted authentication credential. IDCred is the canonical
// CBOR map sent in ID_CRED_R / ID_CRED_I. CRED is the serialized authentication
// credential (for example a CBOR-encoded CWT, C509, or COSE_Key) and is
// included verbatim in the transcript hash and signature/MAC external AAD.
type Credential struct {
	IDCred           []byte
	CRED             []byte
	PublicKey        crypto.PublicKey
	PrivateKey       crypto.PrivateKey
	StaticPublicKey  *ecdh.PublicKey
	StaticPrivateKey *ecdh.PrivateKey
}

// KIDID encodes ID_CRED = {4: kid}.
func KIDID(kid int64) ([]byte, error) {
	if kid < 0 || kid > 255 {
		return nil, fmt.Errorf("%w: kid must be a one-byte integer", ErrCredentialBinding)
	}
	return EncodeCBOR(MapValue(MapEntryFor(IntValue(4), IntValue(kid))))
}

// X5TID encodes ID_CRED = {34: [-15, SHA-256(CRED)/64]}.
func X5TID(credential []byte) ([]byte, error) {
	if len(credential) == 0 {
		return nil, fmt.Errorf("%w: empty credential", ErrCredentialBinding)
	}
	sum := sha256.Sum256(credential)
	mapValue := MapValue(MapEntryFor(
		IntValue(34),
		ArrayValue(
			IntValue(-15),
			BytesValue(sum[:8]),
		),
	))
	return EncodeCBOR(mapValue)
}

// NewKIDCredential constructs a credential identified by a numeric kid.
func NewKIDCredential(kid int64, cred []byte, publicKey crypto.PublicKey, privateKey crypto.PrivateKey) (*Credential, error) {
	id, err := KIDID(kid)
	if err != nil {
		return nil, err
	}
	return &Credential{
		IDCred: id, CRED: append([]byte(nil), cred...),
		PublicKey: publicKey, PrivateKey: privateKey,
	}, nil
}

// NewX5TCredential constructs a credential whose ID_CRED contains the
// deterministic SHA-256/64 hash of cred.
func NewX5TCredential(cred []byte, publicKey crypto.PublicKey, privateKey crypto.PrivateKey) (*Credential, error) {
	id, err := X5TID(cred)
	if err != nil {
		return nil, err
	}
	return &Credential{
		IDCred: id, CRED: append([]byte(nil), cred...),
		PublicKey: publicKey, PrivateKey: privateKey,
	}, nil
}

// WithStaticKeys attaches static ECDH keys for methods 1, 2, and 3.
func (c *Credential) WithStaticKeys(publicKey *ecdh.PublicKey, privateKey *ecdh.PrivateKey) *Credential {
	c.StaticPublicKey = publicKey
	c.StaticPrivateKey = privateKey
	return c
}

func (c *Credential) validate() error {
	if len(c.IDCred) == 0 || len(c.CRED) == 0 {
		return fmt.Errorf("%w: credential and ID_CRED are required", ErrCredentialBinding)
	}
	id, err := DecodeCBOR(c.IDCred)
	if err != nil {
		return fmt.Errorf("%w: invalid ID_CRED CBOR", ErrCredentialBinding)
	}
	if id.Kind != CBORMap || len(id.Map) != 1 {
		return fmt.Errorf("%w: ID_CRED must be a one-entry CBOR map", ErrCredentialBinding)
	}
	entry := id.Map[0]
	if entry.Key.Kind != CBORInt {
		return fmt.Errorf("%w: unsupported ID_CRED header parameter", ErrCredentialBinding)
	}
	switch entry.Key.Int {
	case 4:
		if entry.Value.Kind != CBORInt && entry.Value.Kind != CBORBytes {
			return fmt.Errorf("%w: kid must be int or bstr", ErrCredentialBinding)
		}
	case 34:
		if err := validateX5T(entry.Value, c.CRED); err != nil {
			return err
		}
	default:
		return fmt.Errorf("%w: unsupported ID_CRED header parameter %d", ErrCredentialBinding, entry.Key.Int)
	}
	if c.PublicKey == nil && c.StaticPublicKey == nil {
		return fmt.Errorf("%w: credential has no authentication public key", ErrCredentialBinding)
	}
	return nil
}

func validateX5T(v *Value, credential []byte) error {
	if v.Kind != CBORArray || len(v.Array) != 2 {
		return fmt.Errorf("%w: x5t must be [algorithm, digest]", ErrCredentialBinding)
	}
	alg := v.Array[0]
	digest := v.Array[1]
	if alg.Kind != CBORInt || digest.Kind != CBORBytes {
		return fmt.Errorf("%w: unsupported x5t algorithm", ErrCredentialBinding)
	}
	sum := sha256.Sum256(credential)
	var expected []byte
	switch alg.Int {
	case -15: // SHA-256/64
		expected = sum[:8]
	case -16: // SHA-256
		expected = sum[:]
	default:
		return fmt.Errorf("%w: unsupported x5t algorithm", ErrCredentialBinding)
	}
	if len(digest.Bytes) != len(expected) || !equalBytes(digest.Bytes, expected) {
		return fmt.Errorf("%w: x5t does not match CRED", ErrCredentialBinding)
	}
	return nil
}

func equalBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	var diff byte
	for i := range a {
		diff |= a[i] ^ b[i]
	}
	return diff == 0
}

func idCredKey(id []byte) (string, error) {
	v, err := DecodeCBOR(id)
	if err != nil {
		return "", fmt.Errorf("%w: invalid ID_CRED", ErrCredentialBinding)
	}
	if v.Kind != CBORMap || len(v.Map) != 1 || v.Map[0].Key.Kind != CBORInt {
		return "", fmt.Errorf("%w: unsupported ID_CRED", ErrCredentialBinding)
	}
	key := v.Map[0].Key.Int
	switch key {
	case 4:
		if v.Map[0].Value.Kind != CBORInt && v.Map[0].Value.Kind != CBORBytes {
			return "", fmt.Errorf("%w: unsupported kid", ErrCredentialBinding)
		}
	case 34:
		if v.Map[0].Value.Kind != CBORArray {
			return "", fmt.Errorf("%w: unsupported x5t", ErrCredentialBinding)
		}
	default:
		return "", fmt.Errorf("%w: unsupported ID_CRED header parameter", ErrCredentialBinding)
	}
	return fmt.Sprintf("raw:%x", id), nil
}

// CredentialStore is a trusted, immutable-by-construction credential lookup
// table. Add rejects duplicate ID_CRED mappings and alias mappings for the same
// serialized credential.
type CredentialStore struct {
	mu      sync.RWMutex
	entries map[string]Credential
	creds   map[string]string
}

// NewCredentialStore creates an empty trusted credential store.
func NewCredentialStore(credentials ...*Credential) (*CredentialStore, error) {
	store := &CredentialStore{
		entries: make(map[string]Credential),
		creds:   make(map[string]string),
	}
	for _, credential := range credentials {
		if credential == nil {
			return nil, fmt.Errorf("%w: nil credential", ErrCredentialBinding)
		}
		if err := store.Add(*credential); err != nil {
			return nil, err
		}
	}
	return store, nil
}

// Add inserts a trusted credential.
func (s *CredentialStore) Add(c Credential) error {
	if s == nil {
		return fmt.Errorf("%w: nil credential store", ErrCredentialBinding)
	}
	if err := c.validate(); err != nil {
		return err
	}
	key, err := idCredKey(c.IDCred)
	if err != nil {
		return err
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.entries == nil {
		s.entries = make(map[string]Credential)
	}
	if s.creds == nil {
		s.creds = make(map[string]string)
	}
	if _, exists := s.entries[key]; exists {
		return fmt.Errorf("%w: duplicate ID_CRED mapping", ErrCredentialBinding)
	}
	credHash := fmt.Sprintf("%x", sha256.Sum256(c.CRED))
	if existing, exists := s.creds[credHash]; exists && existing != key {
		return fmt.Errorf("%w: credential has multiple identifiers", ErrCredentialBinding)
	}
	c.IDCred = append([]byte(nil), c.IDCred...)
	c.CRED = append([]byte(nil), c.CRED...)
	s.entries[key] = c
	s.creds[credHash] = key
	return nil
}

// Resolve maps a canonical ID_CRED to exactly one trusted credential.
func (s *CredentialStore) Resolve(idCred []byte) (Credential, error) {
	if s == nil {
		return Credential{}, fmt.Errorf("%w: nil credential store", ErrCredentialBinding)
	}
	if _, err := DecodeCBOR(idCred); err != nil {
		return Credential{}, fmt.Errorf("%w: invalid ID_CRED CBOR", ErrCredentialBinding)
	}
	key, err := idCredKey(idCred)
	if err != nil {
		return Credential{}, err
	}
	s.mu.RLock()
	c, ok := s.entries[key]
	s.mu.RUnlock()
	if !ok {
		return Credential{}, protocolError(EDHOCErrorUnknownCredential, ErrCredentialBinding, "unknown credential %s", idCredDisplay(idCred))
	}
	// Re-check the binding; this catches direct mutation of an exported struct
	// after it was inserted into the store.
	if err := c.validate(); err != nil {
		return Credential{}, err
	}
	c.IDCred = append([]byte(nil), c.IDCred...)
	c.CRED = append([]byte(nil), c.CRED...)
	return c, nil
}

// Len reports the number of trusted credentials.
func (s *CredentialStore) Len() int {
	if s == nil {
		return 0
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.entries)
}

func idCredDisplay(id []byte) string {
	if len(id) > 16 {
		return fmt.Sprintf("0x%x...", id[:16])
	}
	return "0x" + strconv.FormatUint(uint64(len(id)), 10) + " bytes"
}
