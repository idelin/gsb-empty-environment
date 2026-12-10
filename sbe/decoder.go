package sbe

import (
	"errors"
	"io"
)

// Options controls decoder safety bounds and buffering.
type Options struct {
	// BufferSize is the internal read window size. Zero uses 64 KiB.
	BufferSize int
	// IncludePaths populates human-readable FieldEvent.Path and GroupEvent.Path.
	// Disabling it removes per-field string allocations for maximum throughput.
	IncludePaths bool
	// MaxDepth is the maximum number of nested repeating-group levels.
	MaxDepth int
	// MaxGroupCount rejects a group count above this safety bound.
	MaxGroupCount int
	// MaxVarBytes rejects a variable-data length above this size. Zero uses 32 MiB.
	// A negative value disables the bound.
	MaxVarBytes int
}

// DefaultOptions returns the production-safe defaults.
func DefaultOptions() Options {
	return Options{
		BufferSize:    64 << 10,
		IncludePaths:  false,
		MaxDepth:      64,
		MaxGroupCount: 1 << 20,
		MaxVarBytes:   32 << 20,
	}
}

// Option configures a decoder or stream parser.
type Option func(*Options)

// WithBufferSize sets the cursor read window.
func WithBufferSize(size int) Option {
	return func(options *Options) { options.BufferSize = size }
}

// WithPaths controls human-readable path strings on events.
func WithPaths(enabled bool) Option {
	return func(options *Options) { options.IncludePaths = enabled }
}

// WithMaxDepth sets the maximum nested group depth.
func WithMaxDepth(depth int) Option {
	return func(options *Options) { options.MaxDepth = depth }
}

// WithMaxGroupCount sets the maximum accepted entries in one group header.
func WithMaxGroupCount(count int) Option {
	return func(options *Options) { options.MaxGroupCount = count }
}

// WithMaxVarBytes sets the maximum accepted variable-data byte length.
func WithMaxVarBytes(bytes int) Option {
	return func(options *Options) { options.MaxVarBytes = bytes }
}

type decoder struct {
	cursor   *cursor
	registry *Registry
	options  Options
	handler  Handler

	frame    Frame
	field    FieldEvent
	group    GroupEvent
	skip     ExtensionEvent
	variable VarEvent
	payload  []byte
	bits     []string

	cachedSchemaID   uint16
	cachedTemplateID uint16
	cachedSchema     *Schema
	cachedMessage    *Message
}

// Decode parses a complete SBE stream from r using one schema. Events are
// delivered synchronously to handler. Arbitrary Reader segmentation is handled
// by the offset-aware cursor.
func Decode(r io.Reader, schema *Schema, handler Handler, options ...Option) error {
	if schema == nil {
		return newParseError(ErrSchema, 0, "nil schema")
	}
	if err := schema.Compile(); err != nil {
		return err
	}
	registry := NewRegistry()
	if err := registry.Add(schema); err != nil {
		return err
	}
	return DecodeRegistry(r, registry, handler, options...)
}

// DecodeRegistry parses a stream whose frame schema ids select registered schemas.
func DecodeRegistry(r io.Reader, registry *Registry, handler Handler, options ...Option) error {
	if r == nil {
		return newParseError(ErrSchema, 0, "nil reader")
	}
	if registry == nil {
		return newParseError(ErrSchema, 0, "nil schema registry")
	}
	if handler == nil {
		return newParseError(ErrSchema, 0, "nil event handler")
	}

	opts := DefaultOptions()
	for _, option := range options {
		option(&opts)
	}
	if opts.BufferSize < 16 {
		opts.BufferSize = DefaultOptions().BufferSize
	}
	if opts.MaxDepth <= 0 {
		opts.MaxDepth = DefaultOptions().MaxDepth
	}
	if opts.MaxGroupCount < 0 {
		opts.MaxGroupCount = DefaultOptions().MaxGroupCount
	}
	if opts.MaxVarBytes == 0 {
		opts.MaxVarBytes = DefaultOptions().MaxVarBytes
	}

	d := &decoder{
		cursor:   newCursor(r, nil, opts.BufferSize),
		registry: registry,
		options:  opts,
		handler:  handler,
	}
	return d.run()
}

func (d *decoder) run() error {
	for {
		messageOffset := d.cursor.Offset()
		if err := d.readFrame(); err != nil {
			var parseErr *ParseError
			if errors.As(err, &parseErr) &&
				parseErr.Category == ErrTruncated &&
				parseErr.Offset == messageOffset {
				return nil
			}
			return err
		}

		frame := &d.frame
		if d.cachedSchema == nil || d.cachedSchemaID != frame.SchemaID {
			schema, ok := d.registry.Schema(frame.SchemaID)
			if !ok {
				return newParseError(ErrUnknownSchema, messageOffset+4,
					"no schema registered for schema id %d", frame.SchemaID)
			}
			d.cachedSchemaID = frame.SchemaID
			d.cachedSchema = schema
			d.cachedTemplateID = 0
			d.cachedMessage = nil
			d.cursor.SetOrder(schema.Order)
		}
		schema := d.cachedSchema
		if d.cachedMessage == nil || d.cachedTemplateID != frame.TemplateID {
			message, ok := schema.Messages[frame.TemplateID]
			if !ok {
				return newParseError(ErrUnknownTemplate, messageOffset+2,
					"schema %d has no template %d", frame.SchemaID, frame.TemplateID)
			}
			d.cachedTemplateID = frame.TemplateID
			d.cachedMessage = message
		}
		message := d.cachedMessage

		if err := d.parseMessage(schema, message, frame, messageOffset); err != nil {
			return err
		}
	}
}

func (d *decoder) readFrame() error {
	offset := d.cursor.Offset()
	blockLength, err := d.cursor.u16()
	if err != nil {
		return err
	}
	templateID, err := d.cursor.u16()
	if err != nil {
		return err
	}
	schemaID, err := d.cursor.u16()
	if err != nil {
		return err
	}
	version, err := d.cursor.u16()
	if err != nil {
		return err
	}
	d.frame = Frame{
		Offset:      offset,
		BlockLength: blockLength,
		TemplateID:  templateID,
		SchemaID:    schemaID,
		Version:     version,
		HeaderSize:  8,
	}
	return nil
}

func (d *decoder) parseMessage(schema *Schema, message *Message, frame *Frame, messageOffset int64) error {
	rootStart := d.cursor.Offset()
	requiredRoot := message.RootLength
	if frame.Version < schema.Version {
		requiredRoot = RequiredLength(message.Fields, frame.Version)
	}
	if int(frame.BlockLength) < requiredRoot {
		return newParseError(ErrBlockTooSmall, messageOffset,
			"frame blockLength %d is smaller than root base length %d for version %d",
			frame.BlockLength, requiredRoot, frame.Version)
	}

	if err := d.handler.OnMessage(&d.frame); err != nil {
		return err
	}

	messagePath := d.joinPath("", message.Name)
	if d.options.IncludePaths && messagePath == "" {
		messagePath = "message"
	}
	if err := d.parseFields(message.Fields, frame.Version, rootStart, messagePath); err != nil {
		return err
	}

	rootEnd := rootStart + int64(frame.BlockLength)
	if err := d.skipBlockExtension("root", messagePath, rootStart, requiredRoot, int(frame.BlockLength), rootEnd); err != nil {
		return err
	}

	for i := range message.Groups {
		group := message.Groups[i]
		if group.SinceVersion > frame.Version {
			continue
		}
		groupPath := d.joinPath(messagePath, group.Name)
		if err := d.parseGroup(group, frame.Version, schema.Version, 1, groupPath); err != nil {
			return err
		}
	}

	for i := range message.Data {
		variable := message.Data[i]
		if variable.SinceVersion > frame.Version {
			continue
		}
		if err := d.parseVarData(&variable, frame.Version, messagePath); err != nil {
			return err
		}
	}

	return d.handler.OnMessageEnd(&d.frame, d.cursor.Offset())
}

func (d *decoder) parseFields(fields []Field, version uint16, base int64, prefix string) error {
	for i := range fields {
		field := &fields[i]
		if field.SinceVersion > version {
			continue
		}
		target := base + int64(field.Offset)
		if d.cursor.Offset() < target {
			if err := d.cursor.skip(target - d.cursor.Offset()); err != nil {
				return err
			}
		}

		if err := d.readField(field, target, prefix); err != nil {
			return err
		}
		if err := d.handler.OnField(&d.field); err != nil {
			return err
		}

		if field.Type != nil && field.Type.Kind == KindComposite {
			if err := d.parseFields(field.Type.Members, version, target, d.field.Path); err != nil {
				return err
			}
		}
	}
	return nil
}

func (d *decoder) readField(field *Field, offset int64, prefix string) error {
	path := ""
	if d.options.IncludePaths {
		path = joinPath(prefix, field.Name)
	}
	event := &d.field
	event.Path = path
	event.Name = field.Name
	event.TypeName = field.Type.Name
	event.Enum = ""
	event.Bytes = nil
	event.Bits = nil
	event.Offset = offset
	event.U64 = 0
	event.Size = field.Size
	event.ID = field.ID
	event.Kind = field.Type.Kind
	event.Null = false

	wireKind := field.Type.Kind
	if wireKind == KindEnum || wireKind == KindSet {
		wireKind = field.Type.Encoding
	}

	var raw uint64
	switch wireKind {
	case KindComposite:
		return nil
	case KindBool, KindInt8, KindUint8, KindChar:
		value, err := d.cursor.u8()
		if err != nil {
			return err
		}
		raw = uint64(value)
	case KindInt16, KindUint16:
		value, err := d.cursor.u16()
		if err != nil {
			return err
		}
		raw = uint64(value)
	case KindInt32, KindUint32, KindFloat32:
		value, err := d.cursor.u32()
		if err != nil {
			return err
		}
		raw = uint64(value)
	case KindInt64, KindUint64, KindFloat64:
		value, err := d.cursor.u64()
		if err != nil {
			return err
		}
		raw = value
	case KindBytes:
		event.Bytes = d.payloadBuffer(field.Type.Length)
		if err := d.cursor.readFull(event.Bytes); err != nil {
			return err
		}
	default:
		return newParseError(ErrSchema, offset, "field %q has unsupported wire kind %s", field.Name, wireKind)
	}

	event.U64 = raw
	event.Null = field.Nullable && field.HasNullRaw && raw == field.NullRaw

	if field.Type.Kind == KindEnum && !event.Null {
		event.Enum = field.Type.enumName(raw)
	}
	if field.Type.Kind == KindSet && !event.Null {
		d.bits = field.Type.appendChoiceNames(d.bits[:0], raw)
		event.Bits = d.bits
	}
	return nil
}

func (d *decoder) payloadBuffer(length int) []byte {
	if cap(d.payload) < length {
		d.payload = make([]byte, length)
	}
	return d.payload[:length]
}

func (d *decoder) skipBlockExtension(scope, path string, blockStart int64, baseLength, actualLength int, blockEnd int64) error {
	current := d.cursor.Offset()
	if current > blockEnd {
		return newParseError(ErrBlockTooSmall, blockStart,
			"%s block layout consumed %d bytes beyond declared block end %d", scope, current-blockStart, actualLength)
	}
	if current == blockEnd {
		return nil
	}
	offset := current
	length := int(blockEnd - current)
	d.skip = ExtensionEvent{
		Scope:        scope,
		Offset:       offset,
		Length:       length,
		BaseLength:   baseLength,
		ActualLength: actualLength,
	}
	if err := d.handler.OnExtension(&d.skip); err != nil {
		return err
	}
	return d.cursor.skip(blockEnd - current)
}

func (d *decoder) parseGroup(group *Group, version uint16, schemaVersion uint16, depth int, groupPath string) error {
	headerOffset := d.cursor.Offset()
	if depth > d.options.MaxDepth {
		return newParseError(ErrDepthLimit, headerOffset,
			"group %q nesting depth %d exceeds maximum %d", group.Name, depth, d.options.MaxDepth)
	}

	blockRaw, err := d.cursor.readUint(group.BlockLengthKind)
	if err != nil {
		return err
	}
	blockLength := int(blockRaw)
	blockSize, _ := primitiveSize(group.BlockLengthKind)

	countRaw, err := d.cursor.readUint(group.CountKind)
	if err != nil {
		return err
	}
	count := int(countRaw)
	countOffset := headerOffset + int64(blockSize)
	countSize, _ := primitiveSize(group.CountKind)

	if count > d.options.MaxGroupCount {
		return newParseError(ErrGroupCountOutOfRange, countOffset,
			"group %q count %d exceeds maximum %d", group.Name, count, d.options.MaxGroupCount)
	}
	if group.MaxCount > 0 && count > group.MaxCount {
		return newParseError(ErrGroupCountOutOfRange, countOffset,
			"group %q count %d exceeds schema maximum %d", group.Name, count, group.MaxCount)
	}

	requiredEntry := group.BaseLength
	if version < schemaVersion {
		requiredEntry = RequiredLength(group.Fields, version)
	}
	if blockLength < requiredEntry {
		return newParseError(ErrBlockTooSmall, headerOffset,
			"group %q blockLength %d is smaller than base entry length %d for version %d",
			group.Name, blockLength, requiredEntry, version)
	}

	headerSize := blockSize + countSize
	groupEvent := d.prepareGroupEvent(group, depth, headerOffset, blockLength, count, headerSize, groupPath)
	groupEvent.Phase = GroupBegin
	groupEvent.Offset = headerOffset
	if err := d.handler.OnGroup(groupEvent); err != nil {
		return err
	}

	for entryIndex := 0; entryIndex < count; entryIndex++ {
		entryOffset := d.cursor.Offset()
		entryPath := d.indexPath(groupPath, entryIndex)
		groupEvent = d.prepareGroupEvent(group, depth, headerOffset, blockLength, count, headerSize, entryPath)
		groupEvent.Phase = GroupEntryBegin
		groupEvent.Offset = entryOffset
		groupEvent.EntryIndex = entryIndex
		groupEvent.EntryOffset = entryOffset
		if err := d.handler.OnGroup(groupEvent); err != nil {
			return err
		}

		if err := d.parseFields(group.Fields, version, entryOffset, entryPath); err != nil {
			return err
		}

		entryFixedEnd := entryOffset + int64(blockLength)
		if err := d.skipBlockExtension("group-entry", entryPath, entryOffset, requiredEntry, blockLength, entryFixedEnd); err != nil {
			return err
		}

		for i := range group.Groups {
			child := group.Groups[i]
			if child.SinceVersion > version {
				continue
			}
			childPath := d.joinPath(entryPath, child.Name)
			if err := d.parseGroup(child, version, schemaVersion, depth+1, childPath); err != nil {
				return err
			}
		}

		for i := range group.Data {
			variable := group.Data[i]
			if variable.SinceVersion > version {
				continue
			}
			if err := d.parseVarData(&variable, version, entryPath); err != nil {
				return err
			}
		}

		entryEnd := d.cursor.Offset()
		groupEvent = d.prepareGroupEvent(group, depth, headerOffset, blockLength, count, headerSize, entryPath)
		groupEvent.Phase = GroupEntryEnd
		groupEvent.Offset = entryEnd
		groupEvent.EntryIndex = entryIndex
		groupEvent.EntryOffset = entryOffset
		groupEvent.EntryEnd = entryEnd
		if err := d.handler.OnGroup(groupEvent); err != nil {
			return err
		}
	}

	groupEnd := d.cursor.Offset()
	groupEvent = d.prepareGroupEvent(group, depth, headerOffset, blockLength, count, headerSize, groupPath)
	groupEvent.Phase = GroupEnd
	groupEvent.Offset = groupEnd
	return d.handler.OnGroup(groupEvent)
}

func (d *decoder) prepareGroupEvent(group *Group, depth int, headerOffset int64, blockLength, count, headerSize int, path string) *GroupEvent {
	event := &d.group
	event.Path = path
	event.Phase = 0
	event.Offset = 0
	event.HeaderOffset = headerOffset
	event.EntryOffset = 0
	event.EntryEnd = 0
	event.BlockLength = blockLength
	event.Count = count
	event.HeaderSize = headerSize
	event.EntryIndex = 0
	event.Depth = depth
	event.ID = group.ID
	event.Name = group.Name
	return event
}

func (d *decoder) parseVarData(variable *VarField, version uint16, prefix string) error {
	lengthOffset := d.cursor.Offset()
	lengthRaw, err := d.cursor.readUint(variable.LengthKind)
	if err != nil {
		return err
	}
	length := int(lengthRaw)
	if variable.MaxLength > 0 && uint64(length) > uint64(variable.MaxLength) {
		return newParseError(ErrInvalidLength, lengthOffset,
			"variable data %q length %d exceeds schema maximum %d", variable.Name, length, variable.MaxLength)
	}
	if d.options.MaxVarBytes >= 0 && length > d.options.MaxVarBytes {
		return newParseError(ErrInvalidLength, lengthOffset,
			"variable data %q length %d exceeds decoder maximum %d", variable.Name, length, d.options.MaxVarBytes)
	}

	dataOffset := d.cursor.Offset()
	data := d.payloadBuffer(length)
	if err := d.cursor.readFull(data); err != nil {
		return err
	}

	d.variable = VarEvent{
		Path:         d.joinPath(prefix, variable.Name),
		ID:           variable.ID,
		Name:         variable.Name,
		LengthKind:   variable.LengthKind,
		LengthOffset: lengthOffset,
		DataOffset:   dataOffset,
		Length:       length,
		Data:         data,
	}
	return d.handler.OnVarData(&d.variable)
}

func joinPath(prefix, name string) string {
	if prefix == "" {
		return name
	}
	return prefix + "." + name
}

func (d *decoder) joinPath(prefix, name string) string {
	if !d.options.IncludePaths {
		return ""
	}
	return joinPath(prefix, name)
}

func (d *decoder) indexPath(prefix string, index int) string {
	if !d.options.IncludePaths {
		return ""
	}
	return prefix + "[" + itoa(index) + "]"
}

func itoa(value int) string {
	if value == 0 {
		return "0"
	}
	negative := value < 0
	if negative {
		value = -value
	}
	var buffer [20]byte
	index := len(buffer)
	for value > 0 {
		index--
		buffer[index] = byte('0' + value%10)
		value /= 10
	}
	if negative {
		index--
		buffer[index] = '-'
	}
	return string(buffer[index:])
}
