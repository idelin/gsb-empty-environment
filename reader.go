package iceberg

import (
	"context"
	"fmt"
	"sort"
	"sync"
)

// FileLoader materializes the rows of a data/delete file. Rows must be keyed
// by stable field IDs. Position delete files may either describe
// (file_path,pos) records or rely on DataFile.DeletePositions.
type FileLoader interface {
	Load(ctx context.Context, path string) ([]Record, error)
}

// Read materializes every scan task, applies position/equality deletes,
// evaluates the filter on the merged logical row, and projects by field ID.
func (p *ScanPlan) Read(ctx context.Context, loader FileLoader) ([]Record, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	var out []Record
	for _, task := range p.Tasks {
		rows, err := p.readTask(ctx, loader, task)
		if err != nil {
			return nil, err
		}
		out = append(out, rows...)
	}
	return out, nil
}

// ReadTask materializes one data file with its bound deletes.
func (p *ScanPlan) ReadTask(ctx context.Context, loader FileLoader, task ScanTask) ([]Record, error) {
	return p.readTask(ctx, loader, task)
}

func (p *ScanPlan) readTask(ctx context.Context, loader FileLoader, task ScanTask) ([]Record, error) {
	if err := ctx.Err(); err != nil {
		return nil, err
	}
	if loader == nil {
		return nil, fmt.Errorf("iceberg: a FileLoader is required to read data file %q", task.DataFile.Path)
	}
	rows, err := loader.Load(ctx, task.DataFile.Path)
	if err != nil {
		return nil, fmt.Errorf("iceberg: load data file %q: %w", task.DataFile.Path, err)
	}
	positions := map[int64]bool{}
	var equalityDeletes [][]Record
	for _, del := range task.DeleteFiles {
		if del.IsPosition() {
			pos, err := loadPositionDeletes(ctx, loader, del, task.DataFile.Path)
			if err != nil {
				return nil, err
			}
			for _, x := range pos {
				positions[x] = true
			}
			continue
		}
		if del.IsEquality() {
			vals, err := loadEqualityDeletes(ctx, loader, del)
			if err != nil {
				return nil, err
			}
			equalityDeletes = append(equalityDeletes, vals)
		}
	}
	out := make([]Record, 0, len(rows))
	for i, row := range rows {
		if err := ctx.Err(); err != nil {
			return nil, err
		}
		if positions[int64(i)] {
			continue
		}
		deleted := false
		for _, dels := range equalityDeletes {
			for _, d := range dels {
				if equalityDeleteMatches(p.Schema, d, row) {
					deleted = true
					break
				}
			}
			if deleted {
				break
			}
		}
		if deleted {
			continue
		}
		if p.Filter != nil {
			ok, err := Evaluate(p.Filter, p.Schema, row)
			if err != nil {
				return nil, err
			}
			if !ok {
				continue
			}
		}
		out = append(out, projectRecord(row, p.Projection))
	}
	return out, nil
}

func projectRecord(row Record, projection []FieldID) Record {
	out := make(Record, len(projection))
	for _, id := range projection {
		out[id] = row[id]
	}
	return out
}

func equalityDeleteMatches(schema Schema, del Record, row Record) bool {
	for id, want := range del {
		// Delete records produced by callers may contain helper values; only
		// equality columns matter. The caller has already reduced delete rows
		// to their equality field IDs, so every key here is significant.
		if !valuesEqual(schema, id, row[id], want) {
			return false
		}
	}
	return true
}

func valuesEqual(schema Schema, id FieldID, a, b any) bool {
	if a == nil || b == nil {
		return a == nil && b == nil
	}
	f, ok := schema.Field(id)
	if !ok {
		return fmt.Sprint(a) == fmt.Sprint(b)
	}
	c, err := CompareValues(f.Type, a, b)
	return err == nil && c == 0
}

func loadPositionDeletes(ctx context.Context, loader FileLoader, del DataFile, dataPath string) ([]int64, error) {
	var out []int64
	if vals, ok := del.DeletePositions[dataPath]; ok {
		out = append(out, vals...)
	}
	if del.RecordCount == 0 && len(out) == 0 {
		return nil, nil
	}
	targets := positionDeleteTargets(del)
	if len(targets) > 0 {
		found := false
		for _, t := range targets {
			if t == dataPath {
				found = true
				break
			}
		}
		if !found {
			return nil, nil
		}
	}
	if loader != nil {
		rows, err := loader.Load(ctx, del.Path)
		if err != nil {
			if len(out) > 0 {
				// The metadata carried positions; a missing auxiliary file
				// does not invalidate a plan built from manifests.
				return out, nil
			}
			return nil, fmt.Errorf("iceberg: load position delete file %q: %w", del.Path, err)
		}
		for _, row := range rows {
			path, _ := row[PositionDeleteFilePathFieldID].(string)
			if path != "" && path != dataPath {
				continue
			}
			n, err := toInt64(row[PositionDeletePosFieldID])
			if err != nil {
				continue
			}
			out = append(out, n)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out, nil
}

func loadEqualityDeletes(ctx context.Context, loader FileLoader, del DataFile) ([]Record, error) {
	var rows []Record
	if len(del.EqualityValues) > 0 {
		rows = make([]Record, len(del.EqualityValues))
		for i, r := range del.EqualityValues {
			rows[i] = r.Clone()
		}
	} else {
		if loader == nil {
			if del.RecordCount == 0 {
				return nil, nil
			}
			return nil, fmt.Errorf("iceberg: equality delete %q has no inline values and no loader", del.Path)
		}
		loaded, err := loader.Load(ctx, del.Path)
		if err != nil {
			if del.RecordCount == 0 {
				return nil, nil
			}
			return nil, fmt.Errorf("iceberg: load equality delete file %q: %w", del.Path, err)
		}
		rows = loaded
	}
	out := make([]Record, 0, len(rows))
	for _, row := range rows {
		trimmed := make(Record, len(del.EqualityFieldIDs))
		for _, id := range del.EqualityFieldIDs {
			v, ok := row[id]
			if !ok {
				// A null is a meaningful equality value. Missing columns
				// from an older schema project as null.
				v = nil
			}
			trimmed[id] = v
		}
		out = append(out, trimmed)
	}
	return out, nil
}

// PositionDeleteRecord builds a position-delete row using reserved Iceberg
// field IDs.
func PositionDeleteRecord(filePath string, pos int64) Record {
	return Record{
		PositionDeleteFilePathFieldID: filePath,
		PositionDeletePosFieldID:      pos,
	}
}

// MemoryFileStore is a small FileLoader for tests and embedded use.
type MemoryFileStore struct {
	mu    sync.RWMutex
	files map[string][]Record
}

func NewMemoryFileStore() *MemoryFileStore {
	return &MemoryFileStore{files: make(map[string][]Record)}
}

func (s *MemoryFileStore) Put(path string, rows []Record) {
	cp := make([]Record, len(rows))
	for i, r := range rows {
		cp[i] = r.Clone()
	}
	s.mu.Lock()
	s.files[path] = cp
	s.mu.Unlock()
}

func (s *MemoryFileStore) Delete(path string) {
	s.mu.Lock()
	delete(s.files, path)
	s.mu.Unlock()
}

func (s *MemoryFileStore) Has(path string) bool {
	s.mu.RLock()
	defer s.mu.RUnlock()
	_, ok := s.files[path]
	return ok
}

func (s *MemoryFileStore) Load(_ context.Context, path string) ([]Record, error) {
	s.mu.RLock()
	rows, ok := s.files[path]
	s.mu.RUnlock()
	if !ok {
		return nil, fmt.Errorf("iceberg: file %q not found", path)
	}
	out := make([]Record, len(rows))
	for i, r := range rows {
		out[i] = r.Clone()
	}
	return out, nil
}
