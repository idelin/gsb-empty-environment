package iceberg

import (
	"fmt"
)

// FileContent is the Iceberg v2 data file content discriminator.
type FileContent int

const (
	ContentData            FileContent = 0
	ContentPositionDeletes FileContent = 1
	ContentEqualityDeletes FileContent = 2
)

func (c FileContent) String() string {
	switch c {
	case ContentData:
		return "data"
	case ContentPositionDeletes:
		return "position_deletes"
	case ContentEqualityDeletes:
		return "equality_deletes"
	default:
		return fmt.Sprintf("content(%d)", int(c))
	}
}

// Reserved field IDs used by Iceberg position delete files.
const (
	PositionDeleteFilePathFieldID FieldID = 2147483546
	PositionDeletePosFieldID      FieldID = 2147483545
	PositionDeleteRowFieldID      FieldID = 2147483544
)

// DataFile describes a data or delete file. Partition is keyed by partition
// field ID (from the spec identified by SpecID). LowerBounds/UpperBounds and
// NullCounts are keyed by data field ID.
type DataFile struct {
	Path                string             `json:"path"`
	Content             FileContent        `json:"content,omitempty"`
	Format              string             `json:"format,omitempty"`
	Partition           map[FieldID]any    `json:"partition,omitempty"`
	SpecID              int                `json:"spec_id,omitempty"`
	SchemaID            int                `json:"schema_id,omitempty"`
	RecordCount         int64              `json:"record_count,omitempty"`
	FileSizeInBytes     int64              `json:"file_size_in_bytes,omitempty"`
	SequenceNumber      int64              `json:"sequence_number,omitempty"`
	EqualityFieldIDs    []FieldID          `json:"equality_ids,omitempty"`
	ReferencedDataFiles []string           `json:"referenced_data_files,omitempty"`
	DeletePositions     map[string][]int64 `json:"delete_positions,omitempty"`
	EqualityValues      []Record           `json:"equality_values,omitempty"`
	LowerBounds         map[FieldID]any    `json:"lower_bounds,omitempty"`
	UpperBounds         map[FieldID]any    `json:"upper_bounds,omitempty"`
	NullCounts          map[FieldID]int64  `json:"null_counts,omitempty"`
}

// Clone deep-copies a data file descriptor.
func (f DataFile) Clone() DataFile {
	out := f
	out.Partition = cloneValueMap(f.Partition)
	out.LowerBounds = cloneValueMap(f.LowerBounds)
	out.UpperBounds = cloneValueMap(f.UpperBounds)
	if f.EqualityFieldIDs != nil {
		out.EqualityFieldIDs = append([]FieldID(nil), f.EqualityFieldIDs...)
	}
	if f.ReferencedDataFiles != nil {
		out.ReferencedDataFiles = append([]string(nil), f.ReferencedDataFiles...)
	}
	if f.NullCounts != nil {
		out.NullCounts = make(map[FieldID]int64, len(f.NullCounts))
		for k, v := range f.NullCounts {
			out.NullCounts[k] = v
		}
	}
	if f.DeletePositions != nil {
		out.DeletePositions = make(map[string][]int64, len(f.DeletePositions))
		for k, v := range f.DeletePositions {
			out.DeletePositions[k] = append([]int64(nil), v...)
		}
	}
	if f.EqualityValues != nil {
		out.EqualityValues = make([]Record, len(f.EqualityValues))
		for i, r := range f.EqualityValues {
			out.EqualityValues[i] = r.Clone()
		}
	}
	return out
}

func cloneValueMap(in map[FieldID]any) map[FieldID]any {
	if in == nil {
		return nil
	}
	out := make(map[FieldID]any, len(in))
	for k, v := range in {
		if b, ok := v.([]byte); ok {
			out[k] = append([]byte(nil), b...)
		} else {
			out[k] = v
		}
	}
	return out
}

func (f DataFile) IsData() bool     { return f.Content == ContentData }
func (f DataFile) IsPosition() bool { return f.Content == ContentPositionDeletes }
func (f DataFile) IsEquality() bool { return f.Content == ContentEqualityDeletes }
func (f DataFile) IsDelete() bool   { return f.IsPosition() || f.IsEquality() }

// Validate checks local file descriptor invariants.
func (f DataFile) Validate() error {
	if f.Path == "" {
		return fmt.Errorf("%w: empty file path", ErrDataFile)
	}
	if f.Content < ContentData || f.Content > ContentEqualityDeletes {
		return fmt.Errorf("%w: file %q has unknown content %d", ErrDataFile, f.Path, f.Content)
	}
	if f.SequenceNumber < 0 {
		return fmt.Errorf("%w: file %q has negative sequence number", ErrDataFile, f.Path)
	}
	if f.IsEquality() && len(f.EqualityFieldIDs) == 0 {
		return fmt.Errorf("%w: equality delete %q has no equality field ids", ErrDataFile, f.Path)
	}
	seen := map[FieldID]bool{}
	for _, id := range f.EqualityFieldIDs {
		if id <= 0 {
			return fmt.Errorf("%w: equality delete %q has invalid field id %d", ErrDataFile, f.Path, id)
		}
		if seen[id] {
			return fmt.Errorf("%w: equality delete %q repeats field id %d", ErrDataFile, f.Path, id)
		}
		seen[id] = true
	}
	return nil
}

// ManifestEntryStatus mirrors Iceberg manifest entry status.
type ManifestEntryStatus string

const (
	EntryAdded    ManifestEntryStatus = "added"
	EntryExisting ManifestEntryStatus = "existing"
	EntryDeleted  ManifestEntryStatus = "deleted"
)

// ManifestEntry is one data or delete file entry.
type ManifestEntry struct {
	Status     ManifestEntryStatus `json:"status"`
	SnapshotID int64               `json:"snapshot_id,omitempty"`
	DataFile   DataFile            `json:"data_file"`
}

func (e ManifestEntry) Clone() ManifestEntry {
	e.DataFile = e.DataFile.Clone()
	return e
}

// ManifestFile is the second metadata layer. A snapshot's manifest list
// points at immutable manifest files; replacing a manifest creates a new
// path and leaves old snapshots untouched.
type ManifestFile struct {
	Path              string           `json:"path"`
	SpecID            int              `json:"spec_id"`
	Content           FileContent      `json:"content,omitempty"`
	SequenceNumber    int64            `json:"sequence_number,omitempty"`
	MinSequenceNumber int64            `json:"min_sequence_number,omitempty"`
	AddedSnapshotID   int64            `json:"added_snapshot_id,omitempty"`
	Entries           []ManifestEntry  `json:"entries,omitempty"`
	PartitionSummary  PartitionSummary `json:"partitions,omitempty"`
}

func (m ManifestFile) Clone() ManifestFile {
	out := m
	out.Entries = make([]ManifestEntry, len(m.Entries))
	for i, e := range m.Entries {
		out.Entries[i] = e.Clone()
	}
	out.PartitionSummary = PartitionSummary{
		ContainsNull: m.PartitionSummary.ContainsNull,
		LowerBounds:  cloneValueMap(m.PartitionSummary.LowerBounds),
		UpperBounds:  cloneValueMap(m.PartitionSummary.UpperBounds),
	}
	return out
}

// LiveFiles returns non-deleted entries in manifest order.
func (m ManifestFile) LiveFiles() []DataFile {
	out := make([]DataFile, 0, len(m.Entries))
	for _, e := range m.Entries {
		if e.Status != EntryDeleted {
			out = append(out, e.DataFile)
		}
	}
	return out
}

// AllFiles includes tombstones, which is useful for garbage collection
// accounting.
func (m ManifestFile) AllFiles() []DataFile {
	out := make([]DataFile, len(m.Entries))
	for i, e := range m.Entries {
		out[i] = e.DataFile
	}
	return out
}

// ManifestList is the snapshot-level metadata layer.
type ManifestList struct {
	Path      string         `json:"path,omitempty"`
	Manifests []ManifestFile `json:"manifests,omitempty"`
}

func (l ManifestList) Clone() ManifestList {
	out := l
	out.Manifests = make([]ManifestFile, len(l.Manifests))
	for i, m := range l.Manifests {
		out.Manifests[i] = m.Clone()
	}
	return out
}

func (l ManifestList) LiveFiles() (data []DataFile, deletes []DataFile) {
	for _, m := range l.Manifests {
		for _, f := range m.LiveFiles() {
			if f.IsData() {
				data = append(data, f)
			} else {
				deletes = append(deletes, f)
			}
		}
	}
	return data, deletes
}

// Snapshot is an immutable table state. ParentID may point at an expired
// snapshot after ExpireSnapshots, matching Iceberg snapshot-log pruning.
type Snapshot struct {
	ID             int64             `json:"snapshot_id"`
	ParentID       int64             `json:"parent_snapshot_id,omitempty"`
	SequenceNumber int64             `json:"sequence_number"`
	TimestampMS    int64             `json:"timestamp_ms"`
	SchemaID       int               `json:"schema_id,omitempty"`
	Summary        map[string]string `json:"summary,omitempty"`
	ManifestList   ManifestList      `json:"manifest_list"`
}

func (s Snapshot) Clone() Snapshot {
	out := s
	if s.Summary != nil {
		out.Summary = make(map[string]string, len(s.Summary))
		for k, v := range s.Summary {
			out.Summary[k] = v
		}
	}
	out.ManifestList = s.ManifestList.Clone()
	return out
}

func (s Snapshot) DataFiles() []DataFile {
	data, _ := s.ManifestList.LiveFiles()
	return data
}

func (s Snapshot) DeleteFiles() []DataFile {
	_, deletes := s.ManifestList.LiveFiles()
	return deletes
}

// RefType distinguishes branch and tag snapshot references.
type RefType string

const (
	BranchRef RefType = "branch"
	TagRef    RefType = "tag"
)

// SnapshotRef pins a snapshot. Retention fields are optional hints used by
// ExpireSnapshots; the snapshot a ref points to is always retained.
type SnapshotRef struct {
	Type               RefType `json:"type"`
	SnapshotID         int64   `json:"snapshot_id"`
	MinSnapshotsToKeep int     `json:"min_snapshots_to_keep,omitempty"`
	MaxSnapshotAgeMS   int64   `json:"max_snapshot_age_ms,omitempty"`
	MaxRefAgeMS        int64   `json:"max_ref_age_ms,omitempty"`
}

// SnapshotLogEntry records branch head movement.
type SnapshotLogEntry struct {
	SnapshotID  int64 `json:"snapshot_id"`
	TimestampMS int64 `json:"timestamp_ms"`
}

// Metadata is the table metadata root. FormatVersion is 2.
type Metadata struct {
	FormatVersion      int                    `json:"format-version"`
	TableUUID          string                 `json:"table-uuid,omitempty"`
	Location           string                 `json:"location,omitempty"`
	LastUpdatedMS      int64                  `json:"last-updated-ms"`
	LastSequenceNumber int64                  `json:"last-sequence-number"`
	LastColumnID       int                    `json:"last-column-id"`
	SchemaID           int                    `json:"current-schema-id"`
	Schemas            []Schema               `json:"schemas"`
	DefaultSpecID      int                    `json:"default-spec-id"`
	PartitionSpecs     []PartitionSpec        `json:"partition-specs"`
	CurrentSnapshotID  int64                  `json:"current-snapshot-id,omitempty"`
	Snapshots          []Snapshot             `json:"snapshots,omitempty"`
	Refs               map[string]SnapshotRef `json:"refs,omitempty"`
	Properties         map[string]string      `json:"properties,omitempty"`
	SnapshotLog        []SnapshotLogEntry     `json:"snapshot-log,omitempty"`
}

// Clone returns a fully independent copy of the metadata tree.
func (m Metadata) Clone() Metadata {
	out := m
	out.Schemas = make([]Schema, len(m.Schemas))
	for i, s := range m.Schemas {
		out.Schemas[i] = s.Clone()
	}
	out.PartitionSpecs = make([]PartitionSpec, len(m.PartitionSpecs))
	for i, s := range m.PartitionSpecs {
		out.PartitionSpecs[i] = s.Clone()
	}
	out.Snapshots = make([]Snapshot, len(m.Snapshots))
	for i, s := range m.Snapshots {
		out.Snapshots[i] = s.Clone()
	}
	if m.Refs != nil {
		out.Refs = make(map[string]SnapshotRef, len(m.Refs))
		for k, v := range m.Refs {
			out.Refs[k] = v
		}
	}
	if m.Properties != nil {
		out.Properties = make(map[string]string, len(m.Properties))
		for k, v := range m.Properties {
			out.Properties[k] = v
		}
	}
	out.SnapshotLog = append([]SnapshotLogEntry(nil), m.SnapshotLog...)
	return out
}

func (m Metadata) CurrentSchema() (Schema, error) {
	for _, s := range m.Schemas {
		if s.SchemaID == m.SchemaID {
			return s, nil
		}
	}
	return Schema{}, fmt.Errorf("%w: current schema id %d is not registered", ErrInvalidMetadata, m.SchemaID)
}

func (m Metadata) SchemaByID(id int) (Schema, bool) {
	for _, s := range m.Schemas {
		if s.SchemaID == id {
			return s, true
		}
	}
	return Schema{}, false
}

func (m Metadata) SpecByID(id int) (PartitionSpec, bool) {
	for _, s := range m.PartitionSpecs {
		if s.SpecID == id {
			return s, true
		}
	}
	return PartitionSpec{}, false
}

func (m Metadata) DefaultSpec() (PartitionSpec, error) {
	s, ok := m.SpecByID(m.DefaultSpecID)
	if !ok {
		return PartitionSpec{}, fmt.Errorf("%w: default spec id %d is not registered", ErrInvalidMetadata, m.DefaultSpecID)
	}
	return s, nil
}

func (m Metadata) SnapshotByID(id int64) (Snapshot, bool) {
	for _, s := range m.Snapshots {
		if s.ID == id {
			return s, true
		}
	}
	return Snapshot{}, false
}

func (m Metadata) CurrentSnapshot() (Snapshot, bool) {
	if m.CurrentSnapshotID == 0 {
		return Snapshot{}, false
	}
	return m.SnapshotByID(m.CurrentSnapshotID)
}

func (m Metadata) Ref(name string) (SnapshotRef, bool) {
	r, ok := m.Refs[name]
	return r, ok
}

// SnapshotForRef resolves a branch/tag name. Empty and "main" resolve to the
// current snapshot.
func (m Metadata) SnapshotForRef(name string) (Snapshot, bool) {
	if name == "" || name == "main" {
		return m.CurrentSnapshot()
	}
	r, ok := m.Refs[name]
	if !ok {
		return Snapshot{}, false
	}
	return m.SnapshotByID(r.SnapshotID)
}

// LiveFiles resolves the complete live data/delete file set of a snapshot.
func (m Metadata) LiveFiles(snapshotID int64) (data []DataFile, deletes []DataFile, err error) {
	s, ok := m.SnapshotByID(snapshotID)
	if !ok {
		return nil, nil, fmt.Errorf("%w: %d", ErrNoSuchSnapshot, snapshotID)
	}
	data, deletes = s.ManifestList.LiveFiles()
	return data, deletes, nil
}

// AddSchema registers a new schema version. A non-positive schema ID is
// assigned automatically; the schema becomes current.
func (m *Metadata) AddSchema(schema Schema) (int, error) {
	if err := schema.Validate(); err != nil {
		return 0, err
	}
	if schema.SchemaID <= 0 {
		schema.SchemaID = m.nextSchemaID()
	}
	for _, existing := range m.Schemas {
		if existing.SchemaID == schema.SchemaID {
			return 0, fmt.Errorf("%w: duplicate schema id %d", ErrSchema, schema.SchemaID)
		}
	}
	m.Schemas = append(m.Schemas, schema.Clone())
	m.SchemaID = schema.SchemaID
	if max := schema.maxFieldID(); max > m.LastColumnID {
		m.LastColumnID = max
	}
	return schema.SchemaID, nil
}

func (m *Metadata) nextSchemaID() int {
	max := 0
	for _, s := range m.Schemas {
		if s.SchemaID > max {
			max = s.SchemaID
		}
	}
	return max + 1
}

// UpdateSchema applies fn to the current schema and registers the result as a
// new schema version.
func (m *Metadata) UpdateSchema(fn func(Schema) (Schema, error)) (int, error) {
	cur, err := m.CurrentSchema()
	if err != nil {
		return 0, err
	}
	next, err := fn(cur)
	if err != nil {
		return 0, err
	}
	next.SchemaID = m.nextSchemaID()
	return m.AddSchema(next)
}

// AddColumn appends a new column with a fresh stable field ID.
func (m *Metadata) AddColumn(name string, typ Type, required bool, doc string) (FieldID, error) {
	id := m.LastColumnID + 1
	for _, s := range m.Schemas {
		if max := s.maxFieldID(); max >= id {
			id = max + 1
		}
	}
	_, err := m.UpdateSchema(func(s Schema) (Schema, error) {
		return s.WithAddedField(Field{ID: id, Name: name, Type: typ, Required: required, Doc: doc})
	})
	if err != nil {
		return 0, err
	}
	if id > m.LastColumnID {
		m.LastColumnID = id
	}
	return id, nil
}

// RenameColumn preserves the field ID while changing its name.
func (m *Metadata) RenameColumn(id FieldID, newName string) error {
	_, err := m.UpdateSchema(func(s Schema) (Schema, error) {
		return s.WithRenamedField(id, newName)
	})
	return err
}

// DropColumn removes a column from the current schema. Historical schemas
// remain registered so old files still resolve.
func (m *Metadata) DropColumn(id FieldID) error {
	_, err := m.UpdateSchema(func(s Schema) (Schema, error) {
		return s.WithDroppedField(id)
	})
	return err
}

func (m *Metadata) nextSpecID() int {
	max := 0
	for _, s := range m.PartitionSpecs {
		if s.SpecID > max {
			max = s.SpecID
		}
	}
	return max + 1
}

func (m *Metadata) nextPartitionFieldID() FieldID {
	max := 999
	for _, s := range m.PartitionSpecs {
		for _, f := range s.Fields {
			if f.FieldID > max {
				max = f.FieldID
			}
		}
	}
	return max + 1
}

// AddPartitionSpec registers a new spec version and makes it the default.
// Missing partition field IDs and a missing spec ID are assigned.
func (m *Metadata) AddPartitionSpec(spec PartitionSpec) (int, error) {
	if spec.SpecID <= 0 {
		spec.SpecID = m.nextSpecID()
	}
	for _, existing := range m.PartitionSpecs {
		if existing.SpecID == spec.SpecID {
			return 0, fmt.Errorf("%w: duplicate partition spec id %d", ErrInvalidMetadata, spec.SpecID)
		}
	}
	cur, err := m.CurrentSchema()
	if err != nil {
		return 0, err
	}
	nextFieldID := m.nextPartitionFieldID()
	for i := range spec.Fields {
		if spec.Fields[i].FieldID <= 0 {
			spec.Fields[i].FieldID = nextFieldID
			nextFieldID++
		} else if spec.Fields[i].FieldID >= nextFieldID {
			nextFieldID = spec.Fields[i].FieldID + 1
		}
	}
	if err := spec.Validate(cur); err != nil {
		return 0, err
	}
	m.PartitionSpecs = append(m.PartitionSpecs, spec.Clone())
	m.DefaultSpecID = spec.SpecID
	return spec.SpecID, nil
}

// SetDefaultSpec switches the write spec without rewriting old data.
func (m *Metadata) SetDefaultSpec(id int) error {
	if _, ok := m.SpecByID(id); !ok {
		return fmt.Errorf("%w: partition spec %d is not registered", ErrInvalidMetadata, id)
	}
	m.DefaultSpecID = id
	return nil
}

// Validate checks table metadata invariants.
func (m Metadata) Validate() error {
	if m.FormatVersion != 2 {
		return fmt.Errorf("%w: only Iceberg format version 2 is supported", ErrInvalidMetadata)
	}
	if len(m.Schemas) == 0 {
		return fmt.Errorf("%w: no schemas", ErrInvalidMetadata)
	}
	schemas := map[int]Schema{}
	for _, s := range m.Schemas {
		if err := s.Validate(); err != nil {
			return err
		}
		if _, ok := schemas[s.SchemaID]; ok {
			return fmt.Errorf("%w: duplicate schema id %d", ErrInvalidMetadata, s.SchemaID)
		}
		schemas[s.SchemaID] = s
		if max := s.maxFieldID(); max > m.LastColumnID {
			return fmt.Errorf("%w: last-column-id %d is below field id %d", ErrInvalidMetadata, m.LastColumnID, max)
		}
	}
	cur, ok := schemas[m.SchemaID]
	if !ok {
		return fmt.Errorf("%w: current schema %d is not registered", ErrInvalidMetadata, m.SchemaID)
	}
	specs := map[int]PartitionSpec{}
	for _, s := range m.PartitionSpecs {
		if _, ok := specs[s.SpecID]; ok {
			return fmt.Errorf("%w: duplicate partition spec id %d", ErrInvalidMetadata, s.SpecID)
		}
		if err := s.Validate(cur); err != nil {
			return err
		}
		specs[s.SpecID] = s
	}
	if _, ok := specs[m.DefaultSpecID]; !ok {
		return fmt.Errorf("%w: default spec %d is not registered", ErrInvalidMetadata, m.DefaultSpecID)
	}
	snapshots := map[int64]Snapshot{}
	for _, s := range m.Snapshots {
		if s.ID <= 0 {
			return fmt.Errorf("%w: invalid snapshot id %d", ErrInvalidMetadata, s.ID)
		}
		if _, ok := snapshots[s.ID]; ok {
			return fmt.Errorf("%w: duplicate snapshot id %d", ErrInvalidMetadata, s.ID)
		}
		if s.SequenceNumber < 0 || s.SequenceNumber > m.LastSequenceNumber {
			return fmt.Errorf("%w: snapshot %d sequence %d exceeds last-sequence-number %d",
				ErrInvalidMetadata, s.ID, s.SequenceNumber, m.LastSequenceNumber)
		}
		if s.SchemaID != 0 {
			if _, ok := schemas[s.SchemaID]; !ok {
				return fmt.Errorf("%w: snapshot %d references unknown schema %d", ErrInvalidMetadata, s.ID, s.SchemaID)
			}
		}
		seen := map[string]bool{}
		for _, mf := range s.ManifestList.Manifests {
			if mf.Path == "" {
				return fmt.Errorf("%w: snapshot %d has a manifest with an empty path", ErrInvalidMetadata, s.ID)
			}
			if _, ok := specs[mf.SpecID]; !ok {
				return fmt.Errorf("%w: manifest %q references unknown spec %d", ErrInvalidMetadata, mf.Path, mf.SpecID)
			}
			if mf.Content < ContentData || mf.Content > ContentEqualityDeletes {
				return fmt.Errorf("%w: manifest %q has invalid content", ErrInvalidMetadata, mf.Path)
			}
			for _, e := range mf.Entries {
				if err := e.DataFile.Validate(); err != nil {
					return err
				}
				if e.DataFile.SequenceNumber > s.SequenceNumber {
					return fmt.Errorf("%w: file %q sequence %d exceeds snapshot %d sequence %d",
						ErrInvalidMetadata, e.DataFile.Path, e.DataFile.SequenceNumber, s.ID, s.SequenceNumber)
				}
				if e.DataFile.SpecID != mf.SpecID {
					return fmt.Errorf("%w: file %q spec %d does not match manifest spec %d",
						ErrInvalidMetadata, e.DataFile.Path, e.DataFile.SpecID, mf.SpecID)
				}
				if e.DataFile.IsEquality() {
					eqSchema := cur
					if e.DataFile.SchemaID != 0 {
						if s, ok := schemas[e.DataFile.SchemaID]; ok {
							eqSchema = s
						}
					}
					for _, id := range e.DataFile.EqualityFieldIDs {
						if _, ok := eqSchema.Field(id); !ok {
							return fmt.Errorf("%w: equality delete %q references unknown field id %d",
								ErrInvalidMetadata, e.DataFile.Path, id)
						}
					}
				}
				if e.Status != EntryDeleted {
					key := e.DataFile.Path
					if seen[key] {
						return fmt.Errorf("%w: snapshot %d references file %q more than once",
							ErrInvalidMetadata, s.ID, e.DataFile.Path)
					}
					seen[key] = true
				}
			}
		}
		snapshots[s.ID] = s
	}
	for id, s := range snapshots {
		if s.ParentID != 0 {
			if p, ok := snapshots[s.ParentID]; ok {
				if p.SequenceNumber > s.SequenceNumber {
					return fmt.Errorf("%w: snapshot %d has a parent with a greater sequence",
						ErrInvalidMetadata, id)
				}
			}
		}
	}
	for name, ref := range m.Refs {
		if ref.Type != BranchRef && ref.Type != TagRef {
			return fmt.Errorf("%w: ref %q has invalid type %q", ErrInvalidMetadata, name, ref.Type)
		}
		if _, ok := snapshots[ref.SnapshotID]; !ok {
			return fmt.Errorf("%w: ref %q points at unknown snapshot %d", ErrInvalidMetadata, name, ref.SnapshotID)
		}
	}
	if m.CurrentSnapshotID != 0 {
		if _, ok := snapshots[m.CurrentSnapshotID]; !ok {
			return fmt.Errorf("%w: current snapshot %d is not registered", ErrInvalidMetadata, m.CurrentSnapshotID)
		}
	}
	if main, ok := m.Refs["main"]; ok {
		if main.Type != BranchRef {
			return fmt.Errorf("%w: main ref must be a branch", ErrInvalidMetadata)
		}
		if main.SnapshotID != m.CurrentSnapshotID {
			return fmt.Errorf("%w: main ref and current-snapshot-id disagree", ErrInvalidMetadata)
		}
	}
	return nil
}

// ValidateDataFiles verifies write-side fields against schemas/specs.
func ValidateDataFiles(md Metadata, files ...DataFile) error {
	schemas := map[int]Schema{}
	for _, s := range md.Schemas {
		schemas[s.SchemaID] = s
	}
	specs := map[int]PartitionSpec{}
	for _, s := range md.PartitionSpecs {
		specs[s.SpecID] = s
	}
	seen := map[string]bool{}
	for _, f := range files {
		if err := f.Validate(); err != nil {
			return err
		}
		if _, ok := specs[f.SpecID]; !ok {
			return fmt.Errorf("%w: file %q references unknown spec %d", ErrDataFile, f.Path, f.SpecID)
		}
		if f.SchemaID != 0 {
			s, ok := schemas[f.SchemaID]
			if !ok {
				return fmt.Errorf("%w: file %q references unknown schema %d", ErrDataFile, f.Path, f.SchemaID)
			}
			if f.IsEquality() {
				for _, id := range f.EqualityFieldIDs {
					if _, ok := s.Field(id); !ok {
						return fmt.Errorf("%w: equality field id %d is absent from file schema %d",
							ErrDataFile, id, f.SchemaID)
					}
				}
			}
		}
		if seen[f.Path] {
			return fmt.Errorf("%w: duplicate file path %q", ErrDataFile, f.Path)
		}
		seen[f.Path] = true
	}
	return nil
}
