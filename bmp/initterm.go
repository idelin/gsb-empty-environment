package bmp

// Initiation TLV types (RFC 7854 section 3.3).
const (
	InitiationTLVString   uint16 = 0
	InitiationTLVSysDescr uint16 = 1
	InitiationTLVSysName  uint16 = 2
)

// InitiationMessage opens a BMP session.
type InitiationMessage struct {
	TLVs []TLV
}

func decodeInitiation(b []byte) (*InitiationMessage, error) {
	tlvs, err := decodeTLVs(b)
	if err != nil {
		return nil, err
	}
	return &InitiationMessage{TLVs: tlvs}, nil
}

func (m *InitiationMessage) bodyLen() int { return tlvEncodedLen(m.TLVs) }

func (m *InitiationMessage) encodeBody(buf []byte) int {
	return encodeTLVs(buf, m.TLVs)
}

// Termination TLV types (RFC 7854 section 3.4).
const (
	TerminationTLVString uint16 = 0
	TerminationTLVReason uint16 = 1
)

// Termination reason codes.
const (
	TermReasonAdminShutdown       uint16 = 1
	TermReasonUnspecified         uint16 = 2
	TermReasonOutOfResources      uint16 = 3
	TermReasonRedundantConnection uint16 = 4
)

// TerminationMessage closes a BMP session.
type TerminationMessage struct {
	TLVs []TLV
}

func decodeTermination(b []byte) (*TerminationMessage, error) {
	tlvs, err := decodeTLVs(b)
	if err != nil {
		return nil, err
	}
	for _, tlv := range tlvs {
		if tlv.Type == TerminationTLVReason {
			if len(tlv.Value) != 2 {
				return nil, ErrInvalidTLV
			}
			reason := be.Uint16(tlv.Value)
			if reason < TermReasonAdminShutdown || reason > TermReasonRedundantConnection {
				return nil, ErrInvalidTLV
			}
		}
	}
	return &TerminationMessage{TLVs: tlvs}, nil
}

func (m *TerminationMessage) bodyLen() int { return tlvEncodedLen(m.TLVs) }

func (m *TerminationMessage) encodeBody(buf []byte) int {
	return encodeTLVs(buf, m.TLVs)
}
