package bgpsec

import (
	"encoding/binary"
)

// BGP path attribute type codes.
const (
	AttrTypeOrigin      byte = 1
	AttrTypeASPath      byte = 2
	AttrTypeMPReachNLRI byte = 14
	AttrTypeBGPsecPath  byte = 33 // RFC 8205
)

// Path attribute flag bits (RFC 4271 §4.3).
const (
	AttrFlagOptional       byte = 0x80
	AttrFlagTransitive     byte = 0x40
	AttrFlagPartial        byte = 0x20
	AttrFlagExtendedLength byte = 0x10
)

// BGPsec Secure_Path Segment flags (RFC 8205 Figure 5).
const (
	// SegFlagConfedSegment is the MSB (0x80): the speaker is sending to a peer
	// inside the same AS confederation (corresponds to AS_CONFED_SEQUENCE).
	SegFlagConfedSegment byte = 0x80
)

// Algorithm suite identifiers (RFC 8208).
const (
	AlgoSuiteECDSAP256SHA256 uint8 = 1
)

const (
	SKILength        = 20 // SHA-1 SKI of the RPKI router certificate
	SecureSegmentLen = 6  // pCount(1) + Flags(1) + AS Number(4)
	maxSignatureLen  = 1024
)

// SecureSegment is one Secure_Path segment (RFC 8205 Figure 5).
// Wire order is pCount, Flags, AS Number (network byte order).
type SecureSegment struct {
	PCount uint8
	Flags  uint8
	ASN    uint32
}

// Encode serializes the segment to its canonical 6-octet wire form.
func (s SecureSegment) Encode() []byte {
	return EncodeSecureSegment(s)
}

// EncodeSecureSegment serializes a segment as pCount || Flags || ASN(4 BE).
func EncodeSecureSegment(s SecureSegment) []byte {
	b := make([]byte, SecureSegmentLen)
	b[0] = s.PCount
	b[1] = s.Flags
	binary.BigEndian.PutUint32(b[2:6], s.ASN)
	return b
}

// SignatureSegment is one Signature_Block entry (RFC 8205 Figure 7):
// SKI (fixed 20) || Signature Length (2 BE) || Signature (DER ECDSA).
type SignatureSegment struct {
	SKI       [SKILength]byte
	Signature []byte
}

// Encode serializes the Signature_Segment.
func (s SignatureSegment) Encode() []byte {
	out := make([]byte, 0, SKILength+2+len(s.Signature))
	out = append(out, s.SKI[:]...)
	var lenBuf [2]byte
	binary.BigEndian.PutUint16(lenBuf[:], uint16(len(s.Signature)))
	out = append(out, lenBuf[:]...)
	out = append(out, s.Signature...)
	return out
}

// SignatureBlock is one algorithm suite block (RFC 8205 Figure 6):
// Block Length (2, total including the length field) || Algo ID (1) ||
// Sequence of Signature_Segment.
type SignatureBlock struct {
	AlgoID   uint8
	Segments []SignatureSegment
}

// Encode serializes the Signature_Block with its self-inclusive Length field.
func (b SignatureBlock) Encode() []byte {
	var segBytes []byte
	for _, seg := range b.Segments {
		segBytes = append(segBytes, seg.Encode()...)
	}
	blockLen := 2 + 1 + len(segBytes) // length field + algo id + segments
	out := make([]byte, 0, blockLen)
	var lenBuf [2]byte
	binary.BigEndian.PutUint16(lenBuf[:], uint16(blockLen))
	out = append(out, lenBuf[:]...)
	out = append(out, b.AlgoID)
	out = append(out, segBytes...)
	return out
}

// BGPsecPath is the decoded BGPsec_Path attribute value.
type BGPsecPath struct {
	Segments []SecureSegment
	Blocks   []SignatureBlock
	// Raw is the original attribute value bytes (kept for audit/re-encoding).
	Raw []byte
}

// Encode serializes the full BGPsec_Path attribute value:
// Secure_Path (Length(2, self-inclusive) || segments) followed by one or
// more Signature_Blocks.
func (p *BGPsecPath) Encode() []byte {
	var segBytes []byte
	for _, seg := range p.Segments {
		segBytes = append(segBytes, seg.Encode()...)
	}
	spLen := 2 + len(segBytes) // Secure_Path Length includes its own 2 octets
	out := make([]byte, 0, spLen)
	var lenBuf [2]byte
	binary.BigEndian.PutUint16(lenBuf[:], uint16(spLen))
	out = append(out, lenBuf[:]...)
	out = append(out, segBytes...)
	for _, block := range p.Blocks {
		out = append(out, block.Encode()...)
	}
	return out
}

// ParseBGPsecPath strictly decodes a BGPsec_Path attribute value and enforces
// the RFC 8205 structural invariants, including one Signature_Segment per
// Secure_Path segment in every Signature_Block.
func ParseBGPsecPath(value []byte) (*BGPsecPath, error) {
	p := &BGPsecPath{Raw: append([]byte(nil), value...)}
	if len(value) < 2 {
		return nil, rejectf(CodeMalformedBGPsec, "BGPsec_Path value too short for Secure_Path Length")
	}
	spLen := int(binary.BigEndian.Uint16(value[0:2]))
	// Secure_Path Length counts the entire Secure_Path including the 2 length
	// octets and equals 2 + 6*N (RFC 8205 Figure 4).
	if spLen < 2+SecureSegmentLen || spLen > len(value) {
		return nil, rejectf(CodeMalformedBGPsec, "Secure_Path Length %d out of range (value %d bytes)", spLen, len(value))
	}
	segRegion := value[2:spLen]
	if len(segRegion)%SecureSegmentLen != 0 {
		return nil, rejectf(CodeMalformedBGPsec, "Secure_Path segment region %d bytes is not a multiple of %d", len(segRegion), SecureSegmentLen)
	}
	nSeg := len(segRegion) / SecureSegmentLen
	p.Segments = make([]SecureSegment, nSeg)
	for i := 0; i < nSeg; i++ {
		b := segRegion[i*SecureSegmentLen : (i+1)*SecureSegmentLen]
		p.Segments[i] = SecureSegment{
			PCount: b[0],
			Flags:  b[1],
			ASN:    binary.BigEndian.Uint32(b[2:6]),
		}
	}

	pos := spLen
	for pos < len(value) {
		if len(value)-pos < 3 {
			return nil, rejectf(CodeMalformedBGPsec, "truncated Signature_Block header at offset %d", pos)
		}
		blockLen := int(binary.BigEndian.Uint16(value[pos : pos+2]))
		if blockLen < 2+1 {
			return nil, rejectf(CodeMalformedBGPsec, "Signature_Block Length %d too small", blockLen)
		}
		if pos+blockLen > len(value) {
			return nil, rejectf(CodeMalformedBGPsec, "Signature_Block Length %d overruns attribute value at offset %d", blockLen, pos)
		}
		blockBytes := value[pos : pos+blockLen]
		algoID := blockBytes[2]
		segRegionBytes := blockBytes[3:] // after Length(2) and Algo ID(1)
		block := SignatureBlock{AlgoID: algoID}
		sp := 0
		for sp < len(segRegionBytes) {
			if len(segRegionBytes)-sp < SKILength+2 {
				return nil, rejectf(CodeMalformedBGPsec, "truncated Signature_Segment header in block at offset %d", pos)
			}
			var ski [SKILength]byte
			copy(ski[:], segRegionBytes[sp:sp+SKILength])
			sigLen := int(binary.BigEndian.Uint16(segRegionBytes[sp+SKILength : sp+SKILength+2]))
			sp += SKILength + 2
			if sigLen > maxSignatureLen {
				return nil, rejectf(CodeMalformedBGPsec, "signature length %d exceeds sanity limit %d", sigLen, maxSignatureLen)
			}
			if sp+sigLen > len(segRegionBytes) {
				return nil, rejectf(CodeMalformedBGPsec, "Signature length %d overruns block", sigLen)
			}
			sig := append([]byte(nil), segRegionBytes[sp:sp+sigLen]...)
			sp += sigLen
			block.Segments = append(block.Segments, SignatureSegment{SKI: ski, Signature: sig})
		}
		if sp != len(segRegionBytes) {
			return nil, rejectf(CodeMalformedBGPsec, "Signature_Block consumed %d of %d segment bytes", sp, len(segRegionBytes))
		}
		if len(block.Segments) != nSeg {
			return nil, rejectHopf(CodeCountMismatch, -1,
				"Signature_Block (algo %d) has %d Signature_Segments but Secure_Path has %d segments",
				algoID, len(block.Segments), nSeg)
		}
		p.Blocks = append(p.Blocks, block)
		pos += blockLen
	}
	if len(p.Blocks) == 0 {
		return nil, rejectf(CodeMalformedBGPsec, "BGPsec_Path carries no Signature_Block")
	}
	if len(p.Blocks) > 2 {
		return nil, rejectf(CodeMalformedBGPsec, "BGPsec_Path carries %d Signature_Blocks; RFC 8205 allows one or two", len(p.Blocks))
	}
	return p, nil
}
