// Package bgpsec implements a dependency-free BGP-4 UPDATE message parser and
// an RPKI Route Origin Authorization (ROA) validation engine.
//
// The parser follows RFC 4271 section 4.3 together with the revised error
// handling rules of RFC 7606, supports 4-octet AS numbers per RFC 6793 and
// multi-protocol (IPv4/IPv6) NLRI per RFC 4760. The ROA engine implements the
// Route Origin Validation procedure of RFC 6811 using an in-memory prefix
// trie that is safe for concurrent reads during hot table updates.
package bgpsec

import "net/netip"

// ASN width selectors for AS_PATH / AGGREGATOR decoding.
const (
	// ASNWidth2 forces 2-octet AS numbers (RFC 4271 legacy behavior).
	ASNWidth2 = 2
	// ASNWidth4 forces 4-octet AS numbers (RFC 6793).
	ASNWidth4 = 4
	// ASNWidthAuto selects the width from the UPDATE contents: an AS4_PATH
	// attribute implies a 2-octet AS_PATH, otherwise a 4-octet AS_PATH is
	// assumed (the common modern default after capability negotiation).
	ASNWidthAuto = 0
)

// Update is the decoded representation of a BGP-4 UPDATE message.
type Update struct {
	WithdrawnRoutes []netip.Prefix
	Attributes      *PathAttributes
	NLRI            []netip.Prefix

	// ASNWidth is the width ultimately used to decode AS_PATH / AGGREGATOR.
	ASNWidth int
	// EffectiveASPath is the 4-octet AS path after RFC 6793 AS4_PATH merging.
	EffectiveASPath []ASSegment
	// OriginAS is the final Origin AS extracted from the effective path.
	OriginAS uint32
	// HasOriginAS is false when no single origin can be determined (empty
	// path or an AS_SET at the path tail).
	HasOriginAS bool
	// ContainsASSet reports whether any segment of the effective path is an
	// AS_SET, which can hide forged path splices.
	ContainsASSet bool

	notices []Notice
}

// Notices returns non-fatal handling notes accumulated while parsing.
func (u *Update) Notices() []Notice {
	copied := make([]Notice, len(u.notices))
	copy(copied, u.notices)
	return copied
}

// parseConfig holds parser options.
type parseConfig struct {
	asnWidth     int
	localASN     uint32
	detectLoop   bool
	rejectASSet  bool
	relaxedFlags bool
}

// ParseOption customizes UPDATE parsing.
type ParseOption func(*parseConfig)

// WithASNWidth sets the AS_PATH / AGGREGATOR AS number width.
func WithASNWidth(width int) ParseOption {
	return func(c *parseConfig) { c.asnWidth = width }
}

// WithLocalASN enables local-AS loop detection against the given AS number.
func WithLocalASN(localASN uint32) ParseOption {
	return func(c *parseConfig) {
		c.localASN = localASN
		c.detectLoop = true
	}
}

// RejectASSet blocks any UPDATE whose effective AS path contains an AS_SET
// segment, preventing forged path splice injection.
func RejectASSet() ParseOption {
	return func(c *parseConfig) { c.rejectASSet = true }
}

// RelaxedFlagChecks downgrades attribute Optional/Transitive/Partial flag
// mismatches from hard errors to notices. All length and structural checks
// remain strict.
func RelaxedFlagChecks() ParseOption {
	return func(c *parseConfig) { c.relaxedFlags = true }
}

// ParseUpdate parses one complete BGP-4 UPDATE message. It validates the
// 19..4096 octet framing, the all-0xFF marker, the Type=2 code and full
// payload-length conservation before decoding any path attribute.
func ParseUpdate(data []byte, options ...ParseOption) (*Update, error) {
	cfg := &parseConfig{asnWidth: ASNWidthAuto}
	for _, option := range options {
		option(cfg)
	}

	// ---- Fixed 19-octet common header (RFC 4271 section 4.1). ----
	if len(data) < 19 {
		return nil, ErrTruncatedMessage
	}
	for i := 0; i < 16; i++ {
		if data[i] != 0xFF {
			return nil, ErrBadMarker
		}
	}
	declaredLen := int(be16(data[16:18]))
	if declaredLen < 19 || declaredLen > 4096 {
		return nil, ErrBadLength
	}
	if len(data) != declaredLen {
		return nil, ErrLengthMismatch
	}
	if data[18] != 2 {
		return nil, ErrBadType
	}

	body := data[19:]
	update := &Update{}
	pos := 0

	// ---- Withdrawn Routes Length + Withdrawn Routes. ----
	if len(body) < 2 {
		return nil, ErrTruncatedMessage
	}
	withdrawnLen := int(be16(body[0:2]))
	pos = 2
	if pos+withdrawnLen > len(body) {
		return nil, ErrAttributeOverflow
	}
	withdrawn, consumed, err := decodePrefixList(body[pos:pos+withdrawnLen], false)
	if err != nil {
		return nil, err
	}
	if consumed != withdrawnLen {
		return nil, ErrLengthMismatch
	}
	update.WithdrawnRoutes = withdrawn
	pos += withdrawnLen

	// ---- Total Path Attribute Length + Path Attributes. ----
	if pos+2 > len(body) {
		return nil, ErrTruncatedMessage
	}
	totalAttrLen := int(be16(body[pos : pos+2]))
	pos += 2
	if totalAttrLen < 0 || pos+totalAttrLen > len(body) {
		return nil, ErrAttributeOverflow
	}
	attrArea := body[pos : pos+totalAttrLen]
	pos += totalAttrLen

	// Need an attribute area probe for AS4_PATH to settle the ASN width;
	// parseAttributes uses cfg, so resolve the width first.
	width := cfg.asnWidth
	if width == ASNWidthAuto {
		width = autoASNWidth(attrArea)
		update.notices = append(update.notices, Notice{Code: "asn-width-auto",
			Msg: "ASN width auto-selected"})
	}
	update.ASNWidth = width
	cfg.asnWidth = width

	attrs, attrNotices, err := parseAttributes(attrArea, cfg)
	if err != nil {
		return nil, err
	}
	update.notices = append(update.notices, attrNotices...)
	update.Attributes = attrs

	// ---- Remaining octets are IPv4 unicast NLRI. ----
	nlri, nlriConsumed, err := decodePrefixList(body[pos:], false)
	if err != nil {
		return nil, err
	}
	if pos+nlriConsumed != len(body) {
		return nil, ErrLengthMismatch
	}
	update.NLRI = nlri

	if err := finalizeUpdate(update, cfg); err != nil {
		return nil, err
	}
	return update, nil
}

// autoASNWidth probes the attribute type codes without decoding values.
func autoASNWidth(attrArea []byte) int {
	pos := 0
	for pos < len(attrArea) {
		if pos+3 > len(attrArea) {
			return ASNWidth4
		}
		flags := attrArea[pos]
		typeCode := attrArea[pos+1]
		headerLen, valueLen := 3, int(attrArea[pos+2])
		if flags&FlagExtendedLength != 0 {
			if pos+4 > len(attrArea) {
				return ASNWidth4
			}
			headerLen, valueLen = 4, int(be16(attrArea[pos+2:pos+4]))
		}
		if typeCode == AttrAS4Path {
			return ASNWidth2
		}
		pos += headerLen + valueLen
	}
	return ASNWidth4
}

// finalizeUpdate applies RFC 6793 path merging, policy checks and well-known
// mandatory attribute validation.
func finalizeUpdate(update *Update, cfg *parseConfig) error {
	attrs := update.Attributes

	update.EffectiveASPath = combineASPath(attrs.ASPath, attrs.AS4Path)
	for _, segment := range update.EffectiveASPath {
		if segment.Type == ASSet {
			update.ContainsASSet = true
			break
		}
	}
	if cfg.rejectASSet && update.ContainsASSet {
		return ErrASSetRejected
	}
	if cfg.detectLoop && pathContainsAS(update.EffectiveASPath, cfg.localASN) {
		return ErrASLoop
	}
	if origin, ok := originAS(update.EffectiveASPath); ok {
		update.OriginAS = origin
		update.HasOriginAS = true
	}

	// Well-known mandatory attributes are only required when the UPDATE
	// advertises reachable routes (RFC 4271 section 5.1).
	advertises := len(update.NLRI) > 0
	if attrs.MPReach != nil && len(attrs.MPReach.NLRI) > 0 {
		advertises = true
	}
	if advertises {
		if !attrs.OriginPresent || !attrs.ASPathPresent {
			return ErrMalformedAttribute
		}
		if len(update.NLRI) > 0 && !attrs.NextHopPresent {
			return ErrMalformedAttribute
		}
	}
	return nil
}
