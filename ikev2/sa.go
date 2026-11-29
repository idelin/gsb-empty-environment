package ikev2

import "encoding/binary"

// TransformAttribute is one TV/TLV attribute attached to a transform
// (RFC 7296 3.3.5). For TV attributes Value is at most two bytes.
type TransformAttribute struct {
	Type  uint16
	Value []byte
}

// Transform represents one TSi substructure inside a proposal.
type Transform struct {
	Type       byte
	ID         uint16
	Attributes []TransformAttribute
}

// KeyLength returns the key-length attribute (type 14) value and whether it
// was present.
func (t Transform) KeyLength() (uint16, bool) {
	for _, attr := range t.Attributes {
		if attr.Type == 14 && len(attr.Value) == 2 {
			return binary.BigEndian.Uint16(attr.Value), true
		}
	}
	return 0, false
}

// Proposal represents one P substructure of an SA payload.
type Proposal struct {
	Number     uint8
	ProtocolID uint8
	SPI        []byte
	Transforms []Transform
}

// SAPayload is a decoded SA payload body (RFC 7296 3.3).
type SAPayload struct {
	Proposals []Proposal
}

func parseAttributes(buf []byte) ([]TransformAttribute, error) {
	var attrs []TransformAttribute
	for len(buf) > 0 {
		if len(buf) < 4 {
			return nil, ErrSATruncated
		}
		attrType := binary.BigEndian.Uint16(buf[0:2])
		af := attrType&0x8000 != 0
		attrType &^= 0x8000
		if af {
			attrs = append(attrs, TransformAttribute{
				Type:  attrType,
				Value: append([]byte(nil), buf[2:4]...),
			})
			buf = buf[4:]
			continue
		}
		vLen := int(binary.BigEndian.Uint16(buf[2:4]))
		if 4+vLen > len(buf) {
			return nil, ErrSATruncated
		}
		attrs = append(attrs, TransformAttribute{
			Type:  attrType,
			Value: append([]byte(nil), buf[4:4+vLen]...),
		})
		buf = buf[4+vLen:]
	}
	return attrs, nil
}

// ParseSA decodes an SA payload body, enforcing structural integrity of the
// proposal and transform substructure chain (RFC 7296 3.3).
func ParseSA(body []byte) (SAPayload, error) {
	var sa SAPayload
	if len(body) < 4 {
		return sa, ErrSATruncated
	}
	if binary.BigEndian.Uint32(body[0:4]) != 0 {
		return sa, ErrBadDOI
	}
	buf := body[4:]
	expectedNumber := uint8(1)
	for len(buf) > 0 {
		if len(buf) < 8 {
			return sa, ErrSATruncated
		}
		last := buf[0]
		propLen := int(binary.BigEndian.Uint16(buf[2:4]))
		if propLen < 8 || propLen > len(buf) {
			return sa, ErrSATruncated
		}
		prop := Proposal{
			Number:     buf[4],
			ProtocolID: buf[5],
		}
		spiSize := int(buf[6])
		numTransforms := int(buf[7])
		if 8+spiSize > propLen {
			return sa, ErrSATruncated
		}
		prop.SPI = append([]byte(nil), buf[8:8+spiSize]...)
		// Proposals must be numbered sequentially starting at 1. Gaps allow
		// truncation-style downgrade tricks and are rejected.
		if prop.Number != expectedNumber {
			return sa, ErrProposalStructure
		}
		expectedNumber++

		tBuf := buf[8+spiSize : propLen]
		for i := 0; i < numTransforms; i++ {
			if len(tBuf) < 8 {
				return sa, ErrSATruncated
			}
			tLast := tBuf[0]
			// RFC 7296 3.3.2: Transform Length is a single byte at offset 2.
			tLen := int(tBuf[2])
			if tLen < 8 || tLen > len(tBuf) {
				return sa, ErrSATruncated
			}
			tr := Transform{
				Type: tBuf[4],
				ID:   binary.BigEndian.Uint16(tBuf[6:8]),
			}
			attrs, err := parseAttributes(tBuf[8:tLen])
			if err != nil {
				return sa, err
			}
			tr.Attributes = attrs
			prop.Transforms = append(prop.Transforms, tr)
			tBuf = tBuf[tLen:]
			isLast := i == numTransforms-1
			if isLast != (tLast == 0) {
				return sa, ErrProposalStructure
			}
			if !isLast && tLast != 3 {
				return sa, ErrProposalStructure
			}
			if isLast && len(tBuf) != 0 {
				return sa, ErrProposalStructure
			}
		}
		if numTransforms == 0 || len(tBuf) != 0 {
			return sa, ErrProposalStructure
		}
		sa.Proposals = append(sa.Proposals, prop)
		isLastProposal := len(buf) == propLen
		if isLastProposal != (last == 0) {
			return sa, ErrProposalStructure
		}
		if !isLastProposal && last != 2 {
			return sa, ErrProposalStructure
		}
		buf = buf[propLen:]
	}
	if len(sa.Proposals) == 0 {
		return sa, ErrSATruncated
	}
	return sa, nil
}

// Policy defines the cryptographic security baseline applied to negotiation
// requests. The zero value is not usable; use DefaultPolicy.
type Policy struct {
	AllowedEncryption map[uint16]bool
	AllowedPRF        map[uint16]bool
	AllowedInteg      map[uint16]bool
	AllowedDH         map[uint16]bool
	AllowedESN        map[uint16]bool
	// MinAESKeyBits is the minimum key length accepted for AES-family
	// transforms when a key-length attribute is present.
	MinAESKeyBits uint16
}

// DefaultPolicy returns a modern baseline. Weak ciphers (DES/3DES/NULL),
// MD5/SHA1 integrity and PRFs, and small MODP groups are all excluded.
func DefaultPolicy() Policy {
	return Policy{
		AllowedEncryption: map[uint16]bool{
			ENCR_AES_CBC:            true,
			ENCR_AES_CTR:            true,
			ENCR_AES_CCM_ICV8:       true,
			ENCR_AES_CCM_ICV12:      true,
			ENCR_AES_CCM_ICV16:      true,
			ENCR_AES_GCM_ICV8:       true,
			ENCR_AES_GCM_ICV12:      true,
			ENCR_AES_GCM_ICV16:      true,
			ENCR_NULL_AUTH_AES_GMAC: true,
			ENCR_CAMELLIA_CBC:       true,
			ENCR_CAMELLIA_CTR:       true,
			ENCR_CHACHA20_POLY1305:  true,
		},
		AllowedPRF: map[uint16]bool{
			PRF_HMAC_SHA2_256: true,
			PRF_HMAC_SHA2_384: true,
			PRF_HMAC_SHA2_512: true,
			PRF_AES128_CMAC:   true,
		},
		AllowedInteg: map[uint16]bool{
			INTEG_HMAC_SHA2_256_128: true,
			INTEG_HMAC_SHA2_384_192: true,
			INTEG_HMAC_SHA2_512_256: true,
			INTEG_HMAC_AES_128_GMAC: true,
			INTEG_HMAC_AES_192_GMAC: true,
			INTEG_HMAC_AES_256_GMAC: true,
			INTEG_AES_CMAC_96:       true,
		},
		AllowedDH: map[uint16]bool{
			DH_MODP_2048:   true,
			DH_MODP_3072:   true,
			DH_MODP_4096:   true,
			DH_MODP_6144:   true,
			DH_MODP_8192:   true,
			DH_ECP_256:     true,
			DH_ECP_384:     true,
			DH_ECP_521:     true,
			DH_ECP_256_BP:  true,
			DH_ECP_384_BP:  true,
			DH_ECP_512_BP:  true,
			DH_CURVE_25519: true,
			DH_CURVE_448:   true,
		},
		AllowedESN: map[uint16]bool{
			ESNNoESN:       true,
			ESNExtendedESN: true,
			ESNNoESNOnly:   true,
		},
		MinAESKeyBits: 128,
	}
}

// combinedModeEncryption maps encryption transforms that provide their own
// authentication and therefore require INTEG_NONE (RFC 7296 3.3.2).
var combinedModeEncryption = map[uint16]bool{
	ENCR_AES_CCM_ICV8: true, ENCR_AES_CCM_ICV12: true, ENCR_AES_CCM_ICV16: true,
	ENCR_AES_GCM_ICV8: true, ENCR_AES_GCM_ICV12: true, ENCR_AES_GCM_ICV16: true,
	ENCR_NULL_AUTH_AES_GMAC: true, ENCR_CHACHA20_POLY1305: true,
}

func (p Policy) checkTransform(encrID uint16, tr Transform) error {
	switch tr.Type {
	case TransformEncryption:
		if !p.AllowedEncryption[tr.ID] {
			return ErrWeakTransform
		}
		if bits, ok := tr.KeyLength(); ok && bits < p.MinAESKeyBits {
			return ErrWeakTransform
		}
	case TransformPRF:
		if !p.AllowedPRF[tr.ID] {
			return ErrWeakTransform
		}
	case TransformInteg:
		// INTEG NONE is legal only with a combined-mode encryption transform.
		if tr.ID == INTEG_NONE {
			if !combinedModeEncryption[encrID] {
				return ErrWeakTransform
			}
			return nil
		}
		if !p.AllowedInteg[tr.ID] {
			return ErrWeakTransform
		}
	case TransformDH:
		if !p.AllowedDH[tr.ID] {
			return ErrWeakTransform
		}
	case TransformESN:
		if !p.AllowedESN[tr.ID] {
			return ErrBadESN
		}
	default:
		return ErrUnknownTransform
	}
	return nil
}

// CheckSA applies the baseline to every proposal and transform in the SA.
// A weak entry anywhere in the chain rejects the whole negotiation, so a
// peer cannot downgrade by burying a weak proposal behind stronger ones.
func (p Policy) CheckSA(sa SAPayload) error {
	if len(p.AllowedEncryption) == 0 {
		return ErrUnknownTransform
	}
	for _, prop := range sa.Proposals {
		if prop.ProtocolID != ProtocolIKE && prop.ProtocolID != ProtocolAH &&
			prop.ProtocolID != ProtocolESP {
			return ErrUnknownTransform
		}
		seen := map[byte]bool{}
		var encrID uint16
		hasEncr, hasPRF, hasInteg, hasDH := false, false, false, false
		for _, tr := range prop.Transforms {
			if seen[tr.Type] {
				return ErrDuplicateTransform
			}
			seen[tr.Type] = true
			if tr.Type == TransformEncryption {
				encrID = tr.ID
				hasEncr = true
			} else if tr.Type == TransformPRF {
				hasPRF = true
			} else if tr.Type == TransformInteg {
				hasInteg = true
			} else if tr.Type == TransformDH {
				hasDH = true
			}
		}
		if !hasEncr || !hasPRF || !hasInteg || !hasDH {
			return ErrMissingTransform
		}
		// Second pass now that the encryption transform is known, so an
		// INTEG NONE placed before ENCR still resolves the combined-mode rule.
		for _, tr := range prop.Transforms {
			if err := p.checkTransform(encrID, tr); err != nil {
				return err
			}
		}
	}
	return nil
}
