package sbe

import "math"

// EventKind identifies the kind of a recorded event.
type EventKind uint8

const (
	EventMessage EventKind = iota + 1
	EventMessageEnd
	EventField
	EventGroup
	EventExtension
	EventVarData
)

// GroupPhase identifies the lifecycle point represented by a group event.
type GroupPhase uint8

const (
	GroupBegin GroupPhase = iota + 1
	GroupEntryBegin
	GroupEntryEnd
	GroupEnd
)

// Frame is the fixed eight-byte SBE message header.
type Frame struct {
	Offset      int64
	BlockLength uint16
	TemplateID  uint16
	SchemaID    uint16
	Version     uint16
	HeaderSize  int
}

// FieldEvent contains one decoded fixed-layout field.
type FieldEvent struct {
	Path     string
	Name     string
	TypeName string
	Enum     string

	// Bytes owns its backing array for fixed byte arrays.
	Bytes []byte

	// Bits contains set bitset choice names in schema declaration order.
	Bits []string

	Offset int64
	U64    uint64
	Size   int
	ID     uint16
	Kind   Kind
	Null   bool
}

// Int64 returns the signed two's-complement value for signed integer kinds.
func (f FieldEvent) Int64() int64 {
	switch f.Kind {
	case KindInt8:
		return int64(int8(f.U64))
	case KindInt16:
		return int64(int16(f.U64))
	case KindInt32:
		return int64(int32(f.U64))
	case KindInt64:
		return int64(f.U64)
	default:
		return 0
	}
}

// Float64 returns the decoded floating-point value.
func (f FieldEvent) Float64() float64 {
	switch f.Kind {
	case KindFloat32:
		return float64(math.Float32frombits(uint32(f.U64)))
	case KindFloat64:
		return math.Float64frombits(f.U64)
	default:
		return 0
	}
}

// Bool returns the decoded boolean value.
func (f FieldEvent) Bool() bool { return f.U64 != 0 }

// Char returns the one-byte character as a string.
func (f FieldEvent) Char() string { return string(rune(f.U64)) }

// Value returns the decoded field as a Go value. Null fields return nil.
func (f FieldEvent) Value() any {
	if f.Null {
		return nil
	}
	switch f.Kind {
	case KindBool:
		return f.Bool()
	case KindInt8, KindInt16, KindInt32, KindInt64:
		return f.Int64()
	case KindUint8, KindUint16, KindUint32, KindUint64, KindEnum, KindSet:
		return f.U64
	case KindFloat32, KindFloat64:
		return f.Float64()
	case KindChar:
		return f.Char()
	case KindBytes:
		return append([]byte(nil), f.Bytes...)
	case KindComposite:
		return nil
	default:
		return f.U64
	}
}

// GroupEvent describes a group header or one entry boundary.
type GroupEvent struct {
	Path         string
	Phase        GroupPhase
	Offset       int64
	HeaderOffset int64
	EntryOffset  int64
	EntryEnd     int64
	BlockLength  int
	Count        int
	HeaderSize   int
	EntryIndex   int
	Depth        int
	ID           uint16
	Name         string
}

// ExtensionEvent describes skipped forward-version extension bytes.
type ExtensionEvent struct {
	Scope        string
	Offset       int64
	Length       int
	BaseLength   int
	ActualLength int
}

// VarEvent contains one complete variable-length data element.
type VarEvent struct {
	Path         string
	Data         []byte
	LengthOffset int64
	DataOffset   int64
	Length       int
	ID           uint16
	Name         string
	LengthKind   Kind
}

// Clone returns a deep-owned copy of a field event, including byte and bitset
// slices. Scalar fields and schema strings are copied by value.
func (f FieldEvent) Clone() FieldEvent {
	clone := f
	if f.Bytes != nil {
		clone.Bytes = append(make([]byte, 0, len(f.Bytes)), f.Bytes...)
	}
	if f.Bits != nil {
		clone.Bits = append(make([]string, 0, len(f.Bits)), f.Bits...)
	}
	return clone
}

// Clone returns a deep-owned copy of variable data.
func (v VarEvent) Clone() VarEvent {
	clone := v
	if v.Data != nil {
		clone.Data = append(make([]byte, 0, len(v.Data)), v.Data...)
	}
	return clone
}

// Handler receives decoded SBE events. Payload pointers are borrowed from the
// decoder and are valid only for the duration of the callback; copy any data
// or slice contents that must outlive the call, including FieldEvent.Bytes,
// FieldEvent.Bits, and VarEvent.Data. Use Clone for a deep-owned copy.
// Implementations may embed
// BaseHandler and override only the event kinds they need.
type Handler interface {
	OnMessage(frame *Frame) error
	OnMessageEnd(frame *Frame, endOffset int64) error
	OnField(field *FieldEvent) error
	OnGroup(group *GroupEvent) error
	OnExtension(extension *ExtensionEvent) error
	OnVarData(data *VarEvent) error
}

// BaseHandler provides no-op implementations for every Handler callback.
type BaseHandler struct{}

// OnMessage implements Handler.
func (BaseHandler) OnMessage(*Frame) error { return nil }

// OnMessageEnd implements Handler.
func (BaseHandler) OnMessageEnd(*Frame, int64) error { return nil }

// OnField implements Handler.
func (BaseHandler) OnField(*FieldEvent) error { return nil }

// OnGroup implements Handler.
func (BaseHandler) OnGroup(*GroupEvent) error { return nil }

// OnExtension implements Handler.
func (BaseHandler) OnExtension(*ExtensionEvent) error { return nil }

// OnVarData implements Handler.
func (BaseHandler) OnVarData(*VarEvent) error { return nil }
