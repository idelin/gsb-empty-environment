package sbe

import (
	"encoding/binary"
	"encoding/xml"
	"fmt"
	"io"
	"strconv"
	"strings"
)

// ParseSchemaXML parses the common SBE 2.0 XML schema subset into a compiled
// Schema. It supports primitive types, named fixed arrays, enums, bitsets,
// composites, recursive groups, group dimensions, and length-prefixed data.
func ParseSchemaXML(data []byte) (*Schema, error) {
	var document xmlSchemaDocument
	if err := xml.Unmarshal(data, &document); err != nil {
		return nil, fmt.Errorf("sbe: parse schema XML: %w", err)
	}
	loader := &xmlSchemaLoader{
		document: &document,
		types:    make(map[string]*Type),
	}
	return loader.build()
}

// ParseSchemaXMLReader reads and parses an SBE XML schema.
func ParseSchemaXMLReader(reader io.Reader) (*Schema, error) {
	data, err := io.ReadAll(reader)
	if err != nil {
		return nil, fmt.Errorf("sbe: read schema XML: %w", err)
	}
	return ParseSchemaXML(data)
}

type xmlSchemaDocument struct {
	ID        uint16       `xml:"id,attr"`
	Version   uint16       `xml:"version,attr"`
	ByteOrder string       `xml:"byteOrder,attr"`
	Types     xmlTypes     `xml:"types"`
	Messages  []xmlMessage `xml:"message"`
}

type xmlTypes struct {
	Named      []xmlNamedType `xml:"type"`
	Enums      []xmlEnum      `xml:"enum"`
	Sets       []xmlSet       `xml:"set"`
	Composites []xmlComposite `xml:"composite"`
}

type xmlNamedType struct {
	Name          string `xml:"name,attr"`
	PrimitiveType string `xml:"primitiveType,attr"`
	Length        int    `xml:"length,attr"`
	Presence      string `xml:"presence,attr"`
	NullValue     string `xml:"nullValue,attr"`
}

type xmlEnum struct {
	Name         string         `xml:"name,attr"`
	EncodingType string         `xml:"encodingType,attr"`
	Presence     string         `xml:"presence,attr"`
	NullValue    string         `xml:"nullValue,attr"`
	Values       []xmlEnumValue `xml:"validValue"`
}

type xmlEnumValue struct {
	Name  string `xml:"name,attr"`
	Value string `xml:",chardata"`
}

type xmlSet struct {
	Name         string      `xml:"name,attr"`
	EncodingType string      `xml:"encodingType,attr"`
	Choices      []xmlChoice `xml:"choice"`
}

type xmlChoice struct {
	Name  string `xml:"name,attr"`
	Bit   int    `xml:"bit,attr"`
	Value string `xml:",chardata"`
}

type xmlComposite struct {
	Name  string         `xml:"name,attr"`
	Types []xmlNamedType `xml:"type"`
	Refs  []xmlReference `xml:"ref"`
}

type xmlReference struct {
	Name string `xml:"name,attr"`
}

type xmlMessage struct {
	ID           uint16     `xml:"id,attr"`
	Name         string     `xml:"name,attr"`
	SinceVersion uint16     `xml:"sinceVersion,attr"`
	Fields       []xmlField `xml:"field"`
	Groups       []xmlGroup `xml:"group"`
	Data         []xmlData  `xml:"data"`
}

type xmlField struct {
	ID           uint16 `xml:"id,attr"`
	Name         string `xml:"name,attr"`
	Type         string `xml:"type,attr"`
	SinceVersion uint16 `xml:"sinceVersion,attr"`
	Presence     string `xml:"presence,attr"`
	NullValue    string `xml:"nullValue,attr"`
}

type xmlData struct {
	ID           uint16 `xml:"id,attr"`
	Name         string `xml:"name,attr"`
	Type         string `xml:"type,attr"`
	SinceVersion uint16 `xml:"sinceVersion,attr"`
}

type xmlGroup struct {
	ID           uint16     `xml:"id,attr"`
	Name         string     `xml:"name,attr"`
	SinceVersion uint16     `xml:"sinceVersion,attr"`
	Dimensions   string     `xml:"dimensions,attr"`
	Fields       []xmlField `xml:"field"`
	Groups       []xmlGroup `xml:"group"`
	Data         []xmlData  `xml:"data"`
}

type xmlSchemaLoader struct {
	document *xmlSchemaDocument
	types    map[string]*Type
}

func (l *xmlSchemaLoader) build() (*Schema, error) {
	for _, named := range l.document.Types.Named {
		typeDefinition, err := l.namedType(named)
		if err != nil {
			return nil, err
		}
		l.types[named.Name] = typeDefinition
	}
	for _, enumDefinition := range l.document.Types.Enums {
		encoding, _ := xmlKind(enumDefinition.EncodingType)
		if encoding == KindInvalid {
			encoding = KindUint8
		}
		typeDefinition := &Type{Name: enumDefinition.Name, Kind: KindEnum, Encoding: encoding}
		for _, value := range enumDefinition.Values {
			raw, err := parseXMLRaw(value.Value)
			if err != nil {
				return nil, fmt.Errorf("sbe: enum %q value %q: %w", enumDefinition.Name, value.Name, err)
			}
			typeDefinition.EnumValues = append(typeDefinition.EnumValues, EnumValue{Name: value.Name, Value: raw})
		}
		applyXMLNull(typeDefinition, enumDefinition.Presence, enumDefinition.NullValue)
		l.types[enumDefinition.Name] = typeDefinition
	}
	for _, setDefinition := range l.document.Types.Sets {
		encoding, _ := xmlKind(setDefinition.EncodingType)
		if encoding == KindInvalid {
			encoding = KindUint8
		}
		typeDefinition := &Type{Name: setDefinition.Name, Kind: KindSet, Encoding: encoding}
		for _, choice := range setDefinition.Choices {
			bit := choice.Bit
			if bit == 0 && strings.TrimSpace(choice.Value) != "" {
				raw, err := parseXMLRaw(choice.Value)
				if err != nil {
					return nil, fmt.Errorf("sbe: set %q choice %q bit: %w", setDefinition.Name, choice.Name, err)
				}
				bit = int(raw)
			}
			typeDefinition.Choices = append(typeDefinition.Choices, Choice{Name: choice.Name, Bit: bit})
		}
		l.types[setDefinition.Name] = typeDefinition
	}
	for _, composite := range l.document.Types.Composites {
		l.types[composite.Name] = &Type{Name: composite.Name, Kind: KindComposite}
	}
	for _, composite := range l.document.Types.Composites {
		typeDefinition := l.types[composite.Name]
		members, err := l.compositeMembers(composite)
		if err != nil {
			return nil, err
		}
		typeDefinition.Members = members
	}

	schema := NewSchema(l.document.ID, "xml-schema", l.document.Version)
	if strings.EqualFold(strings.TrimSpace(l.document.ByteOrder), "bigEndian") {
		schema.Order = binary.BigEndian
	}
	for _, messageXML := range l.document.Messages {
		message, err := l.message(messageXML)
		if err != nil {
			return nil, err
		}
		schema.Messages[message.ID] = message
	}
	if err := schema.Compile(); err != nil {
		return nil, err
	}
	return schema, nil
}

func (l *xmlSchemaLoader) namedType(named xmlNamedType) (*Type, error) {
	kind, ok := xmlKind(named.PrimitiveType)
	if !ok {
		return nil, fmt.Errorf("sbe: type %q has unsupported primitiveType %q", named.Name, named.PrimitiveType)
	}
	typeDefinition := &Type{Name: named.Name, Kind: kind}
	if named.Length > 0 && (kind == KindChar || kind == KindUint8) {
		typeDefinition.Kind = KindBytes
		typeDefinition.Length = named.Length
	}
	applyXMLNull(typeDefinition, named.Presence, named.NullValue)
	return typeDefinition, nil
}

func applyXMLNull(typeDefinition *Type, presence, nullValue string) {
	if strings.EqualFold(strings.TrimSpace(presence), "optional") {
		typeDefinition.Nullable = true
	}
	if strings.TrimSpace(nullValue) != "" {
		raw, err := parseXMLRaw(nullValue)
		if err == nil {
			typeDefinition.NullRaw = raw
			typeDefinition.HasNull = true
			typeDefinition.Nullable = true
		}
	}
}

func (l *xmlSchemaLoader) compositeMembers(composite xmlComposite) ([]Field, error) {
	members := make([]Field, 0, len(composite.Types)+len(composite.Refs))
	for _, member := range composite.Types {
		typeDefinition, err := l.namedType(member)
		if err != nil {
			return nil, fmt.Errorf("composite %q member %q: %w", composite.Name, member.Name, err)
		}
		field := Field{Name: member.Name, Type: typeDefinition}
		if strings.EqualFold(member.Presence, "optional") {
			field.Nullable = true
		}
		if member.NullValue != "" {
			raw, err := parseXMLRaw(member.NullValue)
			if err != nil {
				return nil, err
			}
			field.Nullable = true
			field.HasNullRaw = true
			field.NullRaw = raw
		}
		members = append(members, field)
	}
	for _, reference := range composite.Refs {
		typeDefinition, err := l.resolveType(reference.Name)
		if err != nil {
			return nil, fmt.Errorf("composite %q ref %q: %w", composite.Name, reference.Name, err)
		}
		members = append(members, Field{Name: reference.Name, Type: typeDefinition})
	}
	return members, nil
}

func (l *xmlSchemaLoader) message(messageXML xmlMessage) (*Message, error) {
	message := &Message{
		ID:           messageXML.ID,
		Name:         messageXML.Name,
		SinceVersion: messageXML.SinceVersion,
	}
	for _, fieldXML := range messageXML.Fields {
		field, err := l.field(fieldXML)
		if err != nil {
			return nil, fmt.Errorf("message %q field %q: %w", messageXML.Name, fieldXML.Name, err)
		}
		message.Fields = append(message.Fields, field)
	}
	for _, groupXML := range messageXML.Groups {
		group, err := l.group(groupXML)
		if err != nil {
			return nil, fmt.Errorf("message %q group %q: %w", messageXML.Name, groupXML.Name, err)
		}
		message.Groups = append(message.Groups, group)
	}
	for _, dataXML := range messageXML.Data {
		variable, err := l.data(dataXML)
		if err != nil {
			return nil, fmt.Errorf("message %q data %q: %w", messageXML.Name, dataXML.Name, err)
		}
		message.Data = append(message.Data, variable)
	}
	return message, nil
}

func (l *xmlSchemaLoader) group(groupXML xmlGroup) (*Group, error) {
	group := &Group{
		ID:           groupXML.ID,
		Name:         groupXML.Name,
		SinceVersion: groupXML.SinceVersion,
	}
	for _, fieldXML := range groupXML.Fields {
		field, err := l.field(fieldXML)
		if err != nil {
			return nil, err
		}
		group.Fields = append(group.Fields, field)
	}
	for _, childXML := range groupXML.Groups {
		child, err := l.group(childXML)
		if err != nil {
			return nil, err
		}
		group.Groups = append(group.Groups, child)
	}
	for _, dataXML := range groupXML.Data {
		variable, err := l.data(dataXML)
		if err != nil {
			return nil, err
		}
		group.Data = append(group.Data, variable)
	}
	if groupXML.Dimensions != "" {
		l.applyDimensions(group, groupXML.Dimensions)
	}
	return group, nil
}

func (l *xmlSchemaLoader) applyDimensions(group *Group, dimensionsName string) {
	dimensions, ok := l.types[dimensionsName]
	if !ok || dimensions.Kind != KindComposite {
		return
	}
	for _, member := range dimensions.Members {
		switch strings.ToLower(member.Name) {
		case "blocklength":
			group.BlockLengthKind = member.Type.Kind
		case "numingroup", "count":
			group.CountKind = member.Type.Kind
		}
	}
}

func (l *xmlSchemaLoader) field(fieldXML xmlField) (Field, error) {
	typeDefinition, err := l.resolveType(fieldXML.Type)
	if err != nil {
		return Field{}, err
	}
	field := Field{
		ID:           fieldXML.ID,
		Name:         fieldXML.Name,
		Type:         typeDefinition,
		SinceVersion: fieldXML.SinceVersion,
	}
	if strings.EqualFold(strings.TrimSpace(fieldXML.Presence), "optional") {
		field.Nullable = true
	}
	if strings.TrimSpace(fieldXML.NullValue) != "" {
		raw, err := parseXMLRaw(fieldXML.NullValue)
		if err != nil {
			return Field{}, err
		}
		field.Nullable = true
		field.HasNullRaw = true
		field.NullRaw = raw
	} else if !field.Nullable && typeDefinition.Nullable {
		field.Nullable = true
		field.NullRaw = typeDefinition.NullRaw
		field.HasNullRaw = typeDefinition.HasNull
	}
	return field, nil
}

func (l *xmlSchemaLoader) data(dataXML xmlData) (VarField, error) {
	variable := VarField{
		ID:           dataXML.ID,
		Name:         dataXML.Name,
		SinceVersion: dataXML.SinceVersion,
		LengthKind:   KindUint32,
	}
	if strings.TrimSpace(dataXML.Type) == "" {
		return variable, nil
	}
	typeDefinition, ok := l.types[dataXML.Type]
	if !ok {
		if kind, ok := xmlKind(dataXML.Type); ok {
			variable.LengthKind = kind
			return variable, nil
		}
		return variable, fmt.Errorf("unknown variable data type %q", dataXML.Type)
	}
	if typeDefinition.Kind == KindComposite {
		for _, member := range typeDefinition.Members {
			if strings.EqualFold(member.Name, "length") {
				variable.LengthKind = member.Type.Kind
				break
			}
		}
		return variable, nil
	}
	if _, err := primitiveSize(typeDefinition.Kind); err == nil {
		variable.LengthKind = typeDefinition.Kind
	}
	return variable, nil
}

func (l *xmlSchemaLoader) resolveType(name string) (*Type, error) {
	if typeDefinition, ok := l.types[name]; ok {
		return typeDefinition, nil
	}
	if kind, ok := xmlKind(name); ok {
		return &Type{Name: name, Kind: kind}, nil
	}
	return nil, fmt.Errorf("unknown type %q", name)
}

func xmlKind(raw string) (Kind, bool) {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "bool", "boolean":
		return KindBool, true
	case "int8":
		return KindInt8, true
	case "uint8":
		return KindUint8, true
	case "int16":
		return KindInt16, true
	case "uint16":
		return KindUint16, true
	case "int32":
		return KindInt32, true
	case "uint32":
		return KindUint32, true
	case "int64":
		return KindInt64, true
	case "uint64":
		return KindUint64, true
	case "float32":
		return KindFloat32, true
	case "float64":
		return KindFloat64, true
	case "char":
		return KindChar, true
	default:
		return KindInvalid, false
	}
}

func parseXMLRaw(text string) (uint64, error) {
	text = strings.TrimSpace(text)
	if text == "" {
		return 0, nil
	}
	if signed, err := strconv.ParseInt(text, 0, 64); err == nil {
		return uint64(signed), nil
	}
	unsigned, err := strconv.ParseUint(text, 0, 64)
	if err != nil {
		return 0, err
	}
	return unsigned, nil
}
