package pcepsec

import "fmt"

// MessageType is the 8-bit PCEP message type in the common header.
type MessageType uint8

const (
	MsgOpen       MessageType = 1
	MsgKeepalive  MessageType = 2
	MsgPCReq      MessageType = 3
	MsgPCRep      MessageType = 4
	MsgPCNtf      MessageType = 5
	MsgPCErr      MessageType = 6
	MsgClose      MessageType = 7
	MsgPCRpt      MessageType = 10
	MsgPCUpd      MessageType = 11
	MsgPCInitiate MessageType = 12
)

func (m MessageType) String() string {
	switch m {
	case MsgOpen:
		return "Open"
	case MsgKeepalive:
		return "Keepalive"
	case MsgPCReq:
		return "PCReq"
	case MsgPCRep:
		return "PCRep"
	case MsgPCNtf:
		return "PCNtf"
	case MsgPCErr:
		return "PCErr"
	case MsgClose:
		return "Close"
	case MsgPCRpt:
		return "PCRpt"
	case MsgPCUpd:
		return "PCUpd"
	case MsgPCInitiate:
		return "PCInitiate"
	default:
		return fmt.Sprintf("MessageType(%d)", uint8(m))
	}
}

// Valid reports whether m is one of the message types accepted by this
// verifier.
func (m MessageType) Valid() bool {
	switch m {
	case MsgOpen, MsgKeepalive, MsgPCReq, MsgPCRep, MsgPCNtf, MsgPCErr, MsgClose,
		MsgPCRpt, MsgPCUpd, MsgPCInitiate:
		return true
	default:
		return false
	}
}

// Object is a decoded PCEP object. Data contains the object body, excluding
// the four-byte common object header.
type Object struct {
	Class      uint8
	ObjectType uint8
	Processing bool
	Ignore     bool
	Data       []byte
}

// Message is a decoded PCEP message. Raw is a private copy of the input frame,
// so object bodies remain stable after decoding.
type Message struct {
	Type    MessageType
	Length  uint16
	Raw     []byte
	Objects []Object
}

// FirstObject returns the first object matching class and objectType.
func (m *Message) FirstObject(class, objectType uint8) (Object, bool) {
	if m == nil {
		return Object{}, false
	}
	for _, object := range m.Objects {
		if object.Class == class && object.ObjectType == objectType {
			return object, true
		}
	}
	return Object{}, false
}

// ObjectsByClass returns all objects in the message with the given class.
func (m *Message) ObjectsByClass(class uint8) []Object {
	if m == nil {
		return nil
	}
	var result []Object
	for _, object := range m.Objects {
		if object.Class == class {
			result = append(result, object)
		}
	}
	return result
}

// Capabilities is the stateful capability negotiated in an OPEN object.
type Capabilities struct {
	Stateful bool
	Update   bool
	Initiate bool
	Sync     bool
}

// SessionInfo is an immutable snapshot of a PCEP session.
type SessionInfo struct {
	ID           string
	Tenant       string
	PCCID        string
	Opened       bool
	Capabilities Capabilities
	PendingSRP   int
	LSPs         int
}

// LSPRecord is an immutable snapshot of an LSP delegation-table entry.
type LSPRecord struct {
	Tenant           string
	PCCID            string
	SessionID        string
	PLSPID           uint32
	Delegated        bool
	PCEInitiated     bool
	SymbolicPathName string
}
