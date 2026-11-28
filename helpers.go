package iceberg

import (
	"encoding/json"
	"fmt"
)

// NewDataFile creates a parquet data-file descriptor.
func NewDataFile(path string, recordCount int64) DataFile {
	return DataFile{Path: path, Content: ContentData, Format: "parquet", RecordCount: recordCount}
}

// NewEqualityDeleteFile creates an equality delete with inline key rows.
// Inline values make optimistic conflict detection possible without reading
// object-store files.
func NewEqualityDeleteFile(path string, fieldIDs []FieldID, rows ...Record) DataFile {
	values := make([]Record, len(rows))
	for i, r := range rows {
		values[i] = r.Clone()
	}
	return DataFile{
		Path:             path,
		Content:          ContentEqualityDeletes,
		Format:           "parquet",
		RecordCount:      int64(len(rows)),
		EqualityFieldIDs: append([]FieldID(nil), fieldIDs...),
		EqualityValues:   values,
	}
}

// NewPositionDeleteFile creates a position delete for one target data file.
// Positions are 0-based row positions, matching Iceberg.
func NewPositionDeleteFile(path, target string, positions ...int64) DataFile {
	pos := append([]int64(nil), positions...)
	return DataFile{
		Path:                path,
		Content:             ContentPositionDeletes,
		Format:              "parquet",
		RecordCount:         int64(len(pos)),
		ReferencedDataFiles: []string{target},
		DeletePositions:     map[string][]int64{target: pos},
	}
}

// NewField is a small schema-construction helper.
func NewField(id FieldID, name string, typ Type, required bool) Field {
	return Field{ID: id, Name: name, Type: typ, Required: required}
}

// PlanScan plans a scan against the handle's current metadata generation.
func (t *Table) PlanScan(opts ScanOptions) (*ScanPlan, error) {
	return PlanScan(t.Metadata(), opts)
}

// MarshalMetadata serializes table metadata, including the snapshot ->
// manifest-list -> manifest tree, as deterministic JSON.
func MarshalMetadata(md Metadata) ([]byte, error) {
	if err := md.Validate(); err != nil {
		return nil, err
	}
	return json.MarshalIndent(md, "", "  ")
}

// UnmarshalMetadata parses and validates table metadata JSON.
func UnmarshalMetadata(data []byte) (Metadata, error) {
	var md Metadata
	if err := json.Unmarshal(data, &md); err != nil {
		return Metadata{}, fmt.Errorf("%w: %v", ErrInvalidMetadata, err)
	}
	if err := md.Validate(); err != nil {
		return Metadata{}, err
	}
	return md, nil
}
