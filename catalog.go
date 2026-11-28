package iceberg

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"sort"
	"sync"
	"time"
)

// TableConfig describes a table to create.
type TableConfig struct {
	Name          string
	Location      string
	TableUUID     string
	Schema        Schema
	PartitionSpec *PartitionSpec
	Properties    map[string]string
}

type tableEntry struct {
	metadata Metadata
	version  int64
}

// Catalog is an in-memory metadata catalog with compare-and-swap commit
// semantics. A real object-store catalog can implement the same boundary:
// load a metadata generation, build a new immutable generation, and swap it
// conditionally on the old generation.
type Catalog struct {
	mu     sync.Mutex
	tables map[string]*tableEntry
}

// NewCatalog creates an empty catalog.
func NewCatalog() *Catalog {
	return &Catalog{tables: make(map[string]*tableEntry)}
}

// Table is a handle bound to a catalog generation. Several handles may point
// at the same table concurrently; commits are rebased or rejected according
// to the operation's conflict boundary.
type Table struct {
	catalog *Catalog
	name    string

	commitMu sync.Mutex
	mu       sync.RWMutex
	md       Metadata
	version  int64
}

// CreateTable creates and registers a new v2 table.
func (c *Catalog) CreateTable(ctx context.Context, cfg TableConfig) (*Table, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if cfg.Name == "" {
		return nil, fmt.Errorf("%w: table name is required", ErrInvalidMetadata)
	}
	if err := cfg.Schema.Validate(); err != nil {
		return nil, err
	}
	now := time.Now().UTC().UnixMilli()
	schema := cfg.Schema.Clone()
	if schema.SchemaID < 0 {
		schema.SchemaID = 0
	}
	md := Metadata{
		FormatVersion:      2,
		Location:           cfg.Location,
		LastUpdatedMS:      now,
		LastSequenceNumber: 0,
		LastColumnID:       schema.maxFieldID(),
		SchemaID:           schema.SchemaID,
		Schemas:            []Schema{schema},
		DefaultSpecID:      0,
		Properties:         cloneStringMap(cfg.Properties),
		Refs:               map[string]SnapshotRef{},
	}
	if cfg.TableUUID != "" {
		md.TableUUID = cfg.TableUUID
	} else {
		md.TableUUID = newUUID()
	}
	if cfg.Location == "" {
		md.Location = cfg.Name
	}
	if cfg.PartitionSpec == nil {
		md.PartitionSpecs = []PartitionSpec{UnpartitionedSpec()}
		md.DefaultSpecID = 0
	} else {
		spec := cfg.PartitionSpec.Clone()
		if spec.SpecID < 0 {
			spec.SpecID = 0
		}
		next := 1000
		for i := range spec.Fields {
			if spec.Fields[i].FieldID <= 0 {
				spec.Fields[i].FieldID = next
				next++
			}
		}
		if err := spec.Validate(schema); err != nil {
			return nil, err
		}
		md.PartitionSpecs = []PartitionSpec{spec}
		md.DefaultSpecID = spec.SpecID
	}
	if err := md.Validate(); err != nil {
		return nil, err
	}

	c.mu.Lock()
	defer c.mu.Unlock()
	if _, ok := c.tables[cfg.Name]; ok {
		return nil, fmt.Errorf("%w: %s", ErrTableExists, cfg.Name)
	}
	c.tables[cfg.Name] = &tableEntry{metadata: md, version: 0}
	return &Table{catalog: c, name: cfg.Name, md: md.Clone(), version: 0}, nil
}

func cloneStringMap(in map[string]string) map[string]string {
	if in == nil {
		return map[string]string{}
	}
	out := make(map[string]string, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

func newUUID() string {
	var b [16]byte
	if _, err := rand.Read(b[:]); err != nil {
		return fmt.Sprintf("table-%d", time.Now().UnixNano())
	}
	b[6] = (b[6] & 0x0f) | 0x40
	b[8] = (b[8] & 0x3f) | 0x80
	var dst [36]byte
	hex.Encode(dst[0:8], b[0:4])
	dst[8] = '-'
	hex.Encode(dst[9:13], b[4:6])
	dst[13] = '-'
	hex.Encode(dst[14:18], b[6:8])
	dst[18] = '-'
	hex.Encode(dst[19:23], b[8:10])
	dst[23] = '-'
	hex.Encode(dst[24:36], b[10:16])
	return string(dst[:])
}

// LoadTable returns a new handle at the current metadata generation.
func (c *Catalog) LoadTable(ctx context.Context, name string) (*Table, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	e, ok := c.tables[name]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrTableNotFound, name)
	}
	return &Table{
		catalog: c,
		name:    name,
		md:      e.metadata.Clone(),
		version: e.version,
	}, nil
}

// DropTable removes a table from the catalog.
func (c *Catalog) DropTable(ctx context.Context, name string) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if _, ok := c.tables[name]; !ok {
		return fmt.Errorf("%w: %s", ErrTableNotFound, name)
	}
	delete(c.tables, name)
	return nil
}

// ListTables returns table names in sorted order.
func (c *Catalog) ListTables(ctx context.Context) ([]string, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]string, 0, len(c.tables))
	for name := range c.tables {
		out = append(out, name)
	}
	sort.Strings(out)
	return out, nil
}

// Name returns the table name.
func (t *Table) Name() string { return t.name }

// Location returns the table's base location.
func (t *Table) Location() string {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.md.Location
}

// Metadata returns a deep copy of the handle's current metadata generation.
func (t *Table) Metadata() Metadata {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.md.Clone()
}

// Version returns the catalog generation of this handle.
func (t *Table) Version() int64 {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.version
}

// CurrentSnapshot returns the current main-branch snapshot, if any.
func (t *Table) CurrentSnapshot() (Snapshot, bool) {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.md.CurrentSnapshot()
}

// Refresh replaces the handle state with the latest catalog generation.
func (t *Table) Refresh(ctx context.Context) error {
	latest, err := t.catalog.LoadTable(ctx, t.name)
	if err != nil {
		return err
	}
	md := latest.Metadata()
	version := latest.Version()
	t.commitMu.Lock()
	defer t.commitMu.Unlock()
	t.mu.Lock()
	t.md = md
	t.version = version
	t.mu.Unlock()
	return nil
}

func (t *Table) setState(md Metadata, version int64) {
	t.mu.Lock()
	t.md = md.Clone()
	t.version = version
	t.mu.Unlock()
}

func (t *Table) snapshotState() (Metadata, int64) {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return t.md.Clone(), t.version
}

// update applies fn to the latest metadata generation. Called functions must
// only modify metadata, never snapshots in place.
func (c *Catalog) update(ctx context.Context, name string, fn func(*Metadata) error) (Metadata, int64, error) {
	if err := ctx.Err(); err != nil {
		return Metadata{}, 0, err
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	e, ok := c.tables[name]
	if !ok {
		return Metadata{}, 0, fmt.Errorf("%w: %s", ErrTableNotFound, name)
	}
	md := e.metadata.Clone()
	if err := fn(&md); err != nil {
		return Metadata{}, 0, err
	}
	if err := md.Validate(); err != nil {
		return Metadata{}, 0, err
	}
	e.metadata = md.Clone()
	e.version++
	return md.Clone(), e.version, nil
}

func (t *Table) update(ctx context.Context, fn func(*Metadata) error) error {
	t.commitMu.Lock()
	defer t.commitMu.Unlock()
	md, version, err := t.catalog.update(ctx, t.name, fn)
	if err != nil {
		return err
	}
	t.setState(md, version)
	return nil
}

// UpdateSchema evolves the current schema through fn and registers a new
// schema version.
func (t *Table) UpdateSchema(ctx context.Context, fn func(Schema) (Schema, error)) error {
	return t.update(ctx, func(md *Metadata) error {
		if _, err := md.UpdateSchema(fn); err != nil {
			return err
		}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// AddColumn adds a nullable/required column with a new stable field ID.
func (t *Table) AddColumn(ctx context.Context, name string, typ Type, required bool, doc string) error {
	return t.update(ctx, func(md *Metadata) error {
		if _, err := md.AddColumn(name, typ, required, doc); err != nil {
			return err
		}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// RenameColumn renames a column while preserving its field ID.
func (t *Table) RenameColumn(ctx context.Context, id FieldID, newName string) error {
	return t.update(ctx, func(md *Metadata) error {
		if err := md.RenameColumn(id, newName); err != nil {
			return err
		}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// DropColumn removes a column from the current schema only.
func (t *Table) DropColumn(ctx context.Context, id FieldID) error {
	return t.update(ctx, func(md *Metadata) error {
		if err := md.DropColumn(id); err != nil {
			return err
		}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// AddPartitionSpec registers a new spec version and makes it the write spec.
func (t *Table) AddPartitionSpec(ctx context.Context, spec PartitionSpec) (int, error) {
	var id int
	err := t.update(ctx, func(md *Metadata) error {
		var err error
		id, err = md.AddPartitionSpec(spec)
		if err != nil {
			return err
		}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
	return id, err
}

// SetDefaultSpec changes the write spec without touching historical files.
func (t *Table) SetDefaultSpec(ctx context.Context, specID int) error {
	return t.update(ctx, func(md *Metadata) error {
		if err := md.SetDefaultSpec(specID); err != nil {
			return err
		}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// CreateTag pins an existing snapshot (0 means current) under name.
func (t *Table) CreateTag(ctx context.Context, name string, snapshotID int64) error {
	return t.createRef(ctx, name, snapshotID, TagRef)
}

// CreateBranch creates a branch at an existing snapshot (0 means current).
func (t *Table) CreateBranch(ctx context.Context, name string, snapshotID int64) error {
	return t.createRef(ctx, name, snapshotID, BranchRef)
}

func (t *Table) createRef(ctx context.Context, name string, snapshotID int64, typ RefType) error {
	if name == "" || name == "main" {
		return fmt.Errorf("%w: %q is reserved", ErrNoSuchRef, name)
	}
	return t.update(ctx, func(md *Metadata) error {
		if snapshotID == 0 {
			snapshotID = md.CurrentSnapshotID
		}
		if snapshotID == 0 {
			return fmt.Errorf("%w: table has no snapshot to reference", ErrNoSuchSnapshot)
		}
		if _, ok := md.SnapshotByID(snapshotID); !ok {
			return fmt.Errorf("%w: %d", ErrNoSuchSnapshot, snapshotID)
		}
		if _, exists := md.Refs[name]; exists {
			return fmt.Errorf("iceberg: ref %q already exists", name)
		}
		md.Refs[name] = SnapshotRef{Type: typ, SnapshotID: snapshotID}
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// MoveRef moves a branch or tag to another snapshot.
func (t *Table) MoveRef(ctx context.Context, name string, snapshotID int64) error {
	return t.update(ctx, func(md *Metadata) error {
		ref, ok := md.Refs[name]
		if !ok {
			return fmt.Errorf("%w: %s", ErrNoSuchRef, name)
		}
		if _, ok := md.SnapshotByID(snapshotID); !ok {
			return fmt.Errorf("%w: %d", ErrNoSuchSnapshot, snapshotID)
		}
		ref.SnapshotID = snapshotID
		md.Refs[name] = ref
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}

// DropRef removes a branch or tag. The main ref cannot be dropped.
func (t *Table) DropRef(ctx context.Context, name string) error {
	if name == "" || name == "main" {
		return fmt.Errorf("%w: cannot drop main", ErrNoSuchRef)
	}
	return t.update(ctx, func(md *Metadata) error {
		if _, ok := md.Refs[name]; !ok {
			return fmt.Errorf("%w: %s", ErrNoSuchRef, name)
		}
		delete(md.Refs, name)
		md.LastUpdatedMS = time.Now().UTC().UnixMilli()
		return nil
	})
}
