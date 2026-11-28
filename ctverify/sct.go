package ctverify

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"encoding/asn1"
	"encoding/binary"
	"errors"
)

// SCTVersionV1 is the only defined SignedCertificateTimestamp version.
const SCTVersionV1 uint8 = 0

// Log entry type identifiers from RFC 6962 section 3.1.
const (
	X509EntryType    uint16 = 0 // timestamped_entry
	PrecertEntryType uint16 = 1 // precert_entry
)

// Hash and signature algorithm identifiers used inside DigitallySigned
// (RFC 5246 cipher-suite numbering), restricted to the CT-relevant subset.
const (
	HashSHA256 uint8 = 4
	SignECDSA  uint8 = 3 // ECDSA with the curve implied by the public key
	SignRSA    uint8 = 1 // RSASSA-PKCS1-v1_5
)

// SignatureType values from RFC 6962 section 3.5.
const (
	signatureTypeCertificateTimestamp uint8 = 0
	signatureTypeTreeHash             uint8 = 1
)

var (
	// ErrMalformed is returned when an SCT, STH, or leaf is not encoded
	// according to the RFC 6962 big-endian wire format.
	ErrMalformed = errors.New("ctverify: malformed encoding")
	// ErrUnsupportedVersion is returned when sct_version is not v1 (0).
	ErrUnsupportedVersion = errors.New("ctverify: unsupported SCT version")
	// ErrUnsupportedAlgorithm is returned for a signature/hash algorithm other
	// than SHA256 ECDSA P-256 or SHA256 RSA PKCS#1 v1.5.
	ErrUnsupportedAlgorithm = errors.New("ctverify: unsupported signature algorithm")
	// ErrUnknownLog is returned when no trusted log key matches a LogID.
	ErrUnknownLog = errors.New("ctverify: unknown log id")
	// ErrBadSignature is returned when a signature fails cryptographic
	// verification.
	ErrBadSignature = errors.New("ctverify: signature verification failed")

	// poisonExtensionOID is the CT precertificate poison extension
	// 1.3.6.1.4.1.11129.2.4.3 defined in RFC 6962 section 3.1.
	poisonExtensionOID = asn1.ObjectIdentifier{1, 3, 6, 1, 4, 1, 11129, 2, 4, 3}
)

// putU24 writes a 24-bit big-endian unsigned integer.
func putU24(b []byte, v uint32) {
	b[0] = byte(v >> 16)
	b[1] = byte(v >> 8)
	b[2] = byte(v)
}

// DigitallySigned mirrors the RFC 5246 DigitallySigned structure:
//
//	struct {
//	    SignatureAndHashAlgorithm algorithm;
//	    opaque signature<0..2^16-1>;
//	} DigitallySigned;
type DigitallySigned struct {
	HashAlgorithm      uint8
	SignatureAlgorithm uint8
	Signature          []byte
}

// Marshal encodes a DigitallySigned structure.
func (d *DigitallySigned) Marshal() ([]byte, error) {
	if len(d.Signature) > 0xffff {
		return nil, ErrMalformed
	}
	out := make([]byte, 4+len(d.Signature))
	out[0] = d.HashAlgorithm
	out[1] = d.SignatureAlgorithm
	binary.BigEndian.PutUint16(out[2:4], uint16(len(d.Signature)))
	copy(out[4:], d.Signature)
	return out, nil
}

// Unmarshal parses a DigitallySigned structure, returning the trailing bytes.
func (d *DigitallySigned) Unmarshal(data []byte) ([]byte, error) {
	if len(data) < 4 {
		return nil, ErrMalformed
	}
	d.HashAlgorithm = data[0]
	d.SignatureAlgorithm = data[1]
	sigLen := int(binary.BigEndian.Uint16(data[2:4]))
	if len(data) < 4+sigLen {
		return nil, ErrMalformed
	}
	d.Signature = append([]byte(nil), data[4:4+sigLen]...)
	return data[4+sigLen:], nil
}

// SignedCertificateTimestamp is the RFC 6962 section 3.2 SCT structure in its
// big-endian on-the-wire form.
type SignedCertificateTimestamp struct {
	SCTVersion uint8
	LogID      [32]byte // SHA-256 of the log's SubjectPublicKeyInfo
	Timestamp  uint64   // milliseconds since the Unix epoch
	Extensions []byte
	Signature  DigitallySigned
}

// Marshal serializes an SCT.
func (s *SignedCertificateTimestamp) Marshal() ([]byte, error) {
	if s.SCTVersion != SCTVersionV1 {
		return nil, ErrUnsupportedVersion
	}
	if len(s.Extensions) > 0xffff {
		return nil, ErrMalformed
	}
	out := make([]byte, 0, 1+32+8+2+len(s.Extensions)+4+len(s.Signature.Signature))
	out = append(out, s.SCTVersion)
	out = append(out, s.LogID[:]...)
	out = binary.BigEndian.AppendUint64(out, s.Timestamp)
	out = binary.BigEndian.AppendUint16(out, uint16(len(s.Extensions)))
	out = append(out, s.Extensions...)
	sig, err := s.Signature.Marshal()
	if err != nil {
		return nil, err
	}
	out = append(out, sig...)
	return out, nil
}

// Unmarshal parses an SCT, returning any trailing bytes.
func (s *SignedCertificateTimestamp) Unmarshal(data []byte) ([]byte, error) {
	if len(data) < 1+32+8+2 {
		return nil, ErrMalformed
	}
	s.SCTVersion = data[0]
	if s.SCTVersion != SCTVersionV1 {
		return nil, ErrUnsupportedVersion
	}
	copy(s.LogID[:], data[1:33])
	s.Timestamp = binary.BigEndian.Uint64(data[33:41])
	extLen := int(binary.BigEndian.Uint16(data[41:43]))
	if len(data) < 43+extLen {
		return nil, ErrMalformed
	}
	s.Extensions = append([]byte(nil), data[43:43+extLen]...)
	rest, err := s.Signature.Unmarshal(data[43+extLen:])
	if err != nil {
		return nil, err
	}
	return rest, nil
}

// PrecertEntry carries the precertificate-specific MerkleTreeLeaf fields.
type PrecertEntry struct {
	IssuerKeyHash  [32]byte
	TBSCertificate []byte // DER TBSCertificate with the poison extension removed
}

// MerkleTreeLeaf is the RFC 6962 section 3.4 MerkleTreeLeaf structure.
type MerkleTreeLeaf struct {
	Version    uint8
	EntryType  uint16
	Timestamp  uint64
	Extensions []byte

	// X509Cert holds the leaf certificate DER when EntryType == X509EntryType.
	X509Cert []byte
	// Precert is populated when EntryType == PrecertEntryType.
	Precert *PrecertEntry
}

// Marshal serializes a MerkleTreeLeaf for hashing and SCT input construction.
func (l *MerkleTreeLeaf) Marshal() ([]byte, error) {
	if l.Version != SCTVersionV1 {
		return nil, ErrUnsupportedVersion
	}
	if len(l.Extensions) > 0xffff {
		return nil, ErrMalformed
	}
	var body bytes.Buffer
	body.WriteByte(l.Version)
	var entryType [2]byte
	binary.BigEndian.PutUint16(entryType[:], l.EntryType)
	body.Write(entryType[:])
	body.Write(binary.BigEndian.AppendUint64(nil, l.Timestamp))

	switch l.EntryType {
	case X509EntryType:
		if len(l.X509Cert) == 0 || len(l.X509Cert) > 0xffffff {
			return nil, ErrMalformed
		}
		var lenBuf [3]byte
		putU24(lenBuf[:], uint32(len(l.X509Cert)))
		body.Write(lenBuf[:])
		body.Write(l.X509Cert)
	case PrecertEntryType:
		if l.Precert == nil || len(l.Precert.TBSCertificate) == 0 ||
			len(l.Precert.TBSCertificate) > 0xffffff {
			return nil, ErrMalformed
		}
		body.Write(l.Precert.IssuerKeyHash[:])
		var lenBuf [3]byte
		putU24(lenBuf[:], uint32(len(l.Precert.TBSCertificate)))
		body.Write(lenBuf[:])
		body.Write(l.Precert.TBSCertificate)
	default:
		return nil, ErrMalformed
	}
	body.Write(binary.BigEndian.AppendUint16(nil, uint16(len(l.Extensions))))
	body.Write(l.Extensions)
	return body.Bytes(), nil
}

// Hash returns the RFC 6962 leaf hash SHA-256(0x00 || MerkleTreeLeaf),
// including the leaf domain separator.
func (l *MerkleTreeLeaf) Hash() ([HashSize]byte, error) {
	raw, err := l.Marshal()
	if err != nil {
		return [HashSize]byte{}, err
	}
	return HashLeaf(raw), nil
}

// CertificateTimestampInput returns the exact bytes an SCT signature covers:
// the serialized MerkleTreeLeaf ("certificate_timestamp", RFC 6962 3.5).
func (l *MerkleTreeLeaf) CertificateTimestampInput() ([]byte, error) {
	return l.Marshal()
}

// LogIDFromSPKI returns the RFC 6962 log id: SHA-256 over the log's DER-encoded
// SubjectPublicKeyInfo.
func LogIDFromSPKI(publicKey crypto.PublicKey) ([32]byte, error) {
	spki, err := x509.MarshalPKIXPublicKey(publicKey)
	if err != nil {
		return [32]byte{}, err
	}
	return sha256.Sum256(spki), nil
}

// LogInfo binds a log id to its operator and public key.
type LogInfo struct {
	LogID     [32]byte
	Operator  string
	PublicKey crypto.PublicKey
}

// LogStore is the set of logs a client or monitor trusts.
type LogStore struct {
	logs map[[32]byte]LogInfo
}

// NewLogStore creates a LogStore. If LogID is the zero value for an entry it
// is derived from the public key per RFC 6962; otherwise it is checked.
func NewLogStore(infos ...LogInfo) (*LogStore, error) {
	store := &LogStore{logs: make(map[[32]byte]LogInfo)}
	for _, info := range infos {
		if info.PublicKey == nil {
			return nil, ErrMalformed
		}
		id, err := LogIDFromSPKI(info.PublicKey)
		if err != nil {
			return nil, err
		}
		var zero [32]byte
		if info.LogID != zero && info.LogID != id {
			return nil, ErrMalformed
		}
		info.LogID = id
		store.logs[info.LogID] = info
	}
	return store, nil
}

// Lookup returns the trusted log for the given id.
func (s *LogStore) Lookup(id [32]byte) (LogInfo, bool) {
	info, ok := s.logs[id]
	return info, ok
}

// verifySignature checks a DigitallySigned value against a log public key over
// the SHA-256 digest of input.
func verifySignature(key crypto.PublicKey, ds DigitallySigned, input []byte) error {
	if ds.HashAlgorithm != HashSHA256 {
		return ErrUnsupportedAlgorithm
	}
	digest := sha256.Sum256(input)
	switch pub := key.(type) {
	case *ecdsa.PublicKey:
		if ds.SignatureAlgorithm != SignECDSA {
			return ErrUnsupportedAlgorithm
		}
		if !ecdsa.VerifyASN1(pub, digest[:], ds.Signature) {
			return ErrBadSignature
		}
	case *rsa.PublicKey:
		if ds.SignatureAlgorithm != SignRSA {
			return ErrUnsupportedAlgorithm
		}
		if err := rsa.VerifyPKCS1v15(pub, crypto.SHA256, digest[:], ds.Signature); err != nil {
			return ErrBadSignature
		}
	default:
		return ErrUnsupportedAlgorithm
	}
	return nil
}

// VerifySCT validates an SCT signature over the certificate_timestamp input
// reconstructed from leaf using the trusted log key identified by sct.LogID.
func (s *LogStore) VerifySCT(sct *SignedCertificateTimestamp, leaf *MerkleTreeLeaf) error {
	if sct.SCTVersion != SCTVersionV1 {
		return ErrUnsupportedVersion
	}
	info, ok := s.Lookup(sct.LogID)
	if !ok {
		return ErrUnknownLog
	}
	input, err := leaf.CertificateTimestampInput()
	if err != nil {
		return err
	}
	return verifySignature(info.PublicKey, sct.Signature, input)
}

// SignedTreeHead is the RFC 6962 section 3.5 signed tree-head information.
type SignedTreeHead struct {
	Version           uint8
	Timestamp         uint64
	TreeSize          uint64
	SHA256RootHash    [HashSize]byte
	TreeHeadSignature DigitallySigned
}

// treeHashInput builds the 50-byte tree_hash signing input:
//
//	version (1) | signature_type=tree_hash (1) | timestamp (8) |
//	tree_size (8) | sha256_root_hash (32)
func (h *SignedTreeHead) treeHashInput() []byte {
	out := make([]byte, 0, 1+1+8+8+HashSize)
	out = append(out, h.Version)
	out = append(out, signatureTypeTreeHash)
	out = binary.BigEndian.AppendUint64(out, h.Timestamp)
	out = binary.BigEndian.AppendUint64(out, h.TreeSize)
	out = append(out, h.SHA256RootHash[:]...)
	return out
}

// Marshal serializes the tree head signature block (the to-be-signed fields
// followed by the DigitallySigned structure).
func (h *SignedTreeHead) Marshal() ([]byte, error) {
	if h.Version != SCTVersionV1 {
		return nil, ErrUnsupportedVersion
	}
	sig, err := h.TreeHeadSignature.Marshal()
	if err != nil {
		return nil, err
	}
	return append(h.treeHashInput(), sig...), nil
}

// Unmarshal parses a serialized SignedTreeHead, returning any trailing bytes.
func (h *SignedTreeHead) Unmarshal(data []byte) ([]byte, error) {
	if len(data) < 1+1+8+8+HashSize {
		return nil, ErrMalformed
	}
	h.Version = data[0]
	if h.Version != SCTVersionV1 {
		return nil, ErrUnsupportedVersion
	}
	if data[1] != signatureTypeTreeHash {
		return nil, ErrMalformed
	}
	h.Timestamp = binary.BigEndian.Uint64(data[2:10])
	h.TreeSize = binary.BigEndian.Uint64(data[10:18])
	copy(h.SHA256RootHash[:], data[18:18+HashSize])
	return h.TreeHeadSignature.Unmarshal(data[18+HashSize:])
}

// VerifySTHSignature checks an STH signature against a specific trusted log.
// An STH has no embedded LogID, so the caller identifies the issuing log.
func (s *LogStore) VerifySTHSignature(logID [32]byte, sth *SignedTreeHead) error {
	if sth.Version != SCTVersionV1 {
		return ErrUnsupportedVersion
	}
	info, ok := s.Lookup(logID)
	if !ok {
		return ErrUnknownLog
	}
	return verifySignature(info.PublicKey, sth.TreeHeadSignature, sth.treeHashInput())
}
