package usm

import (
	"fmt"
)

// SecurityParameters is the decoded USM securityParameters SEQUENCE.
type SecurityParameters struct {
	AuthoritativeEngineID    []byte
	AuthoritativeEngineBoots uint32
	AuthoritativeEngineTime  uint32
	UserName                 string
	AuthenticationParameters []byte
	PrivacyParameters        []byte
}

// Timing returns the authoritative timing indicators carried by the parameters.
func (p SecurityParameters) Timing() Timing {
	return Timing{
		Boots: p.AuthoritativeEngineBoots,
		Time:  p.AuthoritativeEngineTime,
	}
}

// Marshal encodes the inner USM SecurityParameters SEQUENCE.
func (p SecurityParameters) Marshal() ([]byte, error) {
	content := make([]byte, 0, 128)
	content = append(content, encodeOctetString(p.AuthoritativeEngineID)...)
	content = append(content, encodeInteger(int64(p.AuthoritativeEngineBoots))...)
	content = append(content, encodeInteger(int64(p.AuthoritativeEngineTime))...)
	content = append(content, encodeOctetString([]byte(p.UserName))...)
	content = append(content, encodeOctetString(p.AuthenticationParameters)...)
	content = append(content, encodeOctetString(p.PrivacyParameters)...)
	return appendTLV(nil, 0x30, content), nil
}

// EncodeWire encodes the SEQUENCE and wraps it in the message's OCTET STRING.
func (p SecurityParameters) EncodeWire() ([]byte, error) {
	inner, err := p.Marshal()
	if err != nil {
		return nil, err
	}
	return encodeOctetString(inner), nil
}

// ParseSecurityParameters decodes the inner USM SEQUENCE.
func ParseSecurityParameters(wire []byte) (SecurityParameters, error) {
	sequence, err := readBERTLV(wire, 0)
	if err != nil {
		return SecurityParameters{}, fmt.Errorf("%w: %v", ErrInvalidSecurityParams, err)
	}
	if sequence.tag != 0x30 || sequence.rawStart != 0 || sequence.end() != len(wire) {
		return SecurityParameters{}, fmt.Errorf("%w: expected one SEQUENCE", ErrInvalidSecurityParams)
	}

	children, err := berChildren(wire, sequence)
	if err != nil {
		return SecurityParameters{}, fmt.Errorf("%w: %v", ErrInvalidSecurityParams, err)
	}
	if len(children) != 6 {
		return SecurityParameters{}, fmt.Errorf("%w: expected six fields, got %d", ErrInvalidSecurityParams, len(children))
	}

	var engineID []byte
	var userName string
	var boots int64
	var engineTime int64
	var authenticationParameters []byte
	var privacyParameters []byte

	for i, child := range children {
		content := wire[child.contentStart:child.end()]
		switch i {
		case 0:
			if child.tag != 0x04 {
				return SecurityParameters{}, fmt.Errorf("%w: EngineID is not OCTET STRING", ErrInvalidSecurityParams)
			}
			engineID = append([]byte(nil), content...)
		case 1, 2:
			if child.tag != 0x02 {
				return SecurityParameters{}, fmt.Errorf("%w: timing field %d is not INTEGER", ErrInvalidSecurityParams, i)
			}
			value, err := decodeInteger(content)
			if err != nil || value < 0 || value > int64(MaxEngineBoots) {
				return SecurityParameters{}, fmt.Errorf("%w: invalid timing value", ErrInvalidSecurityParams)
			}
			if i == 1 {
				boots = value
			} else {
				engineTime = value
			}
		case 3:
			if child.tag != 0x04 {
				return SecurityParameters{}, fmt.Errorf("%w: UserName is not OCTET STRING", ErrInvalidSecurityParams)
			}
			userName = string(content)
		case 4:
			if child.tag != 0x04 {
				return SecurityParameters{}, fmt.Errorf("%w: AuthenticationParameters is not OCTET STRING", ErrInvalidSecurityParams)
			}
			authenticationParameters = append([]byte(nil), content...)
		case 5:
			if child.tag != 0x04 {
				return SecurityParameters{}, fmt.Errorf("%w: PrivacyParameters is not OCTET STRING", ErrInvalidSecurityParams)
			}
			privacyParameters = append([]byte(nil), content...)
		}
	}

	return SecurityParameters{
		AuthoritativeEngineID:    engineID,
		AuthoritativeEngineBoots: uint32(boots),
		AuthoritativeEngineTime:  uint32(engineTime),
		UserName:                 userName,
		AuthenticationParameters: authenticationParameters,
		PrivacyParameters:        privacyParameters,
	}, nil
}

// ParseSecurityParametersWire decodes the outer OCTET STRING carried by a message.
func ParseSecurityParametersWire(wire []byte) (SecurityParameters, error) {
	outer, err := readBERTLV(wire, 0)
	if err != nil {
		return SecurityParameters{}, fmt.Errorf("%w: %v", ErrInvalidSecurityParams, err)
	}
	if outer.tag != 0x04 || outer.rawStart != 0 || outer.end() != len(wire) {
		return SecurityParameters{}, fmt.Errorf("%w: expected OCTET STRING", ErrInvalidSecurityParams)
	}
	return ParseSecurityParameters(wire[outer.contentStart:outer.end()])
}
