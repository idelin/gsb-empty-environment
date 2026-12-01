package bgpsec

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"net"
)

// GenerateP256Key generates an ECDSA P-256 key suitable for BGPsec suite 1.
func GenerateP256Key() (*ecdsa.PrivateKey, error) {
	return ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
}

// ChainHop describes one signed Secure_Path hop in wire order: index 0 is the
// immediate sender (the peer the daemon receives from) and the last hop is
// the route origin.
type ChainHop struct {
	ASN    uint32
	PCount uint8 // zero defaults to 1
	Flags  uint8
	Key    *ecdsa.PrivateKey
}

func (h ChainHop) pcount() uint8 {
	if h.PCount == 0 {
		return 1
	}
	return h.PCount
}

// BuildConfig configures BuildBGPsecUpdate.
type BuildConfig struct {
	// LocalASN is the receiving daemon AS; it is the Target AS for hop 0.
	LocalASN uint32
	// Prefix is the single NLRI covered by every signature.
	Prefix Prefix
	// Chain is the secured path in wire order (immediate sender first, origin last).
	Chain []ChainHop
	// AlgoID defaults to AlgoSuiteECDSAP256SHA256 (1).
	AlgoID uint8
	// NextHop is the MP_REACH next-hop address (IPv4 4B / IPv6 16B). If nil,
	// a documentation address is used.
	NextHop net.IP
	// UseMPReach forces the prefix into MP_REACH_NLRI even for IPv4. IPv6
	// always uses MP_REACH_NLRI.
	UseMPReach bool
	// Withdrawn prefixes are encoded in the Withdrawn Routes field.
	Withdrawn []Prefix
}

// BuildBGPsecUpdate constructs a fully signed, wire-valid BGPsec UPDATE using
// the same RFC 8205 to_be_signed construction as the verifier. It simulates the
// per-hop signing chronology: each hop signs the Target AS of its downstream
// peer plus the suffix of segments from itself to the origin.
func BuildBGPsecUpdate(cfg BuildConfig) ([]byte, error) {
	if len(cfg.Chain) == 0 {
		return nil, rejectf(CodeConfig, "BuildConfig.Chain must contain at least one hop")
	}
	algo := cfg.AlgoID
	if algo == 0 {
		algo = AlgoSuiteECDSAP256SHA256
	}

	segments := make([]SecureSegment, len(cfg.Chain))
	for i, hop := range cfg.Chain {
		segments[i] = SecureSegment{PCount: hop.pcount(), Flags: hop.Flags, ASN: hop.ASN}
	}

	sigSegments := make([]SignatureSegment, len(cfg.Chain))
	for i, hop := range cfg.Chain {
		if hop.Key == nil {
			return nil, rejectf(CodeConfig, "chain hop %d (AS %d) has no signing key", i, hop.ASN)
		}
		targetASN := cfg.LocalASN
		if i > 0 {
			targetASN = cfg.Chain[i-1].ASN
		}
		tbs := BuildToBeSigned(targetASN, segments[i:], algo, cfg.Prefix)
		digest := sha256.Sum256(tbs)
		derSig, err := ecdsa.SignASN1(rand.Reader, hop.Key, digest[:])
		if err != nil {
			return nil, err
		}
		ski, err := SKIFromPublicKey(&hop.Key.PublicKey)
		if err != nil {
			return nil, err
		}
		sigSegments[i] = SignatureSegment{SKI: ski, Signature: derSig}
	}

	bp := &BGPsecPath{
		Segments: segments,
		Blocks:   []SignatureBlock{{AlgoID: algo, Segments: sigSegments}},
	}
	bgpsecValue := bp.Encode()

	var attrs []byte
	// ORIGIN = IGP (well-known mandatory, flags 0x40).
	attrs = append(attrs, EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})...)

	var nlri []byte
	if cfg.UseMPReach || cfg.Prefix.AFI == AFIIPv6 {
		mpValue := EncodeMPReach(cfg.Prefix.AFI, cfg.Prefix.SAFI, cfg.NextHop, []Prefix{cfg.Prefix})
		attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeMPReachNLRI, mpValue)...)
	} else {
		nlri = cfg.Prefix.Encoding()
	}
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, bgpsecValue)...)

	return BuildUpdateMessage(encodePrefixes(cfg.Withdrawn), attrs, nlri), nil
}

// PlainUpdateConfig builds an unsigned legacy UPDATE (used for downgrade and
// mixing tests).
type PlainUpdateConfig struct {
	Withdrawn  []Prefix
	Prefix     Prefix
	ASNs       []uint32
	ASPathType byte // defaults to AS_SEQUENCE (2)
	UseMPReach bool
	NextHop    net.IP
	// ExtraAttrs are appended after the standard attributes (raw encoded TLVs).
	ExtraAttrs []byte
}

// BuildPlainUpdate constructs a conventional AS_PATH UPDATE with no BGPsec.
func BuildPlainUpdate(cfg PlainUpdateConfig) ([]byte, error) {
	var attrs []byte
	attrs = append(attrs, EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})...)
	if len(cfg.ASNs) > 0 {
		segType := cfg.ASPathType
		if segType == 0 {
			segType = 2 // AS_SEQUENCE
		}
		asPathValue := EncodeASPathValue(cfg.ASNs, segType)
		attrs = append(attrs, EncodePathAttr(AttrFlagTransitive, AttrTypeASPath, asPathValue)...)
	}
	var nlri []byte
	if cfg.UseMPReach || cfg.Prefix.AFI == AFIIPv6 {
		mpValue := EncodeMPReach(cfg.Prefix.AFI, cfg.Prefix.SAFI, cfg.NextHop, []Prefix{cfg.Prefix})
		attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeMPReachNLRI, mpValue)...)
	} else if cfg.Prefix.Bits > 0 {
		nlri = cfg.Prefix.Encoding()
	}
	attrs = append(attrs, cfg.ExtraAttrs...)
	return BuildUpdateMessage(encodePrefixes(cfg.Withdrawn), attrs, nlri), nil
}

// EncodePathAttr encodes one BGP path attribute TLV, using the extended
// (2-octet) length form automatically when the value exceeds 255 octets.
func EncodePathAttr(flags byte, typeCode byte, value []byte) []byte {
	out := []byte{flags, typeCode}
	if len(value) > 0xFF {
		out[0] |= AttrFlagExtendedLength
		out = append(out, byte(len(value)>>8), byte(len(value)))
	} else {
		out = append(out, byte(len(value)))
	}
	return append(out, value...)
}

// EncodeASPathValue encodes an AS_PATH value containing one segment of the
// given type with 4-octet ASNs.
func EncodeASPathValue(asns []uint32, segType byte) []byte {
	out := []byte{segType, byte(len(asns))}
	var buf [4]byte
	for _, asn := range asns {
		binary.BigEndian.PutUint32(buf[:], asn)
		out = append(out, buf[:]...)
	}
	return out
}

// BuildUpdateMessage assembles a complete BGP UPDATE message from encoded
// Withdrawn Routes, Path Attributes and legacy NLRI bytes.
func BuildUpdateMessage(withdrawnBytes, attrBytes, nlriBytes []byte) []byte {
	total := bgpHeaderLen + 2 + len(withdrawnBytes) + 2 + len(attrBytes) + len(nlriBytes)
	msg := make([]byte, total)
	for i := 0; i < bgpMarkerLen; i++ {
		msg[i] = 0xFF
	}
	binary.BigEndian.PutUint16(msg[16:18], uint16(total))
	msg[18] = bgpTypeUpdate
	binary.BigEndian.PutUint16(msg[19:21], uint16(len(withdrawnBytes)))
	off := 21
	copy(msg[off:], withdrawnBytes)
	off += len(withdrawnBytes)
	binary.BigEndian.PutUint16(msg[off:off+2], uint16(len(attrBytes)))
	off += 2
	copy(msg[off:], attrBytes)
	off += len(attrBytes)
	copy(msg[off:], nlriBytes)
	return msg
}
