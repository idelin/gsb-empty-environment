package sbe

import (
	"encoding/binary"
	"errors"
	"fmt"
	"math"
)

// Kind is the wire encoding family of a schema node.
type Kind uint8

const (
	KindInvalid Kind = iota
	KindBool
	KindInt8
	KindUint8
	KindInt16
	KindUint16
	KindInt32
	KindUint32
	KindInt64
	KindUint64
	KindFloat32
	KindFloat64
	KindChar
	KindBytes
	KindEnum
	KindSet
	KindComposite
)

// String returns the stable schema kind name.
func (k Kind) String() string {
	switch k {
	case KindBool:
		return "boolean"
	case KindInt8:
		return "int8"
	case KindUint8:
		return "uint8"
	case KindInt16:
		return "int16"
	case KindUint16:
		return "uint16"
	case KindInt32:
		return "int32"
	case KindUint32:
		return "uint32"
	case KindInt64:
		return "int64"
	case KindUint64:
		return "uint64"
	case KindFloat32:
		return "float32"
	case KindFloat64:
		return "float64"
	case KindChar:
		return "char"
	case KindBytes:
		return "bytes"
	case KindEnum:
		return "enum"
	case KindSet:
		return "bitset"
	case KindComposite:
		return "composite"
	default:
		return "invalid"
	}
}

func primitiveSize(kind Kind) (int, error) {
	switch kind {
	case KindBool, KindInt8, KindUint8, KindChar:
		return 1, nil
	case KindInt16, KindUint16:
		return 2, nil
	case KindInt32, KindUint32, KindFloat32:
		return 4, nil
	case KindInt64, KindUint64, KindFloat64:
		return 8, nil
	default:
		return 0, fmt.Errorf("sbe: kind %s has no fixed primitive size", kind)
	}
}

// EnumValue is one named enumerator.
type EnumValue struct {
	Name  string
	Value uint64
}

// Choice is one bit in a bitset. Bit is zero-based.
type Choice struct {
	Name string
	Bit  int
}

// Type describes a primitive, enum, bitset, fixed byte array, or composite.
type Type struct {
	Name string
	Kind Kind

	// Encoding is the underlying integer kind for KindEnum and KindSet.
	Encoding Kind

	// Length is the fixed byte count for KindBytes.
	Length int

	// Nullable enables the SBE null sentinel rule.
	Nullable bool
	NullRaw  uint64
	HasNull  bool

	EnumValues []EnumValue
	Choices    []Choice
	Members    []Field

	compiledSize int
}

// WireSize returns the compiled fixed encoded size.
func (t *Type) WireSize() int {
	if t == nil {
		return 0
	}
	return t.compiledSize
}

func (t *Type) compile() (int, error) {
	if t == nil {
		return 0, errors.New("sbe: nil type")
	}
	switch t.Kind {
	case KindBool, KindInt8, KindUint8, KindInt16, KindUint16,
		KindInt32, KindUint32, KindInt64, KindUint64,
		KindFloat32, KindFloat64, KindChar:
		size, err := primitiveSize(t.Kind)
		t.compiledSize = size
		return size, err
	case KindBytes:
		if t.Length <= 0 {
			return 0, fmt.Errorf("sbe: fixed bytes type %q requires Length > 0", t.Name)
		}
		t.compiledSize = t.Length
		return t.Length, nil
	case KindEnum, KindSet:
		size, err := primitiveSize(t.Encoding)
		if err != nil {
			return 0, fmt.Errorf("sbe: %s type %q has invalid encoding %s", t.Kind, t.Name, t.Encoding)
		}
		if t.Kind == KindEnum && len(t.EnumValues) == 0 {
			return 0, fmt.Errorf("sbe: enum type %q has no values", t.Name)
		}
		if t.Kind == KindSet {
			for _, choice := range t.Choices {
				if choice.Bit < 0 || choice.Bit >= size*8 {
					return 0, fmt.Errorf("sbe: bitset %q choice %q bit %d outside %d bytes", t.Name, choice.Name, choice.Bit, size)
				}
			}
		}
		t.compiledSize = size
		return size, nil
	case KindComposite:
		total, err := layoutFields(t.Members)
		if err != nil {
			return 0, fmt.Errorf("sbe: composite %q: %w", t.Name, err)
		}
		t.compiledSize = total
		return total, nil
	default:
		return 0, fmt.Errorf("sbe: unsupported type kind %d for %q", t.Kind, t.Name)
	}
}

func (t *Type) enumName(raw uint64) string {
	for _, value := range t.EnumValues {
		if value.Value == raw {
			return value.Name
		}
	}
	return ""
}

func (t *Type) appendChoiceNames(destination []string, raw uint64) []string {
	for _, choice := range t.Choices {
		if raw&(uint64(1)<<uint(choice.Bit)) != 0 {
			destination = append(destination, choice.Name)
		}
	}
	return destination
}

// Field is one fixed-layout root, group-entry, or composite member field.
type Field struct {
	ID           uint16
	Name         string
	Type         *Type
	SinceVersion uint16
	Nullable     bool
	NullRaw      uint64
	HasNullRaw   bool

	Offset int
	Size   int
}

// VarField is one length-prefixed variable-length data element.
type VarField struct {
	ID           uint16
	Name         string
	SinceVersion uint16
	LengthKind   Kind
	MaxLength    uint32
}

// Group is a recursive repeating group definition.
type Group struct {
	ID           uint16
	Name         string
	SinceVersion uint16

	BlockLengthKind Kind
	CountKind       Kind
	// MaxCount, when positive, rejects a wire count above this schema bound.
	MaxCount int

	Fields []Field
	Groups []*Group
	Data   []VarField

	BaseLength int
}

// Message is one SBE template.
type Message struct {
	ID           uint16
	Name         string
	SinceVersion uint16
	Fields       []Field
	Groups       []*Group
	Data         []VarField

	RootLength int
}

// Schema is a compiled SBE schema for one schema id.
type Schema struct {
	ID      uint16
	Name    string
	Version uint16
	Order   binary.ByteOrder

	Messages map[uint16]*Message
}

// NewSchema creates a schema with little-endian wire order and an empty message map.
func NewSchema(id uint16, name string, version uint16) *Schema {
	return &Schema{
		ID:       id,
		Name:     name,
		Version:  version,
		Order:    binary.LittleEndian,
		Messages: make(map[uint16]*Message),
	}
}

// AddMessage compiles and registers a message template.
func (s *Schema) AddMessage(message *Message) error {
	if s.Messages == nil {
		s.Messages = make(map[uint16]*Message)
	}
	if message == nil {
		return errors.New("sbe: cannot add nil message")
	}
	if message.ID == 0 {
		return errors.New("sbe: message id must be non-zero")
	}
	s.Messages[message.ID] = message
	return s.Compile()
}

// Compile calculates packed offsets and validates the complete schema tree.
func (s *Schema) Compile() error {
	if s == nil {
		return errors.New("sbe: nil schema")
	}
	if s.Order == nil {
		s.Order = binary.LittleEndian
	}
	if s.Messages == nil {
		s.Messages = make(map[uint16]*Message)
	}
	for id, message := range s.Messages {
		if message == nil {
			return fmt.Errorf("sbe: schema %d has nil message", s.ID)
		}
		if message.ID != id {
			return fmt.Errorf("sbe: message map key %d does not match id %d", id, message.ID)
		}
		if err := message.compile(); err != nil {
			return fmt.Errorf("sbe: message %q (template %d): %w", message.Name, message.ID, err)
		}
	}
	return nil
}

func (m *Message) compile() error {
	length, err := layoutFields(m.Fields)
	if err != nil {
		return err
	}
	m.RootLength = length
	for i := range m.Groups {
		if err := m.Groups[i].compile(); err != nil {
			return err
		}
	}
	for i := range m.Data {
		variable := &m.Data[i]
		if variable.LengthKind == KindInvalid {
			variable.LengthKind = KindUint32
		}
		if _, err := primitiveSize(variable.LengthKind); err != nil {
			return fmt.Errorf("variable data %q: %w", variable.Name, err)
		}
	}
	return nil
}

func (g *Group) compile() error {
	length, err := layoutFields(g.Fields)
	if err != nil {
		return err
	}
	g.BaseLength = length
	if g.BlockLengthKind == KindInvalid {
		g.BlockLengthKind = KindUint16
	}
	if g.CountKind == KindInvalid {
		g.CountKind = KindUint16
	}
	if _, err := primitiveSize(g.BlockLengthKind); err != nil {
		return fmt.Errorf("group %q block length: %w", g.Name, err)
	}
	if _, err := primitiveSize(g.CountKind); err != nil {
		return fmt.Errorf("group %q count: %w", g.Name, err)
	}
	for i := range g.Groups {
		if err := g.Groups[i].compile(); err != nil {
			return err
		}
	}
	for i := range g.Data {
		variable := &g.Data[i]
		if variable.LengthKind == KindInvalid {
			variable.LengthKind = KindUint32
		}
		if _, err := primitiveSize(variable.LengthKind); err != nil {
			return fmt.Errorf("group %q variable data %q: %w", g.Name, variable.Name, err)
		}
	}
	return nil
}

func layoutFields(fields []Field) (int, error) {
	offset := 0
	for i := range fields {
		field := &fields[i]
		if field.Type == nil {
			return 0, fmt.Errorf("field %q (id %d) has nil type", field.Name, field.ID)
		}
		size, err := field.Type.compile()
		if err != nil {
			return 0, fmt.Errorf("field %q: %w", field.Name, err)
		}
		field.Offset = offset
		field.Size = size
		offset += size
		if field.Nullable && !field.HasNullRaw {
			if sentinel, ok := defaultNullRawForType(field.Type); ok {
				field.NullRaw = sentinel
				field.HasNullRaw = true
			}
		}
	}
	return offset, nil
}

func defaultNullRawForType(typeDefinition *Type) (uint64, bool) {
	wireKind := typeDefinition.Kind
	if wireKind == KindEnum || wireKind == KindSet {
		wireKind = typeDefinition.Encoding
	}
	switch wireKind {
	case KindBool, KindUint8, KindChar:
		return math.MaxUint8, true
	case KindInt8:
		return 1 << 7, true
	case KindUint16:
		return math.MaxUint16, true
	case KindInt16:
		return 1 << 15, true
	case KindUint32:
		return math.MaxUint32, true
	case KindInt32:
		return 1 << 31, true
	case KindUint64:
		return math.MaxUint64, true
	case KindInt64:
		return 1 << 63, true
	case KindFloat32:
		return uint64(0x7fc00000), true
	case KindFloat64:
		return 0x7ff8000000000000, true
	default:
		return 0, false
	}
}

// RequiredLength returns the maximum fixed layout end for fields visible at version.
func RequiredLength(fields []Field, version uint16) int {
	required := 0
	for i := range fields {
		field := &fields[i]
		if field.SinceVersion <= version && field.Offset+field.Size > required {
			required = field.Offset + field.Size
		}
	}
	return required
}

// Registry resolves frame schema ids to compiled schemas.
type Registry struct {
	schemas map[uint16]*Schema
}

// NewRegistry creates an empty schema registry.
func NewRegistry() *Registry {
	return &Registry{schemas: make(map[uint16]*Schema)}
}

// Add compiles and registers a schema.
func (r *Registry) Add(schema *Schema) error {
	if r == nil {
		return errors.New("sbe: nil registry")
	}
	if schema == nil {
		return errors.New("sbe: nil schema")
	}
	if err := schema.Compile(); err != nil {
		return err
	}
	if r.schemas == nil {
		r.schemas = make(map[uint16]*Schema)
	}
	r.schemas[schema.ID] = schema
	return nil
}

// Schema returns the schema registered for id.
func (r *Registry) Schema(id uint16) (*Schema, bool) {
	if r == nil {
		return nil, false
	}
	schema, ok := r.schemas[id]
	return schema, ok
}
