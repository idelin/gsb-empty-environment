package pcepsec

import (
	"encoding/binary"
	"fmt"
)

var knownObjectTypes = map[uint8]map[uint8]struct{}{
	1:  {1: {}},
	2:  {1: {}},
	3:  {1: {}},
	4:  {1: {}, 2: {}},
	5:  {1: {}},
	6:  {1: {}},
	7:  {1: {}},
	8:  {1: {}},
	9:  {1: {}},
	10: {1: {}},
	12: {1: {}, 2: {}, 3: {}, 4: {}},
	13: {1: {}, 2: {}, 3: {}, 4: {}},
	17: {1: {}},
	18: {1: {}},
	19: {1: {}, 2: {}},
	20: {1: {}, 2: {}},
	21: {1: {}},
	22: {1: {}, 2: {}},
	23: {1: {}},
	24: {1: {}},
	25: {1: {}},
	26: {1: {}},
	27: {1: {}},
	28: {1: {}},
	29: {1: {}, 2: {}},
	30: {1: {}, 2: {}},
	32: {1: {}},
	33: {1: {}},
	34: {1: {}},
}

// DecodeFrame validates a complete PCEP frame and decodes its objects.
//
// The common header must have Version=1, Flags=0, a supported message type,
// and an exact, four-byte-aligned Message-Length. Every object header and
// object length is checked against the frame boundary. An unknown object with
// P=1 is rejected with Error-Type 3 or 4 instead of being silently ignored.
func DecodeFrame(frame []byte) (*Message, error) {
	if len(frame) < 4 {
		return nil, newPCEPError(ErrorTypeInvalidObject, ErrorValueBadObject, 0,
			"PCEP frame is shorter than the common header")
	}

	version := frame[0] >> 5
	flags := frame[0] & 0x1f
	messageType := MessageType(frame[1])
	messageLength := binary.BigEndian.Uint16(frame[2:4])

	base := &PCEPError{
		MessageType: messageType,
	}
	if version != 1 {
		base.ErrorType = ErrorTypeInvalidObject
		base.ErrorValue = ErrorValueBadObject
		base.Reason = fmt.Sprintf("invalid PCEP version %d", version)
		return nil, base
	}
	if flags != 0 {
		base.ErrorType = ErrorTypeInvalidObject
		base.ErrorValue = ErrorValueBadObject
		base.Reason = fmt.Sprintf("nonzero PCEP header flags 0x%02x", flags)
		return nil, base
	}
	if !messageType.Valid() {
		base.ErrorType = ErrorTypeNotSupportedObject
		base.ErrorValue = ErrorValueUnsupportedObject
		base.Reason = fmt.Sprintf("unsupported PCEP message type %d", uint8(messageType))
		return nil, base
	}
	if messageLength < 4 || messageLength%4 != 0 {
		base.ErrorType = ErrorTypeInvalidObject
		base.ErrorValue = ErrorValueBadObject
		base.Reason = fmt.Sprintf("invalid PCEP message length %d", messageLength)
		return nil, base
	}
	if int(messageLength) != len(frame) {
		base.ErrorType = ErrorTypeInvalidObject
		base.ErrorValue = ErrorValueBadObject
		base.Reason = fmt.Sprintf("PCEP message length %d does not match frame length %d",
			messageLength, len(frame))
		return nil, base
	}

	raw := append([]byte(nil), frame...)
	message := &Message{
		Type:   messageType,
		Length: messageLength,
		Raw:    raw,
	}

	for offset := 4; offset < len(raw); {
		if len(raw)-offset < 4 {
			base.ErrorType = ErrorTypeInvalidObject
			base.ErrorValue = ErrorValueBadObject
			base.Reason = "truncated PCEP object header"
			return nil, base
		}

		objectClass := raw[offset]
		objectByte := raw[offset+1]
		objectType := objectByte >> 4
		reservedBits := objectByte & 0x0c
		processing := objectByte&0x02 != 0
		ignore := objectByte&0x01 != 0
		objectLength := binary.BigEndian.Uint16(raw[offset+2 : offset+4])

		if reservedBits != 0 {
			base.ErrorType = ErrorTypeInvalidObject
			base.ErrorValue = ErrorValueBadObject
			base.ObjectClass = objectClass
			base.ObjectType = objectType
			base.Reason = fmt.Sprintf("object class %d type %d has nonzero reserved bits",
				objectClass, objectType)
			return nil, base
		}
		if processing && ignore {
			base.ErrorType = ErrorTypeInvalidObject
			base.ErrorValue = ErrorValueBadObject
			base.ObjectClass = objectClass
			base.ObjectType = objectType
			base.Reason = fmt.Sprintf("object class %d type %d has both P and I set",
				objectClass, objectType)
			return nil, base
		}
		if objectLength < 4 || objectLength%4 != 0 {
			base.ErrorType = ErrorTypeInvalidObject
			base.ErrorValue = ErrorValueBadObject
			base.ObjectClass = objectClass
			base.ObjectType = objectType
			base.Reason = fmt.Sprintf("invalid object length %d for class %d type %d",
				objectLength, objectClass, objectType)
			return nil, base
		}
		if int(objectLength) > len(raw)-offset {
			base.ErrorType = ErrorTypeInvalidObject
			base.ErrorValue = ErrorValueBadObject
			base.ObjectClass = objectClass
			base.ObjectType = objectType
			base.Reason = fmt.Sprintf("object class %d type %d overruns message boundary",
				objectClass, objectType)
			return nil, base
		}

		if processing && !knownObject(objectClass, objectType) {
			base.ObjectClass = objectClass
			base.ObjectType = objectType
			if _, classKnown := knownObjectTypes[objectClass]; !classKnown {
				base.ErrorType = ErrorTypeUnknownObject
				base.ErrorValue = ErrorValueUnknownObjectClass
				base.Reason = fmt.Sprintf("unknown object class %d with P=1", objectClass)
			} else {
				base.ErrorType = ErrorTypeUnknownObject
				base.ErrorValue = ErrorValueUnknownObjectType
				base.Reason = fmt.Sprintf("unknown object class %d type %d with P=1",
					objectClass, objectType)
			}
			return nil, base
		}

		object := Object{
			Class:      objectClass,
			ObjectType: objectType,
			Processing: processing,
			Ignore:     ignore,
			Data:       raw[offset+4 : offset+int(objectLength)],
		}
		message.Objects = append(message.Objects, object)
		offset += int(objectLength)
	}

	return message, nil
}

func knownObject(class, objectType uint8) bool {
	types, ok := knownObjectTypes[class]
	if !ok {
		return false
	}
	_, ok = types[objectType]
	return ok
}
