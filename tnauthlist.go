package stirshaken

import (
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"fmt"
	"math/big"
	"strings"
)

// OIDTNAuthList is the RFC 8226 id-pe-TNAuthList extension OID
// (1.3.6.1.5.5.7.1.26).
var OIDTNAuthList = asn1.ObjectIdentifier{1, 3, 6, 1, 5, 5, 7, 1, 26}

// TNAuthList extension tag numbers from the RFC 8226 TNEntry CHOICE.
const (
	tnEntryTagSPC   = 0 // spc   [0] ServiceProviderCode
	tnEntryTagRange = 1 // range [1] TelephoneNumberRange
	tnEntryTagTN    = 2 // one   [2] TelephoneNumber
)

// EntryKind identifies the TNEntry alternative.
type EntryKind int

const (
	// EntrySPC is a Service Provider Code entry ([0]).
	EntrySPC EntryKind = tnEntryTagSPC
	// EntryRange is a TelephoneNumberRange entry ([1]).
	EntryRange EntryKind = tnEntryTagRange
	// EntryTN is a single TelephoneNumber entry ([2]).
	EntryTN EntryKind = tnEntryTagTN
)

// TNEntry is one parsed TNAuthList entry.
type TNEntry struct {
	Kind EntryKind

	// SPC is the Service Provider Code for EntrySPC.
	SPC string
	// TN is the single authorized telephone number for EntryTN.
	TN string

	// Start is the range start telephone number for EntryRange.
	Start string
	// Count is the RFC 8226 range count (number of consecutive TNs from
	// Start, inclusive). Zero when the range was encoded with an explicit End.
	Count int64
	// End is the optional explicit range end (accepted from start/end style
	// encodings; MarshalTNAuthList derives Count from it).
	End string
}

// TNAuthList is the parsed RFC 8226 TNAuthorizationList.
type TNAuthList struct {
	Entries []TNEntry
	// DER is the original extension value bytes.
	DER []byte
}

// ParseTNAuthList decodes the DER-encoded TNAuthorizationList carried in an
// X.509 extension value (the content of the extnValue OCTET STRING).
//
// The decoder is a raw TLV walker so it accepts the RFC 8226 implicit-tag
// encoding ([0]/[1]/[2] with IA5/INTEGER contents), explicit wrapping, and
// the two range dialects (start+count per the final RFC 8226 ASN.1 module and
// start+end used by some profiles).
func ParseTNAuthList(extValue []byte) (*TNAuthList, error) {
	if len(extValue) == 0 {
		return nil, fmt.Errorf("%w: empty extension value", ErrTNAuthListMissing)
	}
	var outer asn1.RawValue
	rest, err := asn1.Unmarshal(extValue, &outer)
	if err != nil {
		return nil, fmt.Errorf("stirshaken: TNAuthList outer SEQUENCE: %w", err)
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("stirshaken: TNAuthList has trailing bytes after outer SEQUENCE")
	}
	if outer.Tag != asn1.TagSequence || !outer.IsCompound {
		return nil, fmt.Errorf("stirshaken: TNAuthList outer value must be a SEQUENCE, got tag %d", outer.Tag)
	}

	list := &TNAuthList{DER: append([]byte(nil), extValue...)}
	content := outer.Bytes
	for len(content) > 0 {
		var entryRV asn1.RawValue
		next, err := asn1.Unmarshal(content, &entryRV)
		if err != nil {
			return nil, fmt.Errorf("stirshaken: TNAuthList TNEntry: %w", err)
		}
		content = next
		entry, err := parseTNEntry(entryRV)
		if err != nil {
			return nil, err
		}
		list.Entries = append(list.Entries, entry)
	}
	if len(list.Entries) == 0 {
		return nil, fmt.Errorf("stirshaken: TNAuthList contains no entries")
	}
	return list, nil
}

func parseTNEntry(rv asn1.RawValue) (TNEntry, error) {
	switch rv.Tag {
	case tnEntryTagSPC:
		s, err := decodeTaggedIA5(rv)
		if err != nil {
			return TNEntry{}, fmt.Errorf("TNAuthList SPC entry: %w", err)
		}
		return TNEntry{Kind: EntrySPC, SPC: s}, nil
	case tnEntryTagTN:
		s, err := decodeTaggedIA5(rv)
		if err != nil {
			return TNEntry{}, fmt.Errorf("TNAuthList TN entry: %w", err)
		}
		return TNEntry{Kind: EntryTN, TN: s}, nil
	case tnEntryTagRange:
		return parseTNRange(rv)
	default:
		return TNEntry{}, fmt.Errorf("stirshaken: unsupported TNEntry choice tag %d", rv.Tag)
	}
}

// decodeTaggedIA5 decodes an IA5String carried directly as a context-tagged
// primitive (implicit tagging, e.g. 0x80/0x82) or wrapped in an explicit
// constructed context tag containing the universal IA5String TLV.
func decodeTaggedIA5(rv asn1.RawValue) (string, error) {
	if !rv.IsCompound {
		return string(rv.Bytes), nil
	}
	var inner asn1.RawValue
	if _, err := asn1.Unmarshal(rv.Bytes, &inner); err != nil {
		return "", fmt.Errorf("decoding wrapped IA5String: %w", err)
	}
	if inner.Tag == asn1.TagIA5String || inner.Tag == asn1.TagUTF8String {
		return string(inner.Bytes), nil
	}
	// Nested context tag (double wrapping): take its content.
	return string(inner.Bytes), nil
}

func parseTNRange(rv asn1.RawValue) (TNEntry, error) {
	entry := TNEntry{Kind: EntryRange}

	// rv is the [1] alternative. Under implicit tagging it is constructed with
	// the SEQUENCE contents directly; under explicit tagging it wraps a
	// universal SEQUENCE TLV.
	content := rv.Bytes
	if rv.IsCompound && len(content) > 0 {
		var first asn1.RawValue
		if rest, err := asn1.Unmarshal(content, &first); err == nil && first.Tag == asn1.TagSequence && len(rest) == 0 {
			content = first.Bytes
		}
	}

	var fields []asn1.RawValue
	for len(content) > 0 {
		var f asn1.RawValue
		next, err := asn1.Unmarshal(content, &f)
		if err != nil {
			return TNEntry{}, fmt.Errorf("TNAuthList TNRange field: %w", err)
		}
		fields = append(fields, f)
		content = next
	}

	for _, f := range fields {
		isUniversal := f.Class == asn1.ClassUniversal
		switch {
		case isUniversal && f.Tag == asn1.TagIA5String: // universal IA5String (RFC 8226 start)
			if entry.Start == "" {
				entry.Start = string(f.Bytes)
			} else if entry.End == "" {
				entry.End = string(f.Bytes)
			}
		case isUniversal && f.Tag == asn1.TagInteger:
			n := new(big.Int)
			if _, err := asn1.Unmarshal(f.FullBytes, &n); err != nil {
				return TNEntry{}, fmt.Errorf("TNAuthList range count INTEGER: %w", err)
			}
			entry.Count = n.Int64()
		case !isUniversal && f.Tag == tnEntryTagSPC: // context [0] inside range = start (start/end dialect)
			s, err := decodeTaggedIA5(f)
			if err != nil {
				return TNEntry{}, err
			}
			entry.Start = s
		case !isUniversal && f.Tag == tnEntryTagRange: // context [1] inside range = end (start/end dialect)
			s, err := decodeTaggedIA5(f)
			if err != nil {
				return TNEntry{}, err
			}
			entry.End = s
		case !isUniversal && f.Tag == tnEntryTagTN:
			s, err := decodeTaggedIA5(f)
			if err != nil {
				return TNEntry{}, err
			}
			if entry.Start == "" {
				entry.Start = s
			} else {
				entry.End = s
			}
		default:
			// Tolerate unknown future range fields but do not fail the whole
			// extension; coverage uses the fields understood above.
		}
	}
	if entry.Start == "" {
		return TNEntry{}, fmt.Errorf("TNAuthList TNRange has no start number")
	}
	return entry, nil
}

// TNAuthListFromCertificate extracts and parses the TNAuthList extension of
// cert. A missing extension is reported as ErrTNAuthListMissing.
func TNAuthListFromCertificate(cert *x509.Certificate) (*TNAuthList, error) {
	if cert == nil {
		return nil, fmt.Errorf("%w: nil certificate", ErrTNAuthListMissing)
	}
	for _, ext := range cert.Extensions {
		if ext.Id.Equal(OIDTNAuthList) {
			return ParseTNAuthList(ext.Value)
		}
	}
	for _, ext := range cert.ExtraExtensions {
		if ext.Id.Equal(OIDTNAuthList) {
			return ParseTNAuthList(ext.Value)
		}
	}
	return nil, ErrTNAuthListMissing
}

// CoversNumber reports whether any TNAuthList entry authorizes the normalized
// originating telephone number.
func (l *TNAuthList) CoversNumber(rawTN string) bool {
	if l == nil {
		return false
	}
	tn, err := NormalizeNumber(rawTN)
	if err != nil {
		return false
	}
	for _, e := range l.Entries {
		if e.Covers(tn) {
			return true
		}
	}
	return false
}

// Covers reports whether the already-normalized digit string tn is covered by
// this entry.
func (e TNEntry) Covers(normalizedTN string) bool {
	switch e.Kind {
	case EntryTN:
		listed, err := NormalizeNumber(e.TN)
		return err == nil && listed == normalizedTN
	case EntrySPC:
		// An SPC indirectly names all numbers assigned to that service
		// provider code. In this self-contained verifier the deterministic
		// local rule treats a numeric SPC as an authorized leading block
		// prefix of the E.164 orig.tn. Deployments with an external
		// SPC->number-block mapping can replace the TNAuthorizer.
		spc, err := NormalizeNumber(e.SPC)
		if err != nil {
			return strings.EqualFold(strings.TrimSpace(e.SPC), normalizedTN)
		}
		return len(normalizedTN) >= len(spc) && strings.HasPrefix(normalizedTN, spc)
	case EntryRange:
		return rangeCovers(e, normalizedTN)
	default:
		return false
	}
}

func rangeCovers(e TNEntry, tn string) bool {
	start, ok := parseRangeNumber(e.Start)
	if !ok {
		return false
	}
	candidate, ok := new(big.Int).SetString(tn, 10)
	if !ok {
		return false
	}

	var end *big.Int
	switch {
	case e.End != "":
		endNum, ok := parseRangeNumber(e.End)
		if !ok {
			return false
		}
		end = endNum
	case e.Count > 0:
		// RFC 8226 count is the number of telephone numbers in the range,
		// inclusive of start: [start, start+count-1].
		end = new(big.Int).Add(start, big.NewInt(e.Count-1))
	default:
		end = new(big.Int).Set(start)
	}
	return candidate.Cmp(start) >= 0 && candidate.Cmp(end) <= 0
}

// parseRangeNumber parses a range boundary that is either a pure digit string
// or a wildcard pattern ending in '*' (the wildcard prefix is used).
func parseRangeNumber(s string) (*big.Int, bool) {
	s = strings.TrimSpace(s)
	s = strings.TrimSuffix(s, "*")
	s = strings.TrimSuffix(s, "#")
	if s == "" {
		return nil, false
	}
	n, ok := new(big.Int).SetString(s, 10)
	return n, ok
}

// MarshalTNAuthList encodes a TNAuthList into the DER extension value defined
// by RFC 8226. Range entries are encoded with the final RFC 8226
// start(IA5String)+count(INTEGER) syntax; when Count is zero but End is set,
// the count is derived as end-start+1.
func MarshalTNAuthList(list *TNAuthList) ([]byte, error) {
	if list == nil || len(list.Entries) == 0 {
		return nil, fmt.Errorf("stirshaken: cannot marshal empty TNAuthList")
	}
	var entryDERs [][]byte
	for _, e := range list.Entries {
		der, err := marshalTNEntry(e)
		if err != nil {
			return nil, err
		}
		entryDERs = append(entryDERs, der)
	}
	var seqContent []byte
	for _, der := range entryDERs {
		seqContent = append(seqContent, der...)
	}
	outer := asn1.RawValue{Tag: asn1.TagSequence, IsCompound: true, Bytes: seqContent}
	return asn1.Marshal(outer)
}

func marshalTNEntry(e TNEntry) ([]byte, error) {
	switch e.Kind {
	case EntrySPC:
		if strings.TrimSpace(e.SPC) == "" {
			return nil, fmt.Errorf("stirshaken: SPC entry requires SPC value")
		}
		return asn1.Marshal(asn1.RawValue{
			Class: asn1.ClassContextSpecific, Tag: tnEntryTagSPC, IsCompound: false,
			Bytes: []byte(e.SPC),
		})
	case EntryTN:
		if strings.TrimSpace(e.TN) == "" {
			return nil, fmt.Errorf("stirshaken: TN entry requires TN value")
		}
		return asn1.Marshal(asn1.RawValue{
			Class: asn1.ClassContextSpecific, Tag: tnEntryTagTN, IsCompound: false,
			Bytes: []byte(e.TN),
		})
	case EntryRange:
		if strings.TrimSpace(e.Start) == "" {
			return nil, fmt.Errorf("stirshaken: range entry requires Start")
		}
		count := e.Count
		if count <= 0 && e.End != "" {
			startNum, ok := new(big.Int).SetString(strings.TrimSpace(e.Start), 10)
			if !ok {
				return nil, fmt.Errorf("stirshaken: invalid range start %q", e.Start)
			}
			endNum, ok := new(big.Int).SetString(strings.TrimSpace(e.End), 10)
			if !ok {
				return nil, fmt.Errorf("stirshaken: invalid range end %q", e.End)
			}
			count = new(big.Int).Sub(endNum, startNum).Int64() + 1
		}
		if count < 2 {
			return nil, fmt.Errorf("stirshaken: TNRange count must be >= 2, got %d", count)
		}
		// Build the range SEQUENCE content explicitly to guarantee the
		// universal IA5String tag (Go maps plain strings to UTF8String).
		startRV := asn1.RawValue{Tag: asn1.TagIA5String, IsCompound: false, Bytes: []byte(e.Start)}
		startBytes, err := asn1.Marshal(startRV)
		if err != nil {
			return nil, err
		}
		countBytes, err := asn1.Marshal(count)
		if err != nil {
			return nil, err
		}
		rangeContent := append(append([]byte{}, startBytes...), countBytes...)
		return asn1.Marshal(asn1.RawValue{
			Class: asn1.ClassContextSpecific, Tag: tnEntryTagRange, IsCompound: true,
			Bytes: rangeContent,
		})
	default:
		return nil, fmt.Errorf("stirshaken: unknown TNEntry kind %d", e.Kind)
	}
}

// TNAuthListExtension builds a non-critical pkix.Extension carrying the list
// for use in x509 certificate creation.
func TNAuthListExtension(list *TNAuthList) (pkix.Extension, error) {
	der, err := MarshalTNAuthList(list)
	if err != nil {
		return pkix.Extension{}, err
	}
	return pkix.Extension{Id: OIDTNAuthList, Critical: false, Value: der}, nil
}
