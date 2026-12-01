package bgpsec

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/sha1"
	"encoding/binary"
)

// BuildToBeSigned constructs the exact RFC 8205 Figure 8 octet sequence that
// a BGPsec speaker signs for one hop.
//
// Layout (all integers network byte order):
//
//	Target AS Number                         (4 octets)
//	Secure_Path segments [signer .. origin]  (6 octets each, wire order)
//	Algorithm Suite Identifier               (1 octet)
//	AFI                                      (2 octets)
//	SAFI                                     (1 octet)
//	NLRI Prefix Length in bits               (1 octet)
//	NLRI Prefix                              (ceil(bits/8) octets, trailing zero)
//
// The caller supplies the suffix of segments starting at the signing hop and
// ending at the origin (the verifier slices the parsed wire path accordingly).
func BuildToBeSigned(targetASN uint32, coveredSegments []SecureSegment, algoSuiteID uint8, prefix Prefix) []byte {
	out := make([]byte, 0, 4+6*len(coveredSegments)+1+2+1+1+prefix.EncodedLen())
	var u32buf [4]byte
	binary.BigEndian.PutUint32(u32buf[:], targetASN)
	out = append(out, u32buf[:]...)
	for _, seg := range coveredSegments {
		out = append(out, seg.Encode()...)
	}
	out = append(out, algoSuiteID)
	var u16buf [2]byte
	binary.BigEndian.PutUint16(u16buf[:], prefix.AFI)
	out = append(out, u16buf[:]...)
	out = append(out, prefix.SAFI)
	out = append(out, byte(prefix.Bits))
	out = append(out, prefix.addrBytes()...)
	return out
}

// SKIFromPublicKey computes the 20-octet Subject Key Identifier used in BGPsec
// Signature_Segments: SHA-1 over the DER-independent uncompressed P-256
// public point (0x04 || X || Y), matching the RPKI router certificate SKI
// extension method (RFC 6487 / RFC 8209).
func SKIFromPublicKey(pub *ecdsa.PublicKey) ([SKILength]byte, error) {
	var ski [SKILength]byte
	if pub == nil || pub.Curve == nil || pub.X == nil || pub.Y == nil {
		return ski, rejectf(CodeConfig, "cannot compute SKI from nil public key")
	}
	point := elliptic.Marshal(pub.Curve, pub.X, pub.Y)
	sum := sha1.Sum(point)
	copy(ski[:], sum[:])
	return ski, nil
}

// IsP256 reports whether the public key uses the RFC 8208 suite-1 curve.
func IsP256(pub *ecdsa.PublicKey) bool {
	if pub == nil || pub.Curve == nil {
		return false
	}
	if pub.Curve == elliptic.P256() {
		return true
	}
	return pub.Curve.Params() != nil && pub.Curve.Params().Name == "P-256" && pub.Curve.Params().BitSize == 256
}
