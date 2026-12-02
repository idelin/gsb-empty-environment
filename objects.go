package pcepsec

import (
	"encoding/binary"
	"fmt"
	"net/netip"
)

// PCEP object classes and object types used by this package.
const (
	ClassOpen uint8 = 1
	ClassSRP  uint8 = 33
	ClassLSP  uint8 = 32
	ClassERO  uint8 = 7
	ClassXRO  uint8 = 17

	TypeDefault uint8 = 1
)

// LSP object flag masks. RFC 8231 numbers flags from bit 0 as the most
// significant bit of the 12-bit field, so the Delegate bit (bit 11) is the
// least significant wire bit.
const (
	LSPFlagDelegate uint16 = 0x001
)

// STATEFUL-PCE-CAPABILITY TLV flag masks. Bit 31 is the U flag, bit 30 is
// the S flag, and bit 29 is the I flag added by RFC 8281.
const (
	CapabilityFlagU uint32 = 0x00000001
	CapabilityFlagS uint32 = 0x00000002
	CapabilityFlagI uint32 = 0x00000004
)

const (
	TLVStatefulPCECapability uint16 = 16
	TLVSymbolicPathName      uint16 = 17
)

// TLV is one PCEP TLV. Value excludes the four-byte TLV header and any
// alignment padding.
type TLV struct {
	Type  uint16
	Value []byte
}

// ParseTLVs decodes a PCEP TLV list. TLV values are padded to a four-byte
// boundary on the wire; padding is not included in Value.
func ParseTLVs(data []byte) ([]TLV, error) {
	var result []TLV
	for offset := 0; offset < len(data); {
		if len(data)-offset < 4 {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"truncated PCEP TLV header")
		}
		tlvType := binary.BigEndian.Uint16(data[offset : offset+2])
		tlvLength := int(binary.BigEndian.Uint16(data[offset+2 : offset+4]))
		rawEnd := offset + 4 + tlvLength
		if rawEnd > len(data) {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				fmt.Sprintf("TLV type %d overruns object boundary", tlvType))
		}
		alignedEnd := (rawEnd + 3) &^ 3
		if alignedEnd > len(data) {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				fmt.Sprintf("TLV type %d has truncated alignment padding", tlvType))
		}
		result = append(result, TLV{
			Type:  tlvType,
			Value: data[offset+4 : rawEnd],
		})
		offset = alignedEnd
	}
	return result, nil
}

// ParseOpenCapabilities extracts the stateful capability flags from an OPEN
// object.
func ParseOpenCapabilities(object Object) (Capabilities, error) {
	if object.Class != ClassOpen || object.ObjectType != TypeDefault {
		return Capabilities{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("expected OPEN class %d type %d, got class %d type %d",
				ClassOpen, TypeDefault, object.Class, object.ObjectType))
	}
	if len(object.Data) < 4 {
		return Capabilities{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"OPEN object is shorter than its fixed header")
	}

	tlvs, err := ParseTLVs(object.Data[4:])
	if err != nil {
		return Capabilities{}, err
	}

	var capabilities Capabilities
	for _, tlv := range tlvs {
		if tlv.Type != TLVStatefulPCECapability {
			continue
		}
		if len(tlv.Value) != 4 {
			return Capabilities{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				fmt.Sprintf("STATEFUL-PCE-CAPABILITY TLV has length %d, want 4",
					len(tlv.Value)))
		}
		flags := binary.BigEndian.Uint32(tlv.Value)
		capabilities.Stateful = true
		capabilities.Update = capabilities.Update || flags&CapabilityFlagU != 0
		capabilities.Sync = capabilities.Sync || flags&CapabilityFlagS != 0
		capabilities.Initiate = capabilities.Initiate || flags&CapabilityFlagI != 0
	}
	return capabilities, nil
}

// LSPInfo is the decoded fixed part of an LSP object plus the symbolic path
// name, when present.
type LSPInfo struct {
	PLSPID           uint32
	Flags            uint16
	Delegate         bool
	SymbolicPathName string
	TLVs             []TLV
}

// ParseLSP decodes an LSP object (Class 32, Type 1).
func ParseLSP(object Object) (*LSPInfo, error) {
	if object.Class != ClassLSP || object.ObjectType != TypeDefault {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("expected LSP class %d type %d, got class %d type %d",
				ClassLSP, TypeDefault, object.Class, object.ObjectType))
	}
	if len(object.Data) < 4 {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"LSP object is shorter than its fixed header")
	}

	word := binary.BigEndian.Uint32(object.Data[:4])
	info := &LSPInfo{
		PLSPID:   word >> 12,
		Flags:    uint16(word & 0x0fff),
		Delegate: uint16(word&0x0fff)&LSPFlagDelegate != 0,
	}

	tlvs, err := ParseTLVs(object.Data[4:])
	if err != nil {
		return nil, err
	}
	info.TLVs = tlvs
	for _, tlv := range tlvs {
		if tlv.Type != TLVSymbolicPathName {
			continue
		}
		if info.SymbolicPathName != "" {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"LSP object contains more than one SYMBOLIC-PATH-NAME TLV")
		}
		if len(tlv.Value) == 0 {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"LSP object contains an empty SYMBOLIC-PATH-NAME TLV")
		}
		info.SymbolicPathName = string(tlv.Value)
	}
	return info, nil
}

// SRPInfo is the decoded SRP object fixed header.
type SRPInfo struct {
	ID    uint32
	Flags uint32
}

// ParseSRP decodes an SRP object (Class 33, Type 1).
func ParseSRP(object Object) (*SRPInfo, error) {
	if object.Class != ClassSRP || object.ObjectType != TypeDefault {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("expected SRP class %d type %d, got class %d type %d",
				ClassSRP, TypeDefault, object.Class, object.ObjectType))
	}
	if len(object.Data) < 4 {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"SRP object is shorter than its SRP-ID-number field")
	}
	info := &SRPInfo{ID: binary.BigEndian.Uint32(object.Data[:4])}
	if len(object.Data) >= 8 {
		info.Flags = binary.BigEndian.Uint32(object.Data[4:8])
	}
	return info, nil
}

// HopKind identifies the security-relevant kind of an ERO or XRO subobject.
type HopKind uint8

const (
	HopPrefix HopKind = iota + 1
	HopASN
)

// EROHop is a security-relevant hop in an Explicit Route Object.
type EROHop struct {
	Kind   HopKind
	Prefix netip.Prefix
	ASN    uint32
	Loose  bool
	Type   uint8
}

func (h EROHop) key() string {
	switch h.Kind {
	case HopPrefix:
		return "prefix:" + h.Prefix.String()
	case HopASN:
		return fmt.Sprintf("asn:%d", h.ASN)
	default:
		return "unknown"
	}
}

// ERO is a decoded Explicit Route Object.
type ERO struct {
	Hops []EROHop
}

// ParseERO decodes an ERO object (Class 7, Type 1). Unknown ERO subobject
// types are rejected so a path cannot hide an unvalidated hop.
func ParseERO(object Object) (*ERO, error) {
	if object.Class != ClassERO || object.ObjectType != TypeDefault {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("expected ERO class %d type %d, got class %d type %d",
				ClassERO, TypeDefault, object.Class, object.ObjectType))
	}
	route := &ERO{}
	for offset := 0; offset < len(object.Data); {
		if len(object.Data)-offset < 2 {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"truncated ERO subobject header")
		}
		first := object.Data[offset]
		subLength := int(object.Data[offset+1])
		if subLength < 2 || offset+subLength > len(object.Data) {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"invalid or truncated ERO subobject length")
		}
		sub := object.Data[offset : offset+subLength]
		subType := first & 0x7f
		hop, ok, err := decodeEROSubobject(subType, first&0x80 != 0, sub)
		if err != nil {
			return nil, err
		}
		if ok {
			route.Hops = append(route.Hops, hop)
		}
		offset += subLength
	}
	if len(route.Hops) == 0 {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"ERO contains no security-relevant hops")
	}
	return route, nil
}

func decodeEROSubobject(subType uint8, loose bool, sub []byte) (EROHop, bool, error) {
	switch subType {
	case 1:
		prefix, err := decodeIPv4Prefix(sub)
		if err != nil {
			return EROHop{}, false, err
		}
		return EROHop{Kind: HopPrefix, Prefix: prefix, Loose: loose, Type: subType}, true, nil
	case 2:
		prefix, err := decodeIPv6Prefix(sub)
		if err != nil {
			return EROHop{}, false, err
		}
		return EROHop{Kind: HopPrefix, Prefix: prefix, Loose: loose, Type: subType}, true, nil
	case 4, 5, 32, 33:
		asn, err := decodeASNSubobject(subType, sub)
		if err != nil {
			return EROHop{}, false, err
		}
		return EROHop{Kind: HopASN, ASN: asn, Loose: loose, Type: subType}, true, nil
	default:
		return EROHop{}, false, newPCEPError(ErrorTypeNotSupportedObject,
			ErrorValueUnsupportedObjectType, 0,
			fmt.Sprintf("unsupported ERO subobject type %d", subType))
	}
}

// XROExclusion is one exclusion from an Exclude Route Object.
type XROExclusion struct {
	Kind      HopKind
	Prefix    netip.Prefix
	ASN       uint32
	Mandatory bool
	Type      uint8
}

// XRO is a decoded Exclude Route Object.
type XRO struct {
	Failure    bool
	Flags      uint16
	Exclusions []XROExclusion
}

// ParseXRO decodes an XRO object (Class 17, Type 1). The F (Fail) bit is
// retained in XRO.Failure. Unknown exclusion subobject types are skipped
// because they cannot describe a prefix or AS hop.
func ParseXRO(object Object) (*XRO, error) {
	if object.Class != ClassXRO || object.ObjectType != TypeDefault {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("expected XRO class %d type %d, got class %d type %d",
				ClassXRO, TypeDefault, object.Class, object.ObjectType))
	}
	if len(object.Data) < 4 {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"XRO object is shorter than its reserved/flags fields")
	}
	xro := &XRO{
		Flags:   binary.BigEndian.Uint16(object.Data[2:4]),
		Failure: binary.BigEndian.Uint16(object.Data[2:4])&0x0001 != 0,
	}
	for offset := 4; offset < len(object.Data); {
		if len(object.Data)-offset < 2 {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"truncated XRO subobject header")
		}
		first := object.Data[offset]
		subLength := int(object.Data[offset+1])
		if subLength < 2 || offset+subLength > len(object.Data) {
			return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"invalid or truncated XRO subobject length")
		}
		sub := object.Data[offset : offset+subLength]
		subType := first & 0x7f
		mandatory := first&0x80 == 0

		switch subType {
		case 1:
			prefix, err := decodeIPv4Prefix(sub)
			if err != nil {
				return nil, err
			}
			xro.Exclusions = append(xro.Exclusions, XROExclusion{
				Kind: HopPrefix, Prefix: prefix, Mandatory: mandatory, Type: subType,
			})
		case 2:
			prefix, err := decodeIPv6Prefix(sub)
			if err != nil {
				return nil, err
			}
			xro.Exclusions = append(xro.Exclusions, XROExclusion{
				Kind: HopPrefix, Prefix: prefix, Mandatory: mandatory, Type: subType,
			})
		case 4, 5, 32, 33:
			asn, err := decodeASNSubobject(subType, sub)
			if err != nil {
				return nil, err
			}
			xro.Exclusions = append(xro.Exclusions, XROExclusion{
				Kind: HopASN, ASN: asn, Mandatory: mandatory, Type: subType,
			})
		}
		offset += subLength
	}
	return xro, nil
}

func decodeIPv4Prefix(sub []byte) (netip.Prefix, error) {
	if len(sub) < 8 {
		return netip.Prefix{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"truncated IPv4 prefix subobject")
	}
	prefixLength := int(sub[6])
	if prefixLength > 32 {
		return netip.Prefix{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("invalid IPv4 prefix length %d", prefixLength))
	}
	address, ok := netip.AddrFromSlice(sub[2:6])
	if !ok {
		return netip.Prefix{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"invalid IPv4 address in route subobject")
	}
	return netip.PrefixFrom(address, prefixLength), nil
}

func decodeIPv6Prefix(sub []byte) (netip.Prefix, error) {
	if len(sub) < 20 {
		return netip.Prefix{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"truncated IPv6 prefix subobject")
	}
	prefixLength := int(sub[18])
	if prefixLength > 128 {
		return netip.Prefix{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			fmt.Sprintf("invalid IPv6 prefix length %d", prefixLength))
	}
	address, ok := netip.AddrFromSlice(sub[2:18])
	if !ok {
		return netip.Prefix{}, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"invalid IPv6 address in route subobject")
	}
	return netip.PrefixFrom(address, prefixLength), nil
}

func decodeASNSubobject(subType uint8, sub []byte) (uint32, error) {
	switch subType {
	case 4, 32:
		if len(sub) < 4 {
			return 0, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"truncated AS number subobject")
		}
		if len(sub) >= 8 && sub[2] == 0 && sub[3] == 0 {
			return binary.BigEndian.Uint32(sub[4:8]), nil
		}
		return uint32(binary.BigEndian.Uint16(sub[2:4])), nil
	case 5, 33:
		if len(sub) < 8 {
			return 0, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
				"truncated 4-octet AS number subobject")
		}
		if sub[2] == 0 && sub[3] == 0 {
			return binary.BigEndian.Uint32(sub[4:8]), nil
		}
		return binary.BigEndian.Uint32(sub[2:6]), nil
	default:
		return 0, newPCEPError(ErrorTypeNotSupportedObject, ErrorValueUnsupportedObjectType, 0,
			fmt.Sprintf("unsupported AS number subobject type %d", subType))
	}
}
