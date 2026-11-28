package rpki

import (
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"net/netip"
)

// ROA validation errors.
var (
	ErrROAContentType     = errors.New("rpki: signed object is not a ROA")
	ErrROAVersion         = errors.New("rpki: ROA version must be 0")
	ErrROAASID            = errors.New("rpki: ROA asID must be a non-negative 32-bit AS number")
	ErrROAPrefixEncoding  = errors.New("rpki: ROA prefix BIT STRING is not canonically encoded")
	ErrROAPrefixLength    = errors.New("rpki: ROA prefix length outside family bounds")
	ErrROAMaxLength       = errors.New("rpki: ROA maxLength must satisfy prefixLength <= maxLength <= familyMax")
	ErrROAUnauthorized    = errors.New("rpki: ROA prefix is not authorized by the EE certificate RFC 3779 extension")
	ErrEEUnauthorizedByCA = errors.New("rpki: EE certificate RFC 3779 authorization is not contained in the parent CA")
	ErrROAUnknownFamily   = errors.New("rpki: ROA uses an unknown address family")
)

type roaIPAddress struct {
	Address   asn1.BitString
	MaxLength asn1.RawValue `asn1:"optional,implicit,tag:0"`
}

type roaIPAddrFamily struct {
	AddressFamily []byte
	Addresses     []roaIPAddress
}

type routeOriginAttestation struct {
	Version      int `asn1:"implicit,tag:0"`
	ASID         *big.Int
	IPAddrBlocks []roaIPAddrFamily
}

// ROAPrefix is one validated ROA prefix entry.
type ROAPrefix struct {
	AFI          uint16
	Prefix       netip.Prefix
	MaxLength    int
	HasMaxLength bool
}

// ROA is the parsed Route Origin Attestation (RFC 9582, formerly RFC 6482).
type ROA struct {
	ASID     uint32
	Prefixes []ROAPrefix
	EE       *x509.Certificate
}

// VerifyROA validates a signed .roa object against the parent CA certificate
// and enforces the RFC 3779 containment chain:
//
//	ROA prefixes  ⊆  EE ipAddrBlocks  ⊆  parent CA ipAddrBlocks.
func (v *Validator) VerifyROA(signedROA []byte, parentCA *x509.Certificate) (*ROA, error) {
	obj, err := v.VerifySignedObject(signedROA, parentCA)
	if err != nil {
		return nil, err
	}
	if !obj.ContentType.Equal(oidROA) {
		return nil, ErrROAContentType
	}

	roa, prefixes, err := parseROA(obj.EContent)
	if err != nil {
		return nil, err
	}

	caBlocks, err := IPBlocksFromCertificate(parentCA)
	if err != nil {
		return nil, err
	}
	if err := verifyInheritance(obj.IPBlocks, caBlocks, prefixes); err != nil {
		return nil, err
	}

	roa.Prefixes = prefixes
	roa.EE = obj.EE
	return roa, nil
}

func parseROA(eContent []byte) (*ROA, []ROAPrefix, error) {
	if err := strictDERWalk(eContent); err != nil {
		return nil, nil, err
	}
	var raw routeOriginAttestation
	if rest, err := asn1.Unmarshal(eContent, &raw); err != nil {
		return nil, nil, err
	} else if len(rest) != 0 {
		return nil, nil, ErrNonDER
	}
	if raw.Version != 0 {
		return nil, nil, ErrROAVersion
	}
	if raw.ASID == nil || raw.ASID.Sign() < 0 || raw.ASID.Cmp(big.NewInt(0xFFFFFFFF)) > 0 {
		return nil, nil, ErrROAASID
	}
	asid := uint32(raw.ASID.Int64())

	prefixes := make([]ROAPrefix, 0)
	seenFamily := make(map[uint16]struct{})
	for _, fam := range raw.IPAddrBlocks {
		if len(fam.AddressFamily) != 2 || fam.AddressFamily[0] != 0x00 {
			return nil, nil, ErrROAUnknownFamily
		}
		afi := uint16(fam.AddressFamily[1])
		familyMax, err := familyBits(afi)
		if err != nil {
			return nil, nil, ErrROAUnknownFamily
		}
		if _, dup := seenFamily[afi]; dup {
			return nil, nil, errors.New("rpki: duplicate address family in ROA")
		}
		seenFamily[afi] = struct{}{}

		for _, entry := range fam.Addresses {
			prefix, err := decodeROAPrefix(afi, familyMax, entry)
			if err != nil {
				return nil, nil, err
			}
			prefixes = append(prefixes, prefix)
		}
	}

	return &ROA{ASID: asid}, prefixes, nil
}

func decodeROAPrefix(afi uint16, familyMax uint, entry roaIPAddress) (ROAPrefix, error) {
	bs := entry.Address
	if err := checkBitStringCanonical(bs); err != nil {
		return ROAPrefix{}, ErrROAPrefixEncoding
	}
	prefixLength := bs.BitLength
	if prefixLength < 0 || uint(prefixLength) > familyMax {
		return ROAPrefix{}, ErrROAPrefixLength
	}
	addrBytes, err := padToWidth(bs.Bytes, familyMax)
	if err != nil {
		return ROAPrefix{}, ErrROAPrefixEncoding
	}

	hasMax := entry.MaxLength.FullBytes != nil
	maxLength := prefixLength
	if hasMax {
		// Implicit [0] INTEGER: the context wrapper carries the integer
		// content bytes, re-wrapped as a universal INTEGER for parsing.
		var ml int
		intDER, err := asn1.Marshal(asn1.RawValue{Tag: tagInteger, Bytes: entry.MaxLength.Bytes})
		if err != nil {
			return ROAPrefix{}, ErrROAMaxLength
		}
		if rest, err := asn1.Unmarshal(intDER, &ml); err != nil || len(rest) != 0 {
			return ROAPrefix{}, ErrROAMaxLength
		}
		maxLength = ml
		if maxLength < prefixLength || uint(maxLength) > familyMax {
			return ROAPrefix{}, ErrROAMaxLength
		}
	}

	addr, ok := bytesToAddr(afi, addrBytes)
	if !ok {
		return ROAPrefix{}, ErrROAPrefixEncoding
	}
	prefix := netip.PrefixFrom(addr, prefixLength)
	if prefix.Masked().Addr() != addr {
		return ROAPrefix{}, ErrROAPrefixEncoding
	}
	return ROAPrefix{
		AFI:          afi,
		Prefix:       prefix.Masked(),
		MaxLength:    maxLength,
		HasMaxLength: hasMax,
	}, nil
}
func bytesToAddr(afi uint16, b []byte) (netip.Addr, bool) {
	switch afi {
	case AFIIPv4:
		if len(b) != 4 {
			return netip.Addr{}, false
		}
		return netip.AddrFrom4([4]byte(b)), true
	case AFIIPv6:
		if len(b) != 16 {
			return netip.Addr{}, false
		}
		var arr [16]byte
		copy(arr[:], b)
		return netip.AddrFrom16(arr), true
	default:
		return netip.Addr{}, false
	}
}

func verifyInheritance(eeBlocks, caBlocks map[uint16]*IPSet, prefixes []ROAPrefix) error {
	// EE authorization must be contained in the parent CA authorization for
	// every family present on the EE certificate.
	for afi, eeSet := range eeBlocks {
		caSet, ok := caBlocks[afi]
		if !ok || !eeSet.SubsetOf(caSet) {
			return ErrEEUnauthorizedByCA
		}
	}

	roaSets := make(map[uint16]*IPSet)
	for _, p := range prefixes {
		set := roaSets[p.AFI]
		if set == nil {
			set = NewIPSet(p.AFI)
			roaSets[p.AFI] = set
		}
		addrBytes := p.Prefix.Addr().AsSlice()
		if err := set.AddPrefix(addrBytes, p.Prefix.Bits()); err != nil {
			return err
		}
	}

	for afi, roaSet := range roaSets {
		eeSet, ok := eeBlocks[afi]
		if !ok || !roaSet.SubsetOf(eeSet) {
			return ErrROAUnauthorized
		}
	}
	return nil
}
