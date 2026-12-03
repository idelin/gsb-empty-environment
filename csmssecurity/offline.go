package csmssecurity

import (
	"crypto/ed25519"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/x509"
	"encoding/binary"
	"fmt"
	"strings"
	"sync"
	"time"
)

const (
	// OfflineRecordVersion is the canonical record format version.
	OfflineRecordVersion uint16 = 1

	offlineMaxFieldLength = 256
)

var (
	offlineRecordDomain     = []byte("csmssecurity/offline-charging-record/v1\x00")
	deviceKeyRotationDomain = []byte("csmssecurity/device-key-rotation/v1\x00")
)

// OfflineTransaction is the billing data supplied by a charge point when it
// appends a record to an offline chain.
type OfflineTransaction struct {
	TransactionID string
	StartedAt     time.Time
	EndedAt       time.Time
	MeterStartWh  uint64
	MeterStopWh   uint64
	AmountMinor   int64
	Currency      string
}

// OfflineRecord is a signed, chained billing record. StartedAtUnix and
// EndedAtUnix are Unix seconds. PrevHash is the SHA-256 digest of the full
// previous record (including its signature); the first record uses the zero
// hash.
type OfflineRecord struct {
	Version       uint16
	ChainID       string
	DeviceID      string
	Sequence      uint64
	TransactionID string
	StartedAtUnix int64
	EndedAtUnix   int64
	MeterStartWh  uint64
	MeterStopWh   uint64
	AmountMinor   int64
	Currency      string
	PrevHash      [32]byte
	Signature     []byte
}

// Validate checks every signed field except the signature itself.
func (r OfflineRecord) Validate() error {
	if r.Version != OfflineRecordVersion {
		return fmt.Errorf("%w: unsupported offline record version %d", ErrInvalidInput, r.Version)
	}
	if r.ChainID == "" || r.DeviceID == "" || r.TransactionID == "" {
		return fmt.Errorf("%w: chain, device, and transaction IDs are required", ErrInvalidInput)
	}
	if len(r.ChainID) > offlineMaxFieldLength || len(r.DeviceID) > maxIdentityLength || len(r.TransactionID) > offlineMaxFieldLength {
		return fmt.Errorf("%w: offline record field is too long", ErrInvalidInput)
	}
	if err := validateStationID(r.DeviceID); err != nil {
		return err
	}
	if strings.ContainsAny(r.ChainID, "\x00\r\n") || strings.ContainsAny(r.TransactionID, "\x00\r\n") {
		return fmt.Errorf("%w: offline record field contains control characters", ErrInvalidInput)
	}
	if r.Sequence == 0 {
		return fmt.Errorf("%w: sequence starts at 1", ErrSequence)
	}
	if r.StartedAtUnix <= 0 || r.EndedAtUnix <= 0 {
		return fmt.Errorf("%w: transaction timestamps are required", ErrInvalidInput)
	}
	if r.EndedAtUnix < r.StartedAtUnix {
		return fmt.Errorf("%w: transaction end precedes start", ErrInvalidInput)
	}
	if r.MeterStopWh < r.MeterStartWh {
		return fmt.Errorf("%w: meter stop is below meter start", ErrInvalidInput)
	}
	if r.AmountMinor < 0 {
		return fmt.Errorf("%w: transaction amount must not be negative", ErrInvalidInput)
	}
	if len(r.Currency) != 3 || strings.ToUpper(r.Currency) != r.Currency {
		return fmt.Errorf("%w: currency must be an uppercase three-letter code", ErrInvalidInput)
	}
	return nil
}

// SigningBytes returns the canonical domain-separated bytes covered by the
// signature. Fields are length-prefixed to prevent delimiter ambiguity.
func (r OfflineRecord) SigningBytes() ([]byte, error) {
	if err := r.Validate(); err != nil {
		return nil, err
	}
	message := make([]byte, 0, len(offlineRecordDomain)+512)
	message = append(message, offlineRecordDomain...)
	var version [2]byte
	binary.BigEndian.PutUint16(version[:], r.Version)
	message = append(message, version[:]...)
	var err error
	if message, err = appendWireString(message, r.ChainID); err != nil {
		return nil, err
	}
	if message, err = appendWireString(message, r.DeviceID); err != nil {
		return nil, err
	}
	var number [8]byte
	binary.BigEndian.PutUint64(number[:], r.Sequence)
	message = append(message, number[:]...)
	if message, err = appendWireString(message, r.TransactionID); err != nil {
		return nil, err
	}
	binary.BigEndian.PutUint64(number[:], uint64(r.StartedAtUnix))
	message = append(message, number[:]...)
	binary.BigEndian.PutUint64(number[:], uint64(r.EndedAtUnix))
	message = append(message, number[:]...)
	binary.BigEndian.PutUint64(number[:], r.MeterStartWh)
	message = append(message, number[:]...)
	binary.BigEndian.PutUint64(number[:], r.MeterStopWh)
	message = append(message, number[:]...)
	binary.BigEndian.PutUint64(number[:], uint64(r.AmountMinor))
	message = append(message, number[:]...)
	if message, err = appendWireString(message, r.Currency); err != nil {
		return nil, err
	}
	message = append(message, r.PrevHash[:]...)
	return message, nil
}

// Sign signs the record with the device's Ed25519 private key. The previous
// hash must already be set correctly by the caller or chain builder.
func (r OfflineRecord) Sign(privateKey ed25519.PrivateKey) (OfflineRecord, error) {
	if len(privateKey) != ed25519.PrivateKeySize {
		return OfflineRecord{}, fmt.Errorf("%w: invalid Ed25519 private key", ErrSignature)
	}
	message, err := r.SigningBytes()
	if err != nil {
		return OfflineRecord{}, err
	}
	signature := ed25519.Sign(privateKey, message)
	r.Signature = append([]byte(nil), signature...)
	return r, nil
}

// Verify checks the Ed25519 signature over the canonical record fields.
func (r OfflineRecord) Verify(publicKey ed25519.PublicKey) error {
	if err := r.Validate(); err != nil {
		return err
	}
	if len(publicKey) != ed25519.PublicKeySize {
		return fmt.Errorf("%w: invalid Ed25519 public key", ErrSignature)
	}
	if len(r.Signature) != ed25519.SignatureSize {
		return fmt.Errorf("%w: signature must be %d bytes", ErrSignature, ed25519.SignatureSize)
	}
	message, err := r.SigningBytes()
	if err != nil {
		return err
	}
	if !ed25519.Verify(publicKey, message, r.Signature) {
		return ErrSignature
	}
	return nil
}

// Hash returns the digest used as the next record's PrevHash. The signature is
// part of the digest, so altering either the signed fields or signature
// changes the chain link.
func (r OfflineRecord) Hash() ([32]byte, error) {
	message, err := r.SigningBytes()
	if err != nil {
		return [32]byte{}, err
	}
	if len(r.Signature) != ed25519.SignatureSize {
		return [32]byte{}, fmt.Errorf("%w: signature must be %d bytes", ErrSignature, ed25519.SignatureSize)
	}
	var signatureLength [4]byte
	binary.BigEndian.PutUint32(signatureLength[:], uint32(len(r.Signature)))
	message = append(message, signatureLength[:]...)
	message = append(message, r.Signature...)
	return sha256.Sum256(message), nil
}

// OfflineChainBuilder appends correctly linked records for one device chain.
// Each builder must be used by one device and must not be rewound after a
// record has been accepted.
type OfflineChainBuilder struct {
	mu       sync.Mutex
	deviceID string
	chainID  string
	key      ed25519.PrivateKey
	next     uint64
	prev     [32]byte
}

// NewOfflineChainBuilder creates a chain at sequence 1 with the zero anchor.
func NewOfflineChainBuilder(deviceID, chainID string, privateKey ed25519.PrivateKey) (*OfflineChainBuilder, error) {
	if err := validateStationID(deviceID); err != nil {
		return nil, err
	}
	if chainID == "" || len(chainID) > offlineMaxFieldLength {
		return nil, fmt.Errorf("%w: chain ID is required and must be at most %d bytes", ErrInvalidInput, offlineMaxFieldLength)
	}
	if strings.ContainsAny(chainID, "\x00\r\n") {
		return nil, fmt.Errorf("%w: chain ID contains control characters", ErrInvalidInput)
	}
	if len(privateKey) != ed25519.PrivateKeySize {
		return nil, fmt.Errorf("%w: invalid Ed25519 private key", ErrSignature)
	}
	return &OfflineChainBuilder{
		deviceID: deviceID,
		chainID:  chainID,
		key:      append(ed25519.PrivateKey(nil), privateKey...),
		next:     1,
	}, nil
}

// Append signs and advances one transaction. The builder advances only after
// validation and signing succeed.
func (b *OfflineChainBuilder) Append(transaction OfflineTransaction) (OfflineRecord, error) {
	if b == nil {
		return OfflineRecord{}, fmt.Errorf("%w: nil chain builder", ErrInvalidConfiguration)
	}
	if transaction.TransactionID == "" || len(transaction.TransactionID) > offlineMaxFieldLength {
		return OfflineRecord{}, fmt.Errorf("%w: transaction ID is required", ErrInvalidInput)
	}
	if transaction.StartedAt.IsZero() || transaction.EndedAt.IsZero() || transaction.EndedAt.Before(transaction.StartedAt) {
		return OfflineRecord{}, fmt.Errorf("%w: invalid transaction time interval", ErrInvalidInput)
	}
	if transaction.MeterStopWh < transaction.MeterStartWh || transaction.AmountMinor < 0 {
		return OfflineRecord{}, fmt.Errorf("%w: invalid meter or amount values", ErrInvalidInput)
	}

	b.mu.Lock()
	defer b.mu.Unlock()
	if b.next == 0 {
		return OfflineRecord{}, fmt.Errorf("%w: chain sequence exhausted", ErrSequence)
	}

	record := OfflineRecord{
		Version:       OfflineRecordVersion,
		ChainID:       b.chainID,
		DeviceID:      b.deviceID,
		Sequence:      b.next,
		TransactionID: transaction.TransactionID,
		StartedAtUnix: transaction.StartedAt.Unix(),
		EndedAtUnix:   transaction.EndedAt.Unix(),
		MeterStartWh:  transaction.MeterStartWh,
		MeterStopWh:   transaction.MeterStopWh,
		AmountMinor:   transaction.AmountMinor,
		Currency:      transaction.Currency,
		PrevHash:      b.prev,
	}
	record, err := record.Sign(b.key)
	if err != nil {
		return OfflineRecord{}, err
	}
	head, err := record.Hash()
	if err != nil {
		return OfflineRecord{}, err
	}
	b.prev = head
	if b.next == ^uint64(0) {
		b.next = 0
	} else {
		b.next++
	}
	return record, nil
}

// NextSequence reports the sequence that Append will use next.
func (b *OfflineChainBuilder) NextSequence() uint64 {
	if b == nil {
		return 0
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.next
}

// ChainHead is the durable replay watermark for one chain.
type ChainHead struct {
	DeviceID string
	ChainID  string
	Sequence uint64
	Hash     [32]byte
}

// ReplayStore persists the highest committed sequence and hash per chain. An
// implementation used by multiple gateway processes should perform Save as a
// compare-and-swap against the previously loaded head.
type ReplayStore interface {
	Load(chainID string) (ChainHead, bool, error)
	Save(head ChainHead) error
}

// MemoryReplayStore is a concurrency-safe replay store for a single gateway
// process. Production deployments should supply durable storage.
type MemoryReplayStore struct {
	mu    sync.RWMutex
	heads map[string]ChainHead
}

// NewMemoryReplayStore creates an empty in-memory replay store.
func NewMemoryReplayStore() *MemoryReplayStore {
	return &MemoryReplayStore{heads: make(map[string]ChainHead)}
}

// Load returns a copy of the committed head.
func (s *MemoryReplayStore) Load(chainID string) (ChainHead, bool, error) {
	if s == nil {
		return ChainHead{}, false, fmt.Errorf("%w: nil replay store", ErrInvalidConfiguration)
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	head, ok := s.heads[chainID]
	return head, ok, nil
}

// Save advances a chain and refuses to move its sequence backwards.
func (s *MemoryReplayStore) Save(head ChainHead) error {
	if s == nil {
		return fmt.Errorf("%w: nil replay store", ErrInvalidConfiguration)
	}
	if head.ChainID == "" || head.DeviceID == "" || head.Sequence == 0 {
		return fmt.Errorf("%w: incomplete replay head", ErrInvalidConfiguration)
	}
	var zero [32]byte
	if head.Hash == zero {
		return fmt.Errorf("%w: replay head has no chain hash", ErrInvalidConfiguration)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if current, ok := s.heads[head.ChainID]; ok {
		if current.DeviceID != head.DeviceID || head.Sequence <= current.Sequence {
			return fmt.Errorf("%w: replay head would move backwards or change device", ErrReplay)
		}
	}
	s.heads[head.ChainID] = head
	return nil
}

// DeviceKeyRegistry binds each device identity to an Ed25519 verification key.
// Reregistering the same key is idempotent; replacing it requires a signature
// from the old key through Rotate.
type DeviceKeyRegistry struct {
	mu   sync.RWMutex
	keys map[string]ed25519.PublicKey
}

// NewDeviceKeyRegistry creates an empty registry.
func NewDeviceKeyRegistry() *DeviceKeyRegistry {
	return &DeviceKeyRegistry{keys: make(map[string]ed25519.PublicKey)}
}

// Register stores the first key for a device.
func (r *DeviceKeyRegistry) Register(deviceID string, publicKey ed25519.PublicKey) error {
	if r == nil {
		return fmt.Errorf("%w: nil device key registry", ErrInvalidConfiguration)
	}
	if err := validateStationID(deviceID); err != nil {
		return err
	}
	if len(publicKey) != ed25519.PublicKeySize {
		return fmt.Errorf("%w: invalid Ed25519 public key", ErrSignature)
	}
	key := append(ed25519.PublicKey(nil), publicKey...)

	r.mu.Lock()
	defer r.mu.Unlock()
	if current, ok := r.keys[deviceID]; ok {
		if subtle.ConstantTimeCompare(current, key) == 1 {
			return nil
		}
		return ErrKeyConflict
	}
	r.keys[deviceID] = key
	return nil
}

// RegisterFromCertificate validates a trusted device certificate and binds
// its Ed25519 public key to the device identity. This prevents an offline
// billing key from being provisioned independently of the certificate
// identity.
func (r *DeviceKeyRegistry) RegisterFromCertificate(deviceID string, der []byte, roots *x509.CertPool, now time.Time) error {
	cert, err := ValidateDeviceCertificate(der, roots, deviceID, now)
	if err != nil {
		return err
	}
	publicKey, ok := cert.PublicKey.(ed25519.PublicKey)
	if !ok {
		return fmt.Errorf("%w: offline signing requires an Ed25519 certificate key", ErrCertificateIssuance)
	}
	return r.Register(deviceID, publicKey)
}

// Rotate replaces a device key only when the old key signs the canonical
// rotation message for the new key.
func (r *DeviceKeyRegistry) Rotate(deviceID string, newKey ed25519.PublicKey, oldKeyProof []byte) error {
	if r == nil {
		return fmt.Errorf("%w: nil device key registry", ErrInvalidConfiguration)
	}
	if len(newKey) != ed25519.PublicKeySize || len(oldKeyProof) != ed25519.SignatureSize {
		return fmt.Errorf("%w: invalid Ed25519 rotation material", ErrSignature)
	}
	message, err := DeviceKeyRotationMessage(deviceID, newKey)
	if err != nil {
		return err
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	current, ok := r.keys[deviceID]
	if !ok {
		return fmt.Errorf("%w: device has no registered key", ErrUnknownDeviceKey)
	}
	if !ed25519.Verify(current, message, oldKeyProof) {
		return fmt.Errorf("%w: old key did not authorize replacement", ErrSignature)
	}
	r.keys[deviceID] = append(ed25519.PublicKey(nil), newKey...)
	return nil
}

// DeviceKeyRotationMessage returns the canonical bytes signed by the old
// device key to authorize a key replacement.
func DeviceKeyRotationMessage(deviceID string, newKey ed25519.PublicKey) ([]byte, error) {
	if err := validateStationID(deviceID); err != nil {
		return nil, err
	}
	if len(newKey) != ed25519.PublicKeySize {
		return nil, fmt.Errorf("%w: invalid Ed25519 public key", ErrSignature)
	}
	message := append([]byte(nil), deviceKeyRotationDomain...)
	var err error
	if message, err = appendWireString(message, deviceID); err != nil {
		return nil, err
	}
	message, err = appendWireString(message, string(newKey))
	if err != nil {
		return nil, err
	}
	return message, nil
}

// Key returns a copy of the current verification key.
func (r *DeviceKeyRegistry) Key(deviceID string) (ed25519.PublicKey, error) {
	if r == nil {
		return nil, fmt.Errorf("%w: nil device key registry", ErrInvalidConfiguration)
	}
	r.mu.RLock()
	defer r.mu.RUnlock()
	key, ok := r.keys[deviceID]
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrUnknownDeviceKey, deviceID)
	}
	return append(ed25519.PublicKey(nil), key...), nil
}

// OfflineVerifier validates signed record batches and advances replay state
// only after the whole batch succeeds.
type OfflineVerifier struct {
	mu    sync.Mutex
	keys  *DeviceKeyRegistry
	store ReplayStore
}

// NewOfflineVerifier creates a verifier over a trusted device key registry
// and a durable replay store.
func NewOfflineVerifier(keys *DeviceKeyRegistry, store ReplayStore) (*OfflineVerifier, error) {
	if keys == nil || store == nil {
		return nil, fmt.Errorf("%w: key registry and replay store are required", ErrInvalidConfiguration)
	}
	return &OfflineVerifier{keys: keys, store: store}, nil
}

// VerifyBatch accepts records only in increasing sequence order for one
// device and chain. If any record fails, no replay watermark is advanced.
func (v *OfflineVerifier) VerifyBatch(records []OfflineRecord) (ChainHead, error) {
	if v == nil || v.keys == nil || v.store == nil {
		return ChainHead{}, fmt.Errorf("%w: uninitialized offline verifier", ErrInvalidConfiguration)
	}
	if len(records) == 0 {
		return ChainHead{}, fmt.Errorf("%w: empty record batch", ErrInvalidInput)
	}

	// Copy signatures before taking the verifier lock so a caller cannot
	// mutate the signed bytes between verification and cursor persistence.
	batch := make([]OfflineRecord, len(records))
	for i, record := range records {
		batch[i] = record
		batch[i].Signature = append([]byte(nil), record.Signature...)
	}

	v.mu.Lock()
	defer v.mu.Unlock()

	first := batch[0]
	if err := first.Validate(); err != nil {
		return ChainHead{}, err
	}
	key, err := v.keys.Key(first.DeviceID)
	if err != nil {
		return ChainHead{}, err
	}
	head, ok, err := v.store.Load(first.ChainID)
	if err != nil {
		return ChainHead{}, fmt.Errorf("%w: %v", ErrReplayStore, err)
	}
	if ok {
		var zero [32]byte
		if head.Sequence == 0 || head.Hash == zero {
			return ChainHead{}, fmt.Errorf("%w: replay head is incomplete", ErrReplayStore)
		}
		if head.ChainID != first.ChainID || head.DeviceID != first.DeviceID {
			return ChainHead{}, fmt.Errorf("%w: replay head belongs to another device or chain", ErrChainBroken)
		}
		if head.Sequence == ^uint64(0) {
			return ChainHead{}, fmt.Errorf("%w: chain sequence exhausted", ErrSequence)
		}
	}

	cursor := head
	hasHead := ok
	for _, record := range batch {
		if err := record.Validate(); err != nil {
			return ChainHead{}, err
		}
		if record.DeviceID != first.DeviceID || record.ChainID != first.ChainID {
			return ChainHead{}, fmt.Errorf("%w: batch mixes devices or chains", ErrInvalidInput)
		}

		if hasHead {
			switch {
			case record.Sequence <= cursor.Sequence:
				return ChainHead{}, fmt.Errorf("%w: sequence %d is already committed at %d", ErrReplay, record.Sequence, cursor.Sequence)
			case record.Sequence != cursor.Sequence+1:
				return ChainHead{}, fmt.Errorf("%w: expected %d, got %d", ErrSequence, cursor.Sequence+1, record.Sequence)
			case record.PrevHash != cursor.Hash:
				return ChainHead{}, fmt.Errorf("%w: previous hash mismatch at sequence %d", ErrChainBroken, record.Sequence)
			}
		} else {
			if record.Sequence != 1 {
				return ChainHead{}, fmt.Errorf("%w: first record must have sequence 1, got %d", ErrSequence, record.Sequence)
			}
			var zero [32]byte
			if record.PrevHash != zero {
				return ChainHead{}, fmt.Errorf("%w: genesis record must use the zero anchor", ErrChainBroken)
			}
		}

		if err := record.Verify(key); err != nil {
			return ChainHead{}, err
		}
		digest, err := record.Hash()
		if err != nil {
			return ChainHead{}, err
		}
		cursor = ChainHead{
			DeviceID: record.DeviceID,
			ChainID:  record.ChainID,
			Sequence: record.Sequence,
			Hash:     digest,
		}
		hasHead = true
	}

	if err := v.store.Save(cursor); err != nil {
		return ChainHead{}, fmt.Errorf("%w: %v", ErrReplayStore, err)
	}
	return cursor, nil
}

// VerifyRecord is a one-record convenience wrapper for VerifyBatch.
func (v *OfflineVerifier) VerifyRecord(record OfflineRecord) (ChainHead, error) {
	return v.VerifyBatch([]OfflineRecord{record})
}

// VerifyOfflineChain verifies signatures and links for an audit snapshot,
// without consulting or changing replay state. The first record must use the
// zero anchor.
func VerifyOfflineChain(records []OfflineRecord, publicKey ed25519.PublicKey) (ChainHead, error) {
	if len(records) == 0 {
		return ChainHead{}, fmt.Errorf("%w: empty record chain", ErrInvalidInput)
	}
	if len(publicKey) != ed25519.PublicKeySize {
		return ChainHead{}, fmt.Errorf("%w: invalid Ed25519 public key", ErrSignature)
	}
	first := records[0]
	if err := first.Validate(); err != nil {
		return ChainHead{}, err
	}
	var zero [32]byte
	if first.Sequence != 1 || first.PrevHash != zero {
		return ChainHead{}, fmt.Errorf("%w: chain does not start at the zero-anchored sequence 1", ErrChainBroken)
	}

	var head ChainHead
	for i, record := range records {
		if err := record.Validate(); err != nil {
			return ChainHead{}, err
		}
		if record.DeviceID != first.DeviceID || record.ChainID != first.ChainID {
			return ChainHead{}, fmt.Errorf("%w: chain mixes devices or chain IDs", ErrInvalidInput)
		}
		if record.Sequence != uint64(i+1) {
			return ChainHead{}, fmt.Errorf("%w: expected sequence %d, got %d", ErrSequence, i+1, record.Sequence)
		}
		if i > 0 && record.PrevHash != head.Hash {
			return ChainHead{}, fmt.Errorf("%w: previous hash mismatch at sequence %d", ErrChainBroken, record.Sequence)
		}
		if err := record.Verify(publicKey); err != nil {
			return ChainHead{}, err
		}
		digest, err := record.Hash()
		if err != nil {
			return ChainHead{}, err
		}
		head = ChainHead{
			DeviceID: record.DeviceID,
			ChainID:  record.ChainID,
			Sequence: record.Sequence,
			Hash:     digest,
		}
	}
	return head, nil
}
