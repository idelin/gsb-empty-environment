package radius

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// Common RADIUS attribute types.
const (
	AttrUserName             uint8 = 1
	AttrUserPassword         uint8 = 2
	AttrNASIPAddress         uint8 = 4
	AttrNASPort              uint8 = 5
	AttrServiceType          uint8 = 6
	AttrFramedIPAddress      uint8 = 8
	AttrReplyMessage         uint8 = 18
	AttrVendorSpecific       uint8 = 26
	AttrCalledStationID      uint8 = 30
	AttrCallingStationID     uint8 = 31
	AttrNASIdentifier        uint8 = 32
	AttrAcctStatusType       uint8 = 40
	AttrNASPortType          uint8 = 61
	AttrMessageAuthenticator uint8 = 80
)

// Long Extended Type attribute codes from RFC 6929.
const (
	AttrLongExtended1 uint8 = 245
	AttrLongExtended2 uint8 = 246
)

const (
	// LongExtendedMore is the M flag in the one-byte flags field.
	LongExtendedMore byte = 0x80
	// LongExtendedFixedHeader is Type/Length plus flags/Extended-Type.
	LongExtendedFixedHeader = 4
	// LongExtendedChunkPayload is the value payload in a full M fragment:
	// outer Length 255 - four fixed octets.
	LongExtendedChunkPayload = 251
)

var (
	ErrInvalidVSA          = errors.New("radius: invalid Vendor-Specific attribute")
	ErrVSAOverflow         = errors.New("radius: VSA chain does not fit in one Type-26 value")
	ErrInvalidLongExtended = errors.New("radius: invalid Long Extended attribute chain")
	ErrConcatNotFound      = errors.New("radius: concat attribute not found")
	ErrConcatNotContiguous = errors.New("radius: concat fragments are not consecutive")
)

// VendorAttribute is one vendor-specific nested sub-attribute.
//
// On the wire, a Type-26 value starts with a four-octet Vendor-Id and is
// followed by one or more vendor TLVs: Vendor-Type, Vendor-Length and
// Vendor-Value.
type VendorAttribute struct {
	VendorID   uint32
	VendorType uint8
	Value      []byte
}

// VSA is an alias for VendorAttribute.
type VSA = VendorAttribute

// EncodeVSA builds one Type-26 attribute containing one vendor sub-TLV.
func EncodeVSA(vendorID uint32, vendorType uint8, value []byte) (Attribute, error) {
	return EncodeVSAs(vendorID, []VendorAttribute{{
		VendorID:   vendorID,
		VendorType: vendorType,
		Value:      value,
	}})
}

// EncodeVSAs builds one Type-26 attribute containing a chain of vendor
// sub-TLVs with the same Vendor-Id.
func EncodeVSAs(vendorID uint32, items []VendorAttribute) (Attribute, error) {
	if len(items) == 0 {
		return Attribute{}, fmt.Errorf("%w: no vendor sub-attributes", ErrInvalidVSA)
	}

	nestedLength := 0
	for _, item := range items {
		if item.VendorID != 0 && item.VendorID != vendorID {
			return Attribute{}, fmt.Errorf("%w: item Vendor-Id %d does not match outer Vendor-Id %d",
				ErrInvalidVSA, item.VendorID, vendorID)
		}
		if len(item.Value) > 253 {
			return Attribute{}, fmt.Errorf("%w: vendor-type=%d value=%d exceeds vendor length",
				ErrInvalidVSA, item.VendorType, len(item.Value))
		}
		nestedLength += 2 + len(item.Value)
	}

	value := make([]byte, 4+nestedLength)
	binary.BigEndian.PutUint32(value[0:4], vendorID)
	offset := 4
	for _, item := range items {
		vendorLength := 2 + len(item.Value)
		if vendorLength > 255 {
			return Attribute{}, fmt.Errorf("%w: vendor-type=%d length=%d", ErrInvalidVSA, item.VendorType, vendorLength)
		}
		value[offset] = item.VendorType
		value[offset+1] = byte(vendorLength)
		copy(value[offset+2:offset+vendorLength], item.Value)
		offset += vendorLength
	}

	if len(value) > MaxAttributeValueLength {
		return Attribute{}, fmt.Errorf("%w: Type-26 value=%d exceeds %d", ErrVSAOverflow, len(value), MaxAttributeValueLength)
	}
	return Attribute{Type: AttrVendorSpecific, Value: value}, nil
}

// DecodeVSA decodes the first vendor sub-TLV in a Type-26 attribute.
// Use DecodeVSAs when the outer value contains a nested TLV chain.
func DecodeVSA(attribute Attribute) (VendorAttribute, error) {
	items, err := DecodeVSAs(attribute)
	if err != nil {
		return VendorAttribute{}, err
	}
	return items[0], nil
}

// DecodeVSAs decodes every vendor sub-TLV in a Type-26 attribute.
func DecodeVSAs(attribute Attribute) ([]VendorAttribute, error) {
	if attribute.Type != AttrVendorSpecific {
		return nil, fmt.Errorf("%w: expected Type 26, got %d", ErrInvalidVSA, attribute.Type)
	}
	value := attribute.Value
	if len(value) < 4+2 {
		return nil, fmt.Errorf("%w: value length=%d is too short for Vendor-Id and sub-TLV header", ErrInvalidVSA, len(value))
	}

	vendorID := binary.BigEndian.Uint32(value[0:4])
	items := make([]VendorAttribute, 0, 1)
	offset := 4
	for offset < len(value) {
		if len(value)-offset < 2 {
			return nil, fmt.Errorf("%w: truncated vendor TLV header at offset %d", ErrInvalidVSA, offset)
		}
		vendorType := value[offset]
		vendorLength := int(value[offset+1])
		if vendorLength < 2 {
			return nil, fmt.Errorf("%w: vendor-type=%d Length=%d", ErrInvalidVSA, vendorType, vendorLength)
		}
		end := offset + vendorLength
		if end > len(value) {
			return nil, fmt.Errorf("%w: vendor-type=%d offset=%d Length=%d end=%d value=%d",
				ErrInvalidVSA, vendorType, offset, vendorLength, end, len(value))
		}
		itemValue := append([]byte(nil), value[offset+2:end]...)
		items = append(items, VendorAttribute{
			VendorID:   vendorID,
			VendorType: vendorType,
			Value:      itemValue,
		})
		offset = end
	}

	if len(items) == 0 {
		return nil, fmt.Errorf("%w: no vendor sub-attributes", ErrInvalidVSA)
	}
	return items, nil
}

// VSAs returns all decoded VSA sub-attributes from the packet.
func (p *Packet) VSAs() ([]VendorAttribute, error) {
	if p == nil {
		return nil, ErrNilPacket
	}
	var result []VendorAttribute
	for _, attribute := range p.Attributes {
		if attribute.Type != AttrVendorSpecific {
			continue
		}
		items, err := DecodeVSAs(attribute)
		if err != nil {
			return nil, err
		}
		result = append(result, items...)
	}
	return result, nil
}

// EncodeConcatAttribute splits a logical value into classic same-type
// TLV chunks. Each chunk carries at most 253 value octets. The RFC 8044
// "concat" convention treats consecutive same-type attributes as the
// fragments of one logical value.
func EncodeConcatAttribute(attributeType uint8, value []byte) []Attribute {
	if len(value) == 0 {
		return []Attribute{{Type: attributeType, Value: []byte{}}}
	}
	chunks := make([]Attribute, 0, (len(value)+MaxAttributeValueLength-1)/MaxAttributeValueLength)
	for start := 0; start < len(value); start += MaxAttributeValueLength {
		end := start + MaxAttributeValueLength
		if end > len(value) {
			end = len(value)
		}
		chunks = append(chunks, Attribute{
			Type:  attributeType,
			Value: append([]byte(nil), value[start:end]...),
		})
	}
	return chunks
}

// JoinConcatChain concatenates the maximal consecutive chain beginning with
// the first attribute of attributeType. If a different attribute separates two
// matching fragments, ErrConcatNotContiguous is returned.
func JoinConcatChain(attributes []Attribute, attributeType uint8) ([]byte, error) {
	start := -1
	for i, attribute := range attributes {
		if attribute.Type == attributeType {
			start = i
			break
		}
	}
	if start < 0 {
		return nil, fmt.Errorf("%w: Type=%d", ErrConcatNotFound, attributeType)
	}

	end := start
	for end < len(attributes) && attributes[end].Type == attributeType {
		end++
	}
	for i := end + 1; i < len(attributes); i++ {
		if attributes[i].Type == attributeType {
			return nil, fmt.Errorf("%w: Type=%d", ErrConcatNotContiguous, attributeType)
		}
	}

	var result []byte
	for i := start; i < end; i++ {
		result = append(result, attributes[i].Value...)
	}
	return result, nil
}

// JoinConcatAttributes concatenates every attribute of attributeType in
// wire order. It is intended for explicit concat decoding when the caller
// has already selected the complete fragment set.
func JoinConcatAttributes(attributes []Attribute, attributeType uint8) ([]byte, error) {
	var result []byte
	found := false
	for _, attribute := range attributes {
		if attribute.Type == attributeType {
			found = true
			result = append(result, attribute.Value...)
		}
	}
	if !found {
		return nil, fmt.Errorf("%w: Type=%d", ErrConcatNotFound, attributeType)
	}
	return result, nil
}

// LongExtendedAttribute is a reassembled RFC 6929 Long Extended value.
type LongExtendedAttribute struct {
	OuterType    uint8 // AttrLongExtended1 or AttrLongExtended2
	ExtendedType uint8
	Value        []byte
}

// EncodeLongExtended splits value into RFC 6929 Long Extended Type
// fragments using OuterType 245 and the M (More) flag.
func EncodeLongExtended(extendedType uint8, value []byte) ([]Attribute, error) {
	return EncodeLongExtendedWithOuter(AttrLongExtended1, extendedType, value)
}

// EncodeLongExtendedWithOuter is EncodeLongExtended with an explicit outer
// Long Extended attribute type (245 or 246).
func EncodeLongExtendedWithOuter(outerType, extendedType uint8, value []byte) ([]Attribute, error) {
	if outerType != AttrLongExtended1 && outerType != AttrLongExtended2 {
		return nil, fmt.Errorf("%w: outer Type must be 245 or 246, got %d", ErrInvalidLongExtended, outerType)
	}
	if len(value) == 0 {
		return nil, fmt.Errorf("%w: empty logical value", ErrInvalidLongExtended)
	}

	chunks := make([]Attribute, 0, (len(value)+LongExtendedChunkPayload-1)/LongExtendedChunkPayload)
	for start := 0; start < len(value); start += LongExtendedChunkPayload {
		end := start + LongExtendedChunkPayload
		more := false
		if end < len(value) {
			more = true
		}
		if end > len(value) {
			end = len(value)
		}
		payload := value[start:end]
		flags := byte(0)
		if more {
			flags = LongExtendedMore
		}
		wireValue := make([]byte, 2+len(payload))
		wireValue[0] = flags
		wireValue[1] = extendedType
		copy(wireValue[2:], payload)
		chunks = append(chunks, Attribute{Type: outerType, Value: wireValue})
	}
	return chunks, nil
}

// DecodeLongExtended reassembles all contiguous Long Extended chains in
// attribute wire order. Malformed M chains, length violations and
// mismatched Extended-Type fragments return an error.
func DecodeLongExtended(attributes []Attribute) ([]LongExtendedAttribute, error) {
	var result []LongExtendedAttribute
	for index := 0; index < len(attributes); {
		first := attributes[index]
		if first.Type != AttrLongExtended1 && first.Type != AttrLongExtended2 {
			index++
			continue
		}

		if len(first.Value) < 3 {
			return nil, fmt.Errorf("%w: Type=%d value length=%d is below flags+Extended-Type+value",
				ErrInvalidLongExtended, first.Type, len(first.Value))
		}

		outerType := first.Type
		extendedType := first.Value[1]
		var logical []byte
		current := index
		for {
			attribute := attributes[current]
			if attribute.Type != outerType {
				return nil, fmt.Errorf("%w: fragment outer Type changed at index %d", ErrInvalidLongExtended, current)
			}
			if len(attribute.Value) < 3 || attribute.Value[1] != extendedType {
				return nil, fmt.Errorf("%w: Extended-Type mismatch or truncated header at index %d", ErrInvalidLongExtended, current)
			}

			flags := attribute.Value[0]
			payload := attribute.Value[2:]
			if flags&LongExtendedMore != 0 {
				if len(attribute.Value) != MaxAttributeValueLength {
					return nil, fmt.Errorf("%w: M fragment at index %d has value length %d, want 253",
						ErrInvalidLongExtended, current, len(attribute.Value))
				}
				if len(payload) != LongExtendedChunkPayload {
					return nil, fmt.Errorf("%w: M fragment payload length=%d", ErrInvalidLongExtended, len(payload))
				}
				logical = append(logical, payload...)
				current++
				if current >= len(attributes) {
					return nil, fmt.Errorf("%w: M flag set without a following fragment", ErrInvalidLongExtended)
				}
				continue
			}

			logical = append(logical, payload...)
			result = append(result, LongExtendedAttribute{
				OuterType:    outerType,
				ExtendedType: extendedType,
				Value:        append([]byte(nil), logical...),
			})
			index = current + 1
			break
		}
	}
	return result, nil
}

// LongExtended returns all reassembled Long Extended attributes.
func (p *Packet) LongExtended() ([]LongExtendedAttribute, error) {
	if p == nil {
		return nil, ErrNilPacket
	}
	return DecodeLongExtended(p.Attributes)
}
