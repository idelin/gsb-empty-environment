package iceberg

import (
	"fmt"
)

// Field is a column definition. ID, not Name, is the column's identity.
type Field struct {
	ID       FieldID `json:"id"`
	Name     string  `json:"name"`
	Type     Type    `json:"type"`
	Required bool    `json:"required,omitempty"`
	Doc      string  `json:"doc,omitempty"`
}

// Clone returns a copy of the field.
func (f Field) Clone() Field { return f }

// Schema is an immutable-in-practice schema version. Historical schemas are
// retained so old files can always be projected by field ID.
type Schema struct {
	SchemaID           SchemaID  `json:"schema_id"`
	Fields             []Field   `json:"fields"`
	IdentifierFieldIDs []FieldID `json:"identifier_field_ids,omitempty"`
}

// Clone deep-copies a schema.
func (s Schema) Clone() Schema {
	out := s
	out.Fields = append([]Field(nil), s.Fields...)
	out.IdentifierFieldIDs = append([]FieldID(nil), s.IdentifierFieldIDs...)
	return out
}

// Field returns the field with id and whether it exists.
func (s Schema) Field(id FieldID) (Field, bool) {
	for _, f := range s.Fields {
		if f.ID == id {
			return f, true
		}
	}
	return Field{}, false
}

// FieldByName returns the current schema field with name.
func (s Schema) FieldByName(name string) (Field, bool) {
	for _, f := range s.Fields {
		if f.Name == name {
			return f, true
		}
	}
	return Field{}, false
}

// FieldIDs returns the schema's field IDs in declaration order.
func (s Schema) FieldIDs() []FieldID {
	ids := make([]FieldID, len(s.Fields))
	for i, f := range s.Fields {
		ids[i] = f.ID
	}
	return ids
}

// Validate checks structural invariants of a schema.
func (s Schema) Validate() error {
	ids := make(map[FieldID]struct{}, len(s.Fields))
	names := make(map[string]struct{}, len(s.Fields))
	for _, f := range s.Fields {
		if f.ID <= 0 {
			return fmt.Errorf("%w: field %q has invalid id %d", ErrInvalidMetadata, f.Name, f.ID)
		}
		if f.Name == "" {
			return fmt.Errorf("%w: field id %d has an empty name", ErrInvalidMetadata, f.ID)
		}
		if _, ok := ids[f.ID]; ok {
			return fmt.Errorf("%w: duplicate field id %d", ErrInvalidMetadata, f.ID)
		}
		if _, ok := names[f.Name]; ok {
			return fmt.Errorf("%w: duplicate field name %q", ErrInvalidMetadata, f.Name)
		}
		if err := f.Type.Validate(); err != nil {
			return fmt.Errorf("%w: field %q: %v", ErrInvalidMetadata, f.Name, err)
		}
		ids[f.ID] = struct{}{}
		names[f.Name] = struct{}{}
	}
	for _, id := range s.IdentifierFieldIDs {
		if _, ok := ids[id]; !ok {
			return fmt.Errorf("%w: identifier field id %d is not in schema", ErrInvalidMetadata, id)
		}
	}
	return nil
}

// Project returns a schema containing only fields whose IDs appear in ids,
// in the order requested. Missing fields are ignored. This is useful for
// building readers that project historical data by stable ID.
func (s Schema) Project(ids []FieldID) Schema {
	out := Schema{SchemaID: s.SchemaID}
	for _, id := range ids {
		if f, ok := s.Field(id); ok {
			out.Fields = append(out.Fields, f)
		}
	}
	return out
}

// WithRenamedField returns a copy of s with the named field renamed. The
// field ID is unchanged, which is exactly what makes historical files
// readable after a rename.
func (s Schema) WithRenamedField(id FieldID, newName string) (Schema, error) {
	if newName == "" {
		return Schema{}, fmt.Errorf("%w: empty column name", ErrSchema)
	}
	out := s.Clone()
	found := false
	for i := range out.Fields {
		if out.Fields[i].ID == id {
			found = true
			out.Fields[i].Name = newName
		} else if out.Fields[i].Name == newName {
			return Schema{}, fmt.Errorf("%w: column %q already exists", ErrSchema, newName)
		}
	}
	if !found {
		return Schema{}, fmt.Errorf("%w: no field with id %d", ErrSchema, id)
	}
	return out, nil
}

// WithAddedField returns a copy of s with f appended.
func (s Schema) WithAddedField(f Field) (Schema, error) {
	out := s.Clone()
	if _, ok := out.Field(f.ID); ok {
		return Schema{}, fmt.Errorf("%w: field id %d already exists", ErrSchema, f.ID)
	}
	if _, ok := out.FieldByName(f.Name); ok {
		return Schema{}, fmt.Errorf("%w: field %q already exists", ErrSchema, f.Name)
	}
	out.Fields = append(out.Fields, f)
	return out, nil
}

// WithDroppedField returns a copy of s without id.
func (s Schema) WithDroppedField(id FieldID) (Schema, error) {
	out := s.Clone()
	idx := -1
	for i, f := range out.Fields {
		if f.ID == id {
			idx = i
			break
		}
	}
	if idx < 0 {
		return Schema{}, fmt.Errorf("%w: no field with id %d", ErrSchema, id)
	}
	out.Fields = append(out.Fields[:idx], out.Fields[idx+1:]...)
	for i, fid := range out.IdentifierFieldIDs {
		if fid == id {
			out.IdentifierFieldIDs = append(out.IdentifierFieldIDs[:i], out.IdentifierFieldIDs[i+1:]...)
			break
		}
	}
	return out, nil
}

func (s Schema) maxFieldID() FieldID {
	max := 0
	for _, f := range s.Fields {
		if f.ID > max {
			max = f.ID
		}
	}
	return max
}

// Record is a logical row keyed by field ID. Keeping records keyed by ID
// makes scans independent of column names and of the schema version used to
// write a file.
type Record map[FieldID]any

// Clone deep-copies a record.
func (r Record) Clone() Record {
	out := make(Record, len(r))
	for k, v := range r {
		switch x := v.(type) {
		case []byte:
			out[k] = append([]byte(nil), x...)
		default:
			out[k] = v
		}
	}
	return out
}

// RecordFromNames resolves a name-keyed map into an ID-keyed record using
// schema and normalizes every value.
func RecordFromNames(schema Schema, values map[string]any) (Record, error) {
	out := make(Record, len(values))
	for name, v := range values {
		f, ok := schema.FieldByName(name)
		if !ok {
			return nil, fmt.Errorf("%w: unknown column %q", ErrSchema, name)
		}
		nv, err := NormalizeValue(f.Type, v)
		if err != nil {
			return nil, err
		}
		out[f.ID] = nv
	}
	return out, nil
}

// RecordToNames resolves an ID-keyed record into a name-keyed map using
// schema. Missing values are included as nil for schema fields.
func RecordToNames(schema Schema, rec Record) map[string]any {
	out := make(map[string]any, len(schema.Fields))
	for _, f := range schema.Fields {
		out[f.Name] = rec[f.ID]
	}
	return out
}
