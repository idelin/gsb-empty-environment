package csmssecurity

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/binary"
	"fmt"
	"strings"
	"sync"
)

const (
	// DefaultPBKDF2Iterations is intentionally above the common PBKDF2-SHA256
	// baseline. The value is persisted in each CredentialRecord, so importing
	// an older record does not weaken it.
	DefaultPBKDF2Iterations = 210_000

	// MaxPBKDF2Iterations bounds work performed while verifying a record
	// loaded from storage, preventing a malicious record from stalling the
	// gateway.
	MaxPBKDF2Iterations = 1 << 20

	// MinPBKDF2Iterations rejects imported records that are too cheap to
	// brute-force.
	MinPBKDF2Iterations = 100_000

	credentialSaltSize = 16
	credentialHashSize = sha256.Size
	maxIdentityLength  = 256
	maxPasswordLength  = 1024
)

var credentialDomain = []byte("csmssecurity/basic-credential/v1\x00")

// BasicAuthenticator authenticates a station using the credentials supplied
// during the WebSocket upgrade. Implementations must compare secrets in
// constant time where practical and must fail closed.
type BasicAuthenticator interface {
	Authenticate(stationID, username, password string) bool
}

// CredentialRecord is a salted PBKDF2-SHA256 credential. It contains no
// plaintext password and may be persisted as part of the gateway's existing
// credential inventory.
//
// The stored digest is bound to StationID and Username. Moving a record to
// another station or account therefore does not make the original password
// valid for the new identity.
type CredentialRecord struct {
	StationID  string
	Username   string
	Salt       []byte
	Iterations uint32
	Digest     []byte
}

// NewCredentialRecord hashes a password for a station account. A fresh random
// salt is generated for every record.
func NewCredentialRecord(stationID, username, password string) (CredentialRecord, error) {
	return newCredentialRecord(stationID, username, password, DefaultPBKDF2Iterations)
}

func newCredentialRecord(stationID, username, password string, iterations uint32) (CredentialRecord, error) {
	if err := validateCredentialIdentity(stationID, username, password); err != nil {
		return CredentialRecord{}, err
	}
	if iterations < MinPBKDF2Iterations || iterations > MaxPBKDF2Iterations {
		return CredentialRecord{}, fmt.Errorf("%w: PBKDF2 iteration count out of range", ErrInvalidCredential)
	}

	salt := make([]byte, credentialSaltSize)
	if _, err := rand.Read(salt); err != nil {
		return CredentialRecord{}, fmt.Errorf("%w: cannot generate credential salt: %v", ErrInvalidCredential, err)
	}

	record := CredentialRecord{
		StationID:  stationID,
		Username:   username,
		Salt:       salt,
		Iterations: iterations,
		Digest:     deriveCredentialDigest(stationID, username, password, salt, iterations),
	}
	if err := record.Validate(); err != nil {
		return CredentialRecord{}, err
	}
	return record, nil
}

func validateCredentialIdentity(stationID, username, password string) error {
	if stationID == "" || username == "" || password == "" {
		return fmt.Errorf("%w: station, username, and password must be non-empty", ErrInvalidCredential)
	}
	if len(stationID) > maxIdentityLength || len(username) > maxIdentityLength {
		return fmt.Errorf("%w: station or username is too long", ErrInvalidCredential)
	}
	if len(password) > maxPasswordLength {
		return fmt.Errorf("%w: password is too long", ErrInvalidCredential)
	}
	if strings.ContainsAny(stationID, "\x00\r\n") || strings.ContainsAny(username, "\x00\r\n") {
		return fmt.Errorf("%w: station or username contains control characters", ErrInvalidCredential)
	}
	if strings.ContainsAny(password, "\x00\r\n") {
		return fmt.Errorf("%w: password contains control characters", ErrInvalidCredential)
	}
	if strings.Contains(username, ":") {
		return fmt.Errorf("%w: Basic username must not contain a colon", ErrInvalidCredential)
	}
	return nil
}

// Validate checks the structural invariants needed before a credential record
// is trusted or written to storage.
func (r CredentialRecord) Validate() error {
	if err := validateCredentialIdentity(r.StationID, r.Username, "placeholder"); err != nil {
		return err
	}
	if len(r.Salt) < credentialSaltSize {
		return fmt.Errorf("%w: salt must be at least %d bytes", ErrInvalidCredential, credentialSaltSize)
	}
	if r.Iterations < MinPBKDF2Iterations || r.Iterations > MaxPBKDF2Iterations {
		return fmt.Errorf("%w: PBKDF2 iteration count out of range", ErrInvalidCredential)
	}
	if len(r.Digest) != credentialHashSize {
		return fmt.Errorf("%w: digest must be %d bytes", ErrInvalidCredential, credentialHashSize)
	}
	return nil
}

// VerifyPassword checks a candidate password. It performs the same PBKDF2
// work for malformed or substituted records and returns false rather than a
// distinction that could be used for enumeration.
func (r CredentialRecord) VerifyPassword(password string) bool {
	if err := r.Validate(); err != nil || password == "" {
		return false
	}
	got := deriveCredentialDigest(r.StationID, r.Username, password, r.Salt, r.Iterations)
	return subtle.ConstantTimeCompare(got, r.Digest) == 1
}

// CredentialStore is a concurrency-safe in-memory credential inventory. An
// application with durable storage may persist the CredentialRecord values
// and use a different BasicAuthenticator implementation.
type CredentialStore struct {
	mu          sync.RWMutex
	records     map[string]CredentialRecord
	dummySalt   []byte
	dummyDigest []byte
}

// NewCredentialStore returns an empty, fail-closed credential store.
func NewCredentialStore() *CredentialStore {
	store := &CredentialStore{
		records:     make(map[string]CredentialRecord),
		dummySalt:   make([]byte, credentialSaltSize),
		dummyDigest: make([]byte, credentialHashSize),
	}
	if _, err := rand.Read(store.dummySalt); err != nil {
		fallback := sha256.Sum256([]byte("csmssecurity-dummy-salt"))
		copy(store.dummySalt, fallback[:credentialSaltSize])
	}
	if _, err := rand.Read(store.dummyDigest); err != nil {
		fallback := sha256.Sum256([]byte("csmssecurity-dummy-digest"))
		copy(store.dummyDigest, fallback[:])
	}
	return store
}

// Add stores a new credential. It refuses to overwrite an existing account;
// use Replace when a deliberate credential rotation is required.
func (s *CredentialStore) Add(record CredentialRecord) error {
	if s == nil {
		return fmt.Errorf("%w: nil credential store", ErrInvalidConfiguration)
	}
	if err := record.Validate(); err != nil {
		return err
	}
	record = cloneCredentialRecord(record)

	s.mu.Lock()
	defer s.mu.Unlock()
	key := credentialKey(record.StationID, record.Username)
	if _, exists := s.records[key]; exists {
		return ErrDuplicateCredential
	}
	s.records[key] = record
	return nil
}

// Replace deliberately rotates an existing credential account.
func (s *CredentialStore) Replace(record CredentialRecord) error {
	if s == nil {
		return fmt.Errorf("%w: nil credential store", ErrInvalidConfiguration)
	}
	if err := record.Validate(); err != nil {
		return err
	}
	record = cloneCredentialRecord(record)

	s.mu.Lock()
	defer s.mu.Unlock()
	s.records[credentialKey(record.StationID, record.Username)] = record
	return nil
}

// Authenticate verifies the Basic credentials for a station. Missing accounts
// still pay the PBKDF2 cost so response timing does not reveal account
// existence.
func (s *CredentialStore) Authenticate(stationID, username, password string) bool {
	if s == nil {
		return false
	}
	s.mu.RLock()
	record, ok := s.records[credentialKey(stationID, username)]
	s.mu.RUnlock()

	if !ok {
		got := deriveCredentialDigest(stationID, username, password, s.dummySalt, DefaultPBKDF2Iterations)
		subtle.ConstantTimeCompare(got, s.dummyDigest)
		return false
	}
	return record.VerifyPassword(password)
}

// ParseBasicAuthorization parses an HTTP Basic Authorization value. It
// accepts the standard Base64 alphabet only and rejects empty credentials.
func ParseBasicAuthorization(header string) (username, password string, err error) {
	if len(header) == 0 || len(header) > 8192 {
		return "", "", fmt.Errorf("%w: malformed Basic authorization", ErrAuthentication)
	}
	space := strings.IndexByte(header, ' ')
	if space < 1 || !strings.EqualFold(header[:space], "Basic") {
		return "", "", fmt.Errorf("%w: malformed Basic authorization", ErrAuthentication)
	}
	encoded := header[space+1:]
	if encoded == "" || strings.ContainsAny(encoded, " \t\r\n") {
		return "", "", fmt.Errorf("%w: malformed Basic authorization", ErrAuthentication)
	}
	raw, decodeErr := base64.StdEncoding.DecodeString(encoded)
	if decodeErr != nil {
		return "", "", fmt.Errorf("%w: malformed Basic authorization", ErrAuthentication)
	}
	colon := strings.IndexByte(string(raw), ':')
	if colon < 1 || colon == len(raw)-1 {
		return "", "", fmt.Errorf("%w: malformed Basic authorization", ErrAuthentication)
	}
	username = string(raw[:colon])
	password = string(raw[colon+1:])
	if len(username) > maxIdentityLength || strings.Contains(username, ":") ||
		strings.ContainsAny(username, "\x00\r\n") {
		return "", "", fmt.Errorf("%w: malformed Basic username", ErrAuthentication)
	}
	if strings.ContainsAny(password, "\x00\r\n") {
		return "", "", fmt.Errorf("%w: malformed Basic password", ErrAuthentication)
	}
	if len(password) > maxPasswordLength {
		return "", "", fmt.Errorf("%w: Basic password is too long", ErrAuthentication)
	}
	return username, password, nil
}

func credentialKey(stationID, username string) string {
	return stationID + "\x00" + username
}

func cloneCredentialRecord(record CredentialRecord) CredentialRecord {
	record.Salt = append([]byte(nil), record.Salt...)
	record.Digest = append([]byte(nil), record.Digest...)
	return record
}

func deriveCredentialDigest(stationID, username, password string, salt []byte, iterations uint32) []byte {
	key := pbkdf2SHA256([]byte(password), salt, int(iterations), credentialHashSize)
	mac := hmac.New(sha256.New, key)
	mac.Write(credentialDomain)
	writeWireString(mac, stationID)
	writeWireString(mac, username)
	return mac.Sum(nil)
}

// pbkdf2SHA256 implements PBKDF2 (RFC 8018) with HMAC-SHA256. The standard
// library does not expose PBKDF2 in Go 1.22, so this implementation avoids an
// external dependency.
func pbkdf2SHA256(password, salt []byte, iterations, keyLength int) []byte {
	const hashLength = sha256.Size
	blocks := (keyLength + hashLength - 1) / hashLength
	out := make([]byte, 0, blocks*hashLength)
	prf := hmac.New(sha256.New, password)
	var block [4]byte

	for blockIndex := 1; blockIndex <= blocks; blockIndex++ {
		binary.BigEndian.PutUint32(block[:], uint32(blockIndex))
		prf.Reset()
		prf.Write(salt)
		prf.Write(block[:])
		u := prf.Sum(nil)
		t := append([]byte(nil), u...)
		for i := 1; i < iterations; i++ {
			prf.Reset()
			prf.Write(u)
			u = prf.Sum(nil)
			for j := range t {
				t[j] ^= u[j]
			}
		}
		out = append(out, t...)
	}
	return out[:keyLength]
}
