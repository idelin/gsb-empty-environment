package tls13

import (
	"bytes"
	"crypto/cipher"
	"encoding/binary"
	"fmt"
	"math"
	"sync"
)

// ContentType is a TLS record content type.
type ContentType uint8

const (
	ContentTypeChangeCipherSpec ContentType = 20
	ContentTypeAlert            ContentType = 21
	ContentTypeHandshake        ContentType = 22
	ContentTypeApplicationData  ContentType = 23
)

const (
	// MaxPlaintextLength is the maximum TLSPlaintext fragment length.
	MaxPlaintextLength = 1 << 14
	// MaxCiphertextLength is the maximum TLSCiphertext encrypted_record length.
	MaxCiphertextLength = MaxPlaintextLength + 256
	recordHeaderLength  = 5
	legacyRecordVersion = 0x0303

	// Short aliases used throughout the package and by callers.
	MaxPlaintext  = MaxPlaintextLength
	MaxCiphertext = MaxCiphertextLength
)

func (c ContentType) String() string {
	switch c {
	case ContentTypeChangeCipherSpec:
		return "change_cipher_spec"
	case ContentTypeAlert:
		return "alert"
	case ContentTypeHandshake:
		return "handshake"
	case ContentTypeApplicationData:
		return "application_data"
	default:
		return fmt.Sprintf("ContentType(%d)", uint8(c))
	}
}

func (c ContentType) valid() bool {
	return c >= ContentTypeChangeCipherSpec && c <= ContentTypeApplicationData
}

// NonceForSequence returns iv XOR pad64(sequenceNumber), as specified in
// RFC 8446, Section 5.3. The IV is not modified.
func NonceForSequence(iv []byte, sequenceNumber uint64) []byte {
	nonce := bytes.Clone(iv)
	n := len(nonce)
	start := n - 8
	if start < 0 {
		start = 0
	}
	var padded [8]byte
	binary.BigEndian.PutUint64(padded[:], sequenceNumber)
	offset := len(padded) - (n - start)
	for i := start; i < n; i++ {
		nonce[i] ^= padded[offset+i-start]
	}
	return nonce
}

// DirectionalKeys protects records in one direction using one traffic secret.
// It is safe for concurrent use. Sequence generation and key updates are
// serialized so a record cannot straddle a key-generation boundary.
type DirectionalKeys struct {
	mu sync.Mutex

	suite  CipherSuite
	secret []byte
	key    []byte
	iv     []byte
	aead   cipher.AEAD

	sequence   uint64
	generation uint64
}

// NewDirectionalKeys derives key and IV from trafficSecret.
func NewDirectionalKeys(suite CipherSuite, trafficSecret []byte) (*DirectionalKeys, error) {
	d := &DirectionalKeys{suite: suite, secret: cloneBytes(trafficSecret)}
	if err := d.loadKeysLocked(); err != nil {
		return nil, err
	}
	return d, nil
}

func (d *DirectionalKeys) loadKeysLocked() error {
	key, iv, err := TrafficKeyIV(d.suite, d.secret)
	if err != nil {
		return err
	}
	aead, err := d.suite.NewAEAD(key)
	if err != nil {
		return err
	}
	d.key = key
	d.iv = iv
	d.aead = aead
	return nil
}

func (d *DirectionalKeys) Suite() CipherSuite { return d.suite }

func (d *DirectionalKeys) Generation() uint64 {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.generation
}

func (d *DirectionalKeys) Sequence() uint64 {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.sequence
}

// SetSequence sets the next record sequence number. It is primarily useful for
// tests and for importing an already-progressed record stream.
func (d *DirectionalKeys) SetSequence(sequence uint64) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.sequence = sequence
}

func (d *DirectionalKeys) Key() []byte {
	d.mu.Lock()
	defer d.mu.Unlock()
	return cloneBytes(d.key)
}

func (d *DirectionalKeys) IV() []byte {
	d.mu.Lock()
	defer d.mu.Unlock()
	return cloneBytes(d.iv)
}

func (d *DirectionalKeys) TrafficSecret() []byte {
	d.mu.Lock()
	defer d.mu.Unlock()
	return cloneBytes(d.secret)
}

// Update advances to the next traffic-secret generation and resets the
// sequence number to zero.
func (d *DirectionalKeys) Update() error {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.updateLocked()
}

func (d *DirectionalKeys) updateLocked() error {
	next, err := UpdateTrafficSecret(d.suite, d.secret)
	if err != nil {
		return err
	}
	d.secret = next
	if err := d.loadKeysLocked(); err != nil {
		return err
	}
	d.sequence = 0
	d.generation++
	return nil
}

// Seal encrypts content as a complete TLSCiphertext record. padding is the
// number of zero bytes placed after the inner content type.
func (d *DirectionalKeys) Seal(contentType ContentType, content []byte, padding int) ([]byte, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.sealLocked(contentType, content, padding)
}

func (d *DirectionalKeys) sealLocked(contentType ContentType, content []byte, padding int) ([]byte, error) {
	if !contentType.valid() {
		return nil, protocolError(AlertUnexpectedMessage, ErrInvalidContentType, "%s", contentType)
	}
	if len(content) > MaxPlaintextLength {
		return nil, protocolError(AlertRecordOverflow, ErrRecordOverflow, "plaintext is %d bytes", len(content))
	}
	if padding < 0 {
		return nil, fmt.Errorf("%w: negative padding", ErrInvalidLength)
	}
	if padding > math.MaxInt-len(content)-1 {
		return nil, protocolError(AlertRecordOverflow, ErrRecordOverflow, "padding length overflows")
	}
	innerLen := len(content) + 1 + padding
	if innerLen > MaxCiphertextLength-d.aead.Overhead() {
		return nil, protocolError(AlertRecordOverflow, ErrRecordOverflow,
			"TLSInnerPlaintext is %d bytes, ciphertext limit is %d", innerLen, MaxCiphertextLength)
	}
	if d.sequence == math.MaxUint64 {
		return nil, protocolError(AlertInternalError, ErrSequenceExhausted,
			"refusing to reuse nonce at sequence number %d", d.sequence)
	}

	inner := make([]byte, innerLen)
	copy(inner, content)
	inner[len(content)] = byte(contentType)
	// The remaining bytes are already zero padding.

	ciphertextLen := innerLen + d.aead.Overhead()
	header := []byte{
		byte(ContentTypeApplicationData),
		byte(legacyRecordVersion >> 8),
		byte(legacyRecordVersion & 0xff),
		byte(ciphertextLen >> 8),
		byte(ciphertextLen),
	}
	nonce := NonceForSequence(d.iv, d.sequence)
	record := make([]byte, recordHeaderLength, recordHeaderLength+ciphertextLen)
	copy(record, header)
	record = d.aead.Seal(record, nonce, inner, header)
	d.sequence++
	return record, nil
}

// SealWithPadding is like Seal but takes explicit padding bytes. TLS 1.3
// padding must consist entirely of zero bytes.
func (d *DirectionalKeys) SealWithPadding(contentType ContentType, content, padding []byte) ([]byte, error) {
	for _, b := range padding {
		if b != 0 {
			return nil, fmt.Errorf("%w: TLS 1.3 record padding must be zero", ErrInvalidLength)
		}
	}
	return d.Seal(contentType, content, len(padding))
}

// Open decrypts a complete TLSCiphertext and returns the real inner content
// type and content after removing padding.
func (d *DirectionalKeys) Open(record []byte) (ContentType, []byte, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.openLocked(record)
}

func (d *DirectionalKeys) openLocked(record []byte) (ContentType, []byte, error) {
	if len(record) < recordHeaderLength {
		return 0, nil, protocolError(AlertUnexpectedMessage, ErrUnexpectedMessage, "truncated TLSCiphertext header")
	}
	if ContentType(record[0]) != ContentTypeApplicationData {
		return 0, nil, protocolError(AlertUnexpectedMessage, ErrUnexpectedMessage,
			"outer content type is %s, want application_data", ContentType(record[0]))
	}
	// legacy_record_version is ignored for TLS 1.3 records (RFC 8446,
	// Section 5.1), but the exact received bytes are still used as AAD.
	ciphertextLen := int(binary.BigEndian.Uint16(record[3:5]))
	if ciphertextLen > MaxCiphertextLength {
		return 0, nil, protocolError(AlertRecordOverflow, ErrRecordOverflow,
			"TLSCiphertext is %d bytes, limit is %d", ciphertextLen, MaxCiphertextLength)
	}
	if len(record) != recordHeaderLength+ciphertextLen {
		return 0, nil, protocolError(AlertDecodeError, ErrDecodeError,
			"record has %d bytes, header declares %d", len(record), recordHeaderLength+ciphertextLen)
	}
	if ciphertextLen < d.aead.Overhead()+1 {
		return 0, nil, protocolError(AlertUnexpectedMessage, ErrUnexpectedMessage, "encrypted record is too short")
	}
	if d.sequence == math.MaxUint64 {
		return 0, nil, protocolError(AlertInternalError, ErrSequenceExhausted,
			"refusing to reuse nonce at sequence number %d", d.sequence)
	}

	header := record[:recordHeaderLength]
	nonce := NonceForSequence(d.iv, d.sequence)
	inner, err := d.aead.Open(nil, nonce, record[recordHeaderLength:], header)
	if err != nil {
		return 0, nil, protocolError(AlertBadRecordMAC, ErrBadRecordMAC, "AEAD authentication failed")
	}

	index := len(inner) - 1
	for index >= 0 && inner[index] == 0 {
		index--
	}
	if index < 0 {
		return 0, nil, protocolError(AlertUnexpectedMessage, ErrUnexpectedMessage, "TLSInnerPlaintext has no content type")
	}
	contentType := ContentType(inner[index])
	if !contentType.valid() {
		return 0, nil, protocolError(AlertUnexpectedMessage, ErrUnexpectedMessage,
			"invalid inner content type %d", inner[index])
	}
	content := cloneBytes(inner[:index])
	if len(content) > MaxPlaintextLength {
		return 0, nil, protocolError(AlertRecordOverflow, ErrRecordOverflow,
			"inner plaintext is %d bytes, limit is %d", len(content), MaxPlaintextLength)
	}
	d.sequence++
	return contentType, content, nil
}

// RecordLayer holds independent read and write directions. A KeyUpdate on one
// direction never advances the other direction's keys or sequence number.
type RecordLayer struct {
	suite CipherSuite
	read  *DirectionalKeys
	write *DirectionalKeys

	// writeMu spans the "send KeyUpdate under old keys, then rotate" operation.
	writeMu sync.Mutex
}

// NewRecordLayer constructs a record layer. readSecret protects incoming
// records and writeSecret protects outgoing records.
func NewRecordLayer(suite CipherSuite, readSecret, writeSecret []byte) (*RecordLayer, error) {
	read, err := NewDirectionalKeys(suite, readSecret)
	if err != nil {
		return nil, err
	}
	write, err := NewDirectionalKeys(suite, writeSecret)
	if err != nil {
		return nil, err
	}
	return &RecordLayer{suite: suite, read: read, write: write}, nil
}

// NewClientRecordLayer constructs a client-direction record layer from the
// client_application_traffic_secret and server_application_traffic_secret.
func NewClientRecordLayer(suite CipherSuite, clientSecret, serverSecret []byte) (*RecordLayer, error) {
	return NewRecordLayer(suite, serverSecret, clientSecret)
}

// NewServerRecordLayer constructs a server-direction record layer from the
// client_application_traffic_secret and server_application_traffic_secret.
func NewServerRecordLayer(suite CipherSuite, clientSecret, serverSecret []byte) (*RecordLayer, error) {
	return NewRecordLayer(suite, clientSecret, serverSecret)
}

func (l *RecordLayer) Suite() CipherSuite { return l.suite }

func (l *RecordLayer) ReadKeys() *DirectionalKeys  { return l.read }
func (l *RecordLayer) WriteKeys() *DirectionalKeys { return l.write }

func (l *RecordLayer) ReadGeneration() uint64  { return l.read.Generation() }
func (l *RecordLayer) WriteGeneration() uint64 { return l.write.Generation() }
func (l *RecordLayer) ReadSequence() uint64    { return l.read.Sequence() }
func (l *RecordLayer) WriteSequence() uint64   { return l.write.Sequence() }

func (l *RecordLayer) Seal(contentType ContentType, content []byte, padding int) ([]byte, error) {
	l.writeMu.Lock()
	defer l.writeMu.Unlock()
	return l.write.Seal(contentType, content, padding)
}

func (l *RecordLayer) Open(record []byte) (ContentType, []byte, error) {
	return l.read.Open(record)
}

func (l *RecordLayer) UpdateRead() error {
	return l.read.Update()
}

func (l *RecordLayer) UpdateWrite() error {
	l.writeMu.Lock()
	defer l.writeMu.Unlock()
	return l.write.Update()
}

// SendKeyUpdate sends a KeyUpdate protected with the current write keys, then
// advances the write key generation and resets the write sequence to zero.
func (l *RecordLayer) SendKeyUpdate(request KeyUpdateRequest) ([]byte, error) {
	message, err := MarshalKeyUpdate(request)
	if err != nil {
		return nil, err
	}
	l.writeMu.Lock()
	defer l.writeMu.Unlock()
	record, err := l.write.Seal(ContentTypeHandshake, message, 0)
	if err != nil {
		return nil, err
	}
	if err := l.write.Update(); err != nil {
		return nil, err
	}
	return record, nil
}

// HandleKeyUpdate processes a peer's KeyUpdate. Read keys advance immediately.
// If the peer requested an update, a KeyUpdate(update_not_requested) is sealed
// with the old write keys and returned; the write generation is then advanced
// and the write sequence reset. The returned record must be sent before any
// later application record.
func (l *RecordLayer) HandleKeyUpdate(message []byte) ([]byte, error) {
	request, err := ParseKeyUpdate(message)
	if err != nil {
		return nil, err
	}
	if err := l.read.Update(); err != nil {
		return nil, err
	}
	if request == UpdateNotRequested {
		return nil, nil
	}

	response, err := MarshalKeyUpdate(UpdateNotRequested)
	if err != nil {
		return nil, err
	}
	l.writeMu.Lock()
	defer l.writeMu.Unlock()
	record, err := l.write.Seal(ContentTypeHandshake, response, 0)
	if err != nil {
		return nil, err
	}
	if err := l.write.Update(); err != nil {
		return nil, err
	}
	return record, nil
}

// ReceiveKeyUpdate is an alias for HandleKeyUpdate.
func (l *RecordLayer) ReceiveKeyUpdate(message []byte) ([]byte, error) {
	return l.HandleKeyUpdate(message)
}

// Encrypt is an alias for Seal.
func (d *DirectionalKeys) Encrypt(contentType ContentType, content []byte, padding int) ([]byte, error) {
	return d.Seal(contentType, content, padding)
}

// Decrypt is an alias for Open.
func (d *DirectionalKeys) Decrypt(record []byte) (ContentType, []byte, error) {
	return d.Open(record)
}

// Encrypt is an alias for RecordLayer.Seal.
func (l *RecordLayer) Encrypt(contentType ContentType, content []byte, padding int) ([]byte, error) {
	return l.Seal(contentType, content, padding)
}

// Decrypt is an alias for RecordLayer.Open.
func (l *RecordLayer) Decrypt(record []byte) (ContentType, []byte, error) {
	return l.Open(record)
}
