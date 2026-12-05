package aceoscore

import (
	"bytes"
	"fmt"
)

// KDF info type markers (RFC 8613 §3.2.1).
const (
	KDFTypeKey = "Key"
	KDFTypeIV  = "IV"
)

// Secrets holds the derived OSCORE keying material for the RS-side security
// context. ID roles follow the RFC 9203 exchange mapping:
//
//	ID1 (ace_client_recipientid, chosen by the client) is the RS Sender ID
//	    -> RS Sender Key encrypts RS responses (client Recipient Key).
//	ID2 (ace_server_recipientid, chosen by the RS) is the RS Recipient ID
//	    -> RS Recipient Key decrypts client requests (client Sender Key).
type Secrets struct {
	SenderKey    []byte // derived with SenderID   (ID1), type "Key"
	RecipientKey []byte // derived with RecipientID (ID2), type "Key"
	CommonIV     []byte // derived with empty id, type "IV"
	// InfoSender/InfoRecipient/InfoIV are the exact CBOR info inputs used,
	// exposed for interop testing and auditing.
	InfoSender    []byte
	InfoRecipient []byte
	InfoIV        []byte
	MasterSalt    []byte // the final Master Salt actually used (salt || N1 || N2)
}

// BuildOSCOREInfo serializes the RFC 8613 §3.2.1 HKDF info structure:
//
//	info = [ id : bstr, id_context : bstr / nil, alg_aead : int, type : tstr, L : uint ]
//
// For Common IV derivation id is the empty byte string. idContextEncoded
// controls whether the ID Context is emitted as a bstr or as CBOR null.
func BuildOSCOREInfo(id, idContext []byte, algAEAD int64, keyType string, length int) []byte {
	e := NewEncoder()
	e.WriteArrayHead(5)
	e.WriteBytes(id)
	if len(idContext) > 0 {
		e.WriteBytes(idContext)
	} else {
		e.WriteNull()
	}
	e.WriteInt(algAEAD)
	e.WriteText(keyType)
	e.WriteUint(uint64(length))
	return e.Bytes()
}

// CombineMasterSalt implements the RFC 9203 §4.3 rule:
//
//	Master Salt = input salt (from OSCORE_Input_Material) || N1 || N2
func CombineMasterSalt(inputSalt, nonce1, nonce2 []byte) []byte {
	out := make([]byte, 0, len(inputSalt)+len(nonce1)+len(nonce2))
	out = append(out, inputSalt...)
	out = append(out, nonce1...)
	out = append(out, nonce2...)
	return out
}

// DeriveSecrets derives the RS Sender Key, RS Recipient Key and Common IV
// from the validated material, the negotiated final Master Salt and the two
// exchanged identifiers. The material algorithms must already have been
// validated via InputMaterial.Validate.
func DeriveSecrets(mat *InputMaterial, masterSalt, senderID, recipientID []byte) (*Secrets, error) {
	if mat == nil {
		return nil, wrap(ErrMalformedMaterial, "nil input material")
	}
	hkdfInfo, ok := LookupHKDF(mat.HKDFAlg)
	if !ok {
		return nil, wrap(ErrUnsupportedAlgorithm, "unknown HKDF algorithm %d", mat.HKDFAlg)
	}
	aeadInfo, ok := LookupAEAD(mat.AEADAlg)
	if !ok {
		return nil, wrap(ErrUnsupportedAlgorithm, "unknown AEAD algorithm %d", mat.AEADAlg)
	}
	if len(senderID) == 0 {
		return nil, wrap(ErrRecipientIDConflict, "Sender ID (ID1) must be non-empty")
	}
	if len(recipientID) == 0 {
		return nil, wrap(ErrRecipientIDConflict, "Recipient ID (ID2) must be non-empty")
	}
	if bytes.Equal(senderID, recipientID) {
		return nil, wrap(ErrRecipientIDConflict, "Sender ID and Recipient ID must differ (both %x)", senderID)
	}

	infoSender := BuildOSCOREInfo(senderID, mat.ContextID, mat.AEADAlg, KDFTypeKey, aeadInfo.KeyLen)
	infoRecipient := BuildOSCOREInfo(recipientID, mat.ContextID, mat.AEADAlg, KDFTypeKey, aeadInfo.KeyLen)
	infoIV := BuildOSCOREInfo(nil, mat.ContextID, mat.AEADAlg, KDFTypeIV, aeadInfo.NonceLen)

	senderKey, err := HKDF(hkdfInfo.New, masterSalt, mat.MasterSecret, infoSender, aeadInfo.KeyLen)
	if err != nil {
		return nil, fmt.Errorf("derive sender key: %w", err)
	}
	recipientKey, err := HKDF(hkdfInfo.New, masterSalt, mat.MasterSecret, infoRecipient, aeadInfo.KeyLen)
	if err != nil {
		return nil, fmt.Errorf("derive recipient key: %w", err)
	}
	commonIV, err := HKDF(hkdfInfo.New, masterSalt, mat.MasterSecret, infoIV, aeadInfo.NonceLen)
	if err != nil {
		return nil, fmt.Errorf("derive common IV: %w", err)
	}

	return &Secrets{
		SenderKey:     senderKey,
		RecipientKey:  recipientKey,
		CommonIV:      commonIV,
		InfoSender:    infoSender,
		InfoRecipient: infoRecipient,
		InfoIV:        infoIV,
		MasterSalt:    append([]byte(nil), masterSalt...),
	}, nil
}

// OSCORENonce computes the AEAD nonce from the Common IV and a Partial IV
// (RFC 8613 §5.2): the big-endian Partial IV is left-padded with zero bytes
// to the Common IV length and XORed into the Common IV (right-aligned).
func OSCORENonce(commonIV, partialIV []byte) ([]byte, error) {
	if len(commonIV) == 0 {
		return nil, wrap(ErrConfiguration, "common IV is empty")
	}
	if len(partialIV) > len(commonIV) {
		return nil, wrap(ErrMalformedToken, "Partial IV length %d exceeds Common IV length %d", len(partialIV), len(commonIV))
	}
	nonce := make([]byte, len(commonIV))
	copy(nonce, commonIV)
	offset := len(commonIV) - len(partialIV)
	for i, b := range partialIV {
		nonce[offset+i] ^= b
	}
	return nonce, nil
}

// EncodePartialIV encodes a sender sequence number as the minimal big-endian
// Partial IV byte string (RFC 8613). Sequence zero encodes as an empty byte
// string, which is the canonical on-wire representation.
func EncodePartialIV(seq uint64) []byte {
	switch {
	case seq == 0:
		return nil
	case seq <= 0xff:
		return []byte{byte(seq)}
	case seq <= 0xffff:
		return []byte{byte(seq >> 8), byte(seq)}
	case seq <= 0xffffff:
		return []byte{byte(seq >> 16), byte(seq >> 8), byte(seq)}
	case seq <= 0xffffffff:
		return []byte{byte(seq >> 24), byte(seq >> 16), byte(seq >> 8), byte(seq)}
	case seq <= 0xffffffffff:
		return []byte{byte(seq >> 32), byte(seq >> 24), byte(seq >> 16), byte(seq >> 8), byte(seq)}
	case seq <= 0xffffffffffff:
		return []byte{byte(seq >> 40), byte(seq >> 32), byte(seq >> 24), byte(seq >> 16), byte(seq >> 8), byte(seq)}
	case seq <= 0xffffffffffffff:
		return []byte{byte(seq >> 48), byte(seq >> 40), byte(seq >> 32), byte(seq >> 24), byte(seq >> 16), byte(seq >> 8), byte(seq)}
	default:
		return []byte{byte(seq >> 56), byte(seq >> 48), byte(seq >> 40), byte(seq >> 32), byte(seq >> 24), byte(seq >> 16), byte(seq >> 8), byte(seq)}
	}
}

// DecodePartialIV decodes a Partial IV byte string as a big-endian sequence
// number. An empty Partial IV denotes sequence number zero.
func DecodePartialIV(piv []byte) (uint64, error) {
	if len(piv) > 8 {
		return 0, wrap(ErrMalformedToken, "Partial IV too long: %d bytes", len(piv))
	}
	var seq uint64
	for _, b := range piv {
		seq = seq<<8 | uint64(b)
	}
	return seq, nil
}
