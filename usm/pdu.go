package usm

import (
	"fmt"
	"math"
)

// SNMP PDU context-specific tags.
const (
	TagGetRequest     byte = 0xA0
	TagGetNextRequest byte = 0xA1
	TagResponse       byte = 0xA2
	TagSetRequest     byte = 0xA3
	TagReport         byte = 0xA8
)

// Counter32 is an SNMP Counter32 value in a report variable binding.
type Counter32 uint32

// VarBind is one OID/value pair in an SNMP PDU.
type VarBind struct {
	OID   string
	Value any
}

func encodeUnsignedApplication(tag byte, value uint64) []byte {
	var raw [8]byte
	for i := 7; i >= 0; i-- {
		raw[i] = byte(value & 0xff)
		value >>= 8
	}
	first := 0
	for first < 7 && raw[first] == 0 {
		first++
	}
	content := append([]byte(nil), raw[first:]...)
	if content[0]&0x80 != 0 {
		content = append([]byte{0x00}, content...)
	}
	return appendTLV(nil, tag, content)
}

func EncodeVarBind(binding VarBind) ([]byte, error) {
	oidTLV, err := EncodeOID(binding.OID)
	if err != nil {
		return nil, err
	}
	var valueTLV []byte
	switch value := binding.Value.(type) {
	case nil:
		valueTLV = appendTLV(nil, 0x05, nil)
	case string:
		valueTLV = encodeOctetString([]byte(value))
	case []byte:
		valueTLV = encodeOctetString(value)
	case int:
		valueTLV = encodeInteger(int64(value))
	case int32:
		valueTLV = encodeInteger(int64(value))
	case int64:
		valueTLV = encodeInteger(value)
	case uint32:
		valueTLV = encodeUnsignedApplication(0x42, uint64(value))
	case Counter32:
		valueTLV = encodeUnsignedApplication(0x42, uint64(value))
	case uint64:
		if value > math.MaxUint32 {
			return nil, fmt.Errorf("usm: Counter32 value %d overflows", value)
		}
		valueTLV = encodeUnsignedApplication(0x42, value)
	default:
		return nil, fmt.Errorf("usm: unsupported VarBind value type %T", binding.Value)
	}
	return appendTLV(nil, 0x30, concatBytes(oidTLV, valueTLV)), nil
}

func EncodeVarBindList(bindings []VarBind) ([]byte, error) {
	content := make([]byte, 0, 128)
	for _, binding := range bindings {
		encoded, err := EncodeVarBind(binding)
		if err != nil {
			return nil, err
		}
		content = append(content, encoded...)
	}
	return appendTLV(nil, 0x30, content), nil
}

// EncodePDU encodes a minimal SNMPv2-style PDU with zero error status/index.
func EncodePDU(tag byte, requestID int, bindings []VarBind) ([]byte, error) {
	bindingsWire, err := EncodeVarBindList(bindings)
	if err != nil {
		return nil, err
	}
	content := concatBytes(
		encodeInteger(int64(requestID)),
		encodeInteger(0),
		encodeInteger(0),
		bindingsWire,
	)
	return appendTLV(nil, tag, content), nil
}

// EncodeGetRequest encodes a GetRequest PDU containing one Null-valued OID.
func EncodeGetRequest(requestID int, oids ...string) ([]byte, error) {
	bindings := make([]VarBind, 0, len(oids))
	for _, oid := range oids {
		bindings = append(bindings, VarBind{OID: oid, Value: nil})
	}
	return EncodePDU(TagGetRequest, requestID, bindings)
}

// EncodeReport encodes a Report PDU.
func EncodeReport(requestID int, bindings []VarBind) ([]byte, error) {
	return EncodePDU(TagReport, requestID, bindings)
}

// EncodeScopedPDU wraps a PDU with contextEngineID and contextName.
func EncodeScopedPDU(contextEngineID, contextName []byte, pdu []byte) []byte {
	content := concatBytes(
		encodeOctetString(contextEngineID),
		encodeOctetString(contextName),
		pdu,
	)
	return appendTLV(nil, 0x30, content)
}

// ParseScopedPDU decodes the plain ScopedPDU SEQUENCE and returns the full PDU TLV.
func ParseScopedPDU(scopedPDU []byte) (contextEngineID, contextName []byte, pduTLV []byte, err error) {
	sequence, err := readBERTLV(scopedPDU, 0)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if sequence.tag != 0x30 || sequence.end() != len(scopedPDU) {
		return nil, nil, nil, fmt.Errorf("%w: ScopedPDU is not one SEQUENCE", ErrInvalidMessage)
	}
	children, err := berChildren(scopedPDU, sequence)
	if err != nil {
		return nil, nil, nil, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if len(children) != 3 || children[0].tag != 0x04 || children[1].tag != 0x04 {
		return nil, nil, nil, fmt.Errorf("%w: ScopedPDU fields invalid", ErrInvalidMessage)
	}
	contextEngineID = append([]byte(nil), scopedPDU[children[0].contentStart:children[0].end()]...)
	contextName = append([]byte(nil), scopedPDU[children[1].contentStart:children[1].end()]...)
	pduChild := children[2]
	pduTLV = append([]byte(nil), scopedPDU[pduChild.rawStart:pduChild.end()]...)
	return contextEngineID, contextName, pduTLV, nil
}

// ParseReportPDU decodes a Report PDU and its variable bindings.
func ParseReportPDU(pdu []byte) (requestID int, bindings []VarBind, err error) {
	report, err := readBERTLV(pdu, 0)
	if err != nil {
		return 0, nil, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if report.tag != int(TagReport) || report.end() != len(pdu) {
		return 0, nil, fmt.Errorf("%w: expected Report PDU tag 0xa8", ErrInvalidMessage)
	}
	children, err := berChildren(pdu, report)
	if err != nil {
		return 0, nil, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if len(children) != 4 {
		return 0, nil, fmt.Errorf("%w: Report PDU has %d fields", ErrInvalidMessage, len(children))
	}
	requestIDValue, err := decodeInteger(pdu[children[0].contentStart:children[0].end()])
	if err != nil {
		return 0, nil, err
	}
	bindingsList := children[3]
	if bindingsList.tag != 0x30 {
		return 0, nil, fmt.Errorf("%w: variable-bind list is not SEQUENCE", ErrInvalidMessage)
	}
	bindingTLVs, err := berChildren(pdu, bindingsList)
	if err != nil {
		return 0, nil, err
	}
	bindings = make([]VarBind, 0, len(bindingTLVs))
	for _, bindingTLV := range bindingTLVs {
		if bindingTLV.tag != 0x30 {
			return 0, nil, fmt.Errorf("%w: variable binding is not SEQUENCE", ErrInvalidMessage)
		}
		pair, err := berChildren(pdu, bindingTLV)
		if err != nil || len(pair) != 2 || pair[0].tag != 0x06 {
			return 0, nil, fmt.Errorf("%w: invalid variable binding", ErrInvalidMessage)
		}
		oid, err := DecodeOID(pdu[pair[0].contentStart:pair[0].end()])
		if err != nil {
			return 0, nil, err
		}
		value, err := decodeVarBindValue(pdu[pair[1].contentStart:pair[1].end()], pair[1].tag)
		if err != nil {
			return 0, nil, err
		}
		bindings = append(bindings, VarBind{OID: oid, Value: value})
	}
	return int(requestIDValue), bindings, nil
}

func decodeVarBindValue(content []byte, tag int) (any, error) {
	switch tag {
	case 0x05:
		return nil, nil
	case 0x04:
		return append([]byte(nil), content...), nil
	case 0x02:
		return decodeInteger(content)
	case 0x06:
		return DecodeOID(content)
	case 0x42:
		var value uint64
		for _, octet := range content {
			value = (value << 8) | uint64(octet)
		}
		return Counter32(uint32(value)), nil
	default:
		return nil, fmt.Errorf("%w: unsupported varbind value tag 0x%02x", ErrInvalidMessage, tag)
	}
}
