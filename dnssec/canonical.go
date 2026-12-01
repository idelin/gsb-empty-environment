package dnssec

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"sort"
)

// SignedOwner reconstructs the canonical owner name covered by an RRSIG.
// For an exact RRset it returns the RRSIG owner. For a wildcard-expanded
// RRset it uses RFC 4034 Labels to rebuild the original "*" owner.
func SignedOwner(rrsigOwner []byte, labels uint8) ([]byte, bool, error) {
	owner := CanonicalNameWire(rrsigOwner)
	ownerLabels, err := SplitNameWire(owner)
	if err != nil {
		return nil, false, fmt.Errorf("%w: RRSIG owner: %v", ErrLabels, err)
	}
	ownerLabelCount := len(ownerLabels)
	if int(labels) == ownerLabelCount {
		return owner, false, nil
	}
	if int(labels) == ownerLabelCount-1 && ownerLabelCount >= 1 {
		suffixLabels := ownerLabels[ownerLabelCount-int(labels):]
		suffix := labelsToWire(suffixLabels)
		wildcard, err := PrependLabel([]byte{'*'}, suffix)
		if err != nil {
			return nil, true, fmt.Errorf("%w: %v", ErrLabels, err)
		}
		return wildcard, true, nil
	}
	return nil, false, fmt.Errorf("%w: Labels=%d but owner has %d labels", ErrLabels, labels, ownerLabelCount)
}

func labelsToWire(labels [][]byte) []byte {
	var wire []byte
	for _, label := range labels {
		wire = append(wire, byte(len(label)))
		wire = append(wire, label...)
	}
	return append(wire, 0)
}

// CanonicalRData returns the RFC 4034 canonical RDATA: domain names are expanded
// from compression and lower-cased; all other fields remain in wire order.
func CanonicalRData(m *Message, rr *RR) ([]byte, error) {
	if rr == nil {
		return nil, fmt.Errorf("%w: nil RR", ErrMalformedMessage)
	}
	base, baseOffset := rdataBase(m, rr)
	rd := rr.RData

	switch rr.Type {
	case TypeNS, TypeCNAME, TypePTR:
		name, _, err := canonicalNameAt(base, baseOffset, rd, 0)
		if err != nil {
			return nil, err
		}
		return name, nil
	case TypeSOA:
		mname, firstEnd, err := ParseName(base, baseOffset)
		if err != nil {
			return nil, fmt.Errorf("SOA MNAME: %w", err)
		}
		rnameStart := firstEnd
		rname, secondEnd, err := ParseName(base, rnameStart)
		if err != nil {
			return nil, fmt.Errorf("SOA RNAME: %w", err)
		}
		fixedStart := secondEnd - baseOffset
		if fixedStart+20 != len(rd) {
			return nil, fmt.Errorf("%w: SOA fixed fields length", ErrMalformedMessage)
		}
		out := make([]byte, 0, len(rd))
		out = append(out, CanonicalNameWire(mname)...)
		out = append(out, CanonicalNameWire(rname)...)
		out = append(out, rd[fixedStart:]...)
		return out, nil
	case TypeMX:
		if len(rd) < 2 {
			return nil, fmt.Errorf("%w: MX RDATA too short", ErrTruncated)
		}
		name, _, err := canonicalNameAt(base, baseOffset+2, rd, 2)
		if err != nil {
			return nil, err
		}
		return append(append([]byte(nil), rd[:2]...), name...), nil
	case TypeSRV:
		if len(rd) < 6 {
			return nil, fmt.Errorf("%w: SRV RDATA too short", ErrTruncated)
		}
		name, _, err := canonicalNameAt(base, baseOffset+6, rd, 6)
		if err != nil {
			return nil, err
		}
		return append(append([]byte(nil), rd[:6]...), name...), nil
	case TypeRRSIG:
		if len(rd) < 18 {
			return nil, fmt.Errorf("%w: RRSIG RDATA too short", ErrTruncated)
		}
		signer, nameEndAbsolute, err := ParseName(base, baseOffset+18)
		if err != nil {
			return nil, fmt.Errorf("RRSIG signer: %w", err)
		}
		signatureStart := nameEndAbsolute - baseOffset
		if signatureStart > len(rd) {
			return nil, fmt.Errorf("%w: RRSIG signature boundary", ErrTruncated)
		}
		out := make([]byte, 0, len(rd))
		out = append(out, rd[:18]...)
		out = append(out, CanonicalNameWire(signer)...)
		out = append(out, rd[signatureStart:]...)
		return out, nil
	case TypeNSEC:
		next, nameEnd, err := ParseName(base, baseOffset)
		if err != nil {
			return nil, fmt.Errorf("NSEC next name: %w", err)
		}
		bitmapStart := nameEnd - baseOffset
		if bitmapStart > len(rd) {
			return nil, fmt.Errorf("%w: NSEC bitmap boundary", ErrTruncated)
		}
		out := append([]byte(nil), CanonicalNameWire(next)...)
		out = append(out, rd[bitmapStart:]...)
		return out, nil
	default:
		return append([]byte(nil), rd...), nil
	}
}

func canonicalNameAt(base []byte, absoluteOffset int, rd []byte, relativeOffset int) ([]byte, int, error) {
	raw, endAbsolute, err := ParseName(base, absoluteOffset)
	if err != nil {
		return nil, 0, err
	}
	endRelative := endAbsolute - (absoluteOffset - relativeOffset)
	if endRelative < relativeOffset || endRelative > len(rd) {
		return nil, 0, fmt.Errorf("%w: canonical name boundary", ErrTruncated)
	}
	return CanonicalNameWire(raw), endRelative, nil
}

func rdataBase(m *Message, rr *RR) ([]byte, int) {
	if m != nil && rr.RDataOffset >= 0 && rr.RDataOffset+len(rr.RData) <= len(m.Data) &&
		bytes.Equal(m.Data[rr.RDataOffset:rr.RDataOffset+len(rr.RData)], rr.RData) {
		return m.Data, rr.RDataOffset
	}
	return rr.RData, 0
}

// CanonicalRRWire serializes one RR in canonical signature form. TTL is supplied
// by the caller; DNSSEC validation uses RRSIG Original TTL in the signed data.
func CanonicalRRWire(m *Message, rr *RR, ownerOverride []byte, ttl uint32) ([]byte, error) {
	rdata, err := CanonicalRData(m, rr)
	if err != nil {
		return nil, err
	}
	owner := rr.NameWire
	if ownerOverride != nil {
		owner = ownerOverride
	}
	if len(rdata) > 0xffff {
		return nil, fmt.Errorf("%w: canonical RDATA too long", ErrMalformedMessage)
	}
	out := make([]byte, 0, len(owner)+10+len(rdata))
	out = append(out, owner...)
	header := make([]byte, 10)
	binary.BigEndian.PutUint16(header[0:2], rr.Type)
	binary.BigEndian.PutUint16(header[2:4], rr.Class)
	binary.BigEndian.PutUint32(header[4:8], ttl)
	binary.BigEndian.PutUint16(header[8:10], uint16(len(rdata)))
	out = append(out, header...)
	out = append(out, rdata...)
	return out, nil
}

type canonicalRRItem struct {
	rr    *RR
	rdata []byte
	wire  []byte
}

// BuildSignatureInput reconstructs the exact bytes signed by an RRSIG:
// canonical RRSIG RDATA without signature followed by the canonically sorted RRset.
func BuildSignatureInput(m *Message, rrsigRR *RR, sig *RRSIG, rrset []*RR) ([]byte, []byte, bool, error) {
	if sig == nil || rrsigRR == nil {
		return nil, nil, false, fmt.Errorf("%w: missing RRSIG", ErrMalformedMessage)
	}
	if len(rrset) == 0 {
		return nil, nil, false, fmt.Errorf("%w: empty RRset", ErrMalformedMessage)
	}
	signedOwner, wildcard, err := SignedOwner(rrsigRR.NameWire, sig.Labels)
	if err != nil {
		return nil, nil, false, err
	}

	items := make([]canonicalRRItem, 0, len(rrset))
	for _, rr := range rrset {
		if rr == nil {
			return nil, nil, false, fmt.Errorf("%w: nil RR in RRset", ErrMalformedMessage)
		}
		if rr.Type != sig.TypeCovered {
			return nil, nil, false, fmt.Errorf("%w: RRSIG covers %d but RR has type %d", ErrKeyMismatch, sig.TypeCovered, rr.Type)
		}
		if rr.Class != rrsigRR.Class {
			return nil, nil, false, fmt.Errorf("%w: RRSIG class %d differs from RR class %d", ErrKeyMismatch, rrsigRR.Class, rr.Class)
		}
		rdata, err := CanonicalRData(m, rr)
		if err != nil {
			return nil, nil, false, err
		}
		wire, err := CanonicalRRWire(m, rr, signedOwner, sig.OriginalTTL)
		if err != nil {
			return nil, nil, false, err
		}
		items = append(items, canonicalRRItem{rr: rr, rdata: rdata, wire: wire})
	}

	sort.SliceStable(items, func(i, j int) bool {
		if comparison := bytes.Compare(items[i].rdata, items[j].rdata); comparison != 0 {
			return comparison < 0
		}
		return bytes.Compare(items[i].wire, items[j].wire) < 0
	})

	prefix := make([]byte, 0, 18+len(sig.SignerWire))
	fixed := make([]byte, 18)
	binary.BigEndian.PutUint16(fixed[0:2], sig.TypeCovered)
	fixed[2] = sig.Algorithm
	fixed[3] = sig.Labels
	binary.BigEndian.PutUint32(fixed[4:8], sig.OriginalTTL)
	binary.BigEndian.PutUint32(fixed[8:12], sig.Expiration)
	binary.BigEndian.PutUint32(fixed[12:16], sig.Inception)
	binary.BigEndian.PutUint16(fixed[16:18], sig.KeyTag)
	prefix = append(prefix, fixed...)
	prefix = append(prefix, sig.SignerWire...)

	input := append([]byte(nil), prefix...)
	for _, item := range items {
		input = append(input, item.wire...)
	}
	return input, signedOwner, wildcard, nil
}

// CheckOriginalTTL enforces the RFC 4034/4035 Original TTL sanity rule.
// Strict mode requires every received RR TTL to equal Original TTL. In
// cache-tolerant mode a decremented TTL is accepted only when it is not larger.
func CheckOriginalTTL(sig *RRSIG, rrset []*RR, strict bool) error {
	if sig == nil {
		return fmt.Errorf("%w: nil RRSIG", ErrTTL)
	}
	for _, rr := range rrset {
		if rr == nil {
			return fmt.Errorf("%w: nil RR", ErrTTL)
		}
		if strict && rr.TTL != sig.OriginalTTL {
			return fmt.Errorf("%w: RR %s TTL %d != Original TTL %d", ErrTTL, rr.Name, rr.TTL, sig.OriginalTTL)
		}
		if !strict && rr.TTL > sig.OriginalTTL {
			return fmt.Errorf("%w: received TTL %d > Original TTL %d", ErrTTL, rr.TTL, sig.OriginalTTL)
		}
	}
	return nil
}
