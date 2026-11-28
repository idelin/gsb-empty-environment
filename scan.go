package iceberg

import (
	"fmt"
	"sort"
)

// ScanOptions selects a snapshot, predicate, and projection.
type ScanOptions struct {
	// Branch may be "main", another branch, or a tag. Ignored when
	// SnapshotID is non-zero.
	Branch string
	// SnapshotID pins an exact snapshot; zero means the branch head.
	SnapshotID int64
	// SchemaID selects the schema used for projection and predicate
	// evaluation. Zero means the table's current schema.
	SchemaID int
	Filter   Expr
	// Projection is a list of stable field IDs. nil means every field in the
	// selected schema. A non-nil empty slice projects no columns.
	Projection []FieldID
}

// ScanStats reports planning-time pruning.
type ScanStats struct {
	Manifests         int
	PrunedManifests   int
	DataFiles         int
	PrunedDataFiles   int
	DeleteFiles       int
	PrunedDeleteFiles int
}

// ScanTask is one data file together with the exact delete files that are
// visible to it.
type ScanTask struct {
	DataFile    DataFile
	DeleteFiles []DataFile
}

// ScanPlan is the output of planning. Read materializes and merges rows.
type ScanPlan struct {
	SnapshotID     int64
	SequenceNumber int64
	Schema         Schema
	Projection     []FieldID
	Filter         Expr
	Tasks          []ScanTask
	Stats          ScanStats
}

// PlanScan builds a scan plan from immutable metadata. It never mutates
// metadata and does not need to read data files.
func PlanScan(md Metadata, opts ScanOptions) (*ScanPlan, error) {
	if err := md.Validate(); err != nil {
		return nil, err
	}
	schema, err := md.CurrentSchema()
	if err != nil {
		return nil, err
	}
	if opts.SchemaID != 0 {
		s, ok := md.SchemaByID(opts.SchemaID)
		if !ok {
			return nil, fmt.Errorf("%w: schema %d", ErrSchema, opts.SchemaID)
		}
		schema = s
	}
	if err := validateExprFields(opts.Filter, schema); err != nil {
		return nil, err
	}
	proj := opts.Projection
	if proj == nil {
		proj = schema.FieldIDs()
	} else {
		proj = append([]FieldID(nil), proj...)
	}
	for _, id := range proj {
		if _, ok := schema.Field(id); !ok {
			return nil, fmt.Errorf("%w: projection field id %d is not in schema %d",
				ErrSchema, id, schema.SchemaID)
		}
	}
	plan := &ScanPlan{Schema: schema, Projection: proj, Filter: opts.Filter}
	var snapshot *Snapshot
	if opts.SnapshotID != 0 {
		s, ok := md.SnapshotByID(opts.SnapshotID)
		if !ok {
			return nil, fmt.Errorf("%w: %d", ErrNoSuchSnapshot, opts.SnapshotID)
		}
		snapshot = &s
	} else {
		branch := normalizeBranch(opts.Branch)
		if branch == "main" {
			if s, ok := md.CurrentSnapshot(); ok {
				snapshot = &s
			} else if opts.Branch != "" && opts.Branch != "main" {
				return nil, fmt.Errorf("%w: %s", ErrNoSuchRef, opts.Branch)
			}
		} else {
			ref, ok := md.Refs[branch]
			if !ok {
				return nil, fmt.Errorf("%w: %s", ErrNoSuchRef, branch)
			}
			s, ok := md.SnapshotByID(ref.SnapshotID)
			if !ok {
				return nil, fmt.Errorf("%w: %d", ErrNoSuchSnapshot, ref.SnapshotID)
			}
			snapshot = &s
		}
	}
	if snapshot == nil {
		return plan, nil
	}
	plan.SnapshotID = snapshot.ID
	plan.SequenceNumber = snapshot.SequenceNumber

	var deleteCandidates []DataFile
	for _, mf := range snapshot.ManifestList.Manifests {
		plan.Stats.Manifests++
		live := mf.LiveFiles()
		if len(live) == 0 {
			plan.Stats.PrunedManifests++
			continue
		}
		content := mf.Content
		if content == ContentData && !live[0].IsData() {
			content = live[0].Content
		}
		if content == ContentData {
			fileCount := 0
			pruned := 0
			matched := false
			for _, f := range live {
				if !f.IsData() {
					continue
				}
				fileCount++
				if opts.Filter != nil && !fileMayMatchExpr(&md, f, opts.Filter) {
					pruned++
					continue
				}
				matched = true
				plan.Tasks = append(plan.Tasks, ScanTask{DataFile: f})
			}
			plan.Stats.DataFiles += fileCount
			plan.Stats.PrunedDataFiles += pruned
			if fileCount > 0 && !matched {
				plan.Stats.PrunedManifests++
			}
		} else {
			for _, f := range live {
				if f.IsDelete() {
					deleteCandidates = append(deleteCandidates, f)
					plan.Stats.DeleteFiles++
				}
			}
		}
	}
	// Bind delete files to every surviving data file. This is deliberately
	// per-file: an old equality delete must not leak into a newer data file.
	for i := range plan.Tasks {
		task := &plan.Tasks[i]
		for _, del := range deleteCandidates {
			if deleteAppliesToTask(&md, task.DataFile, del) {
				task.DeleteFiles = append(task.DeleteFiles, del)
			}
		}
		sort.Slice(task.DeleteFiles, func(a, b int) bool {
			da, db := task.DeleteFiles[a], task.DeleteFiles[b]
			if da.SequenceNumber != db.SequenceNumber {
				return da.SequenceNumber < db.SequenceNumber
			}
			if da.Content != db.Content {
				return da.Content < db.Content
			}
			return da.Path < db.Path
		})
	}
	boundDeletes := map[string]bool{}
	for _, task := range plan.Tasks {
		for _, del := range task.DeleteFiles {
			boundDeletes[del.Path] = true
		}
	}
	plan.Stats.PrunedDeleteFiles = len(deleteCandidates) - len(boundDeletes)
	return plan, nil
}

func validateExprFields(expr Expr, schema Schema) error {
	if expr == nil {
		return nil
	}
	switch e := expr.(type) {
	case ConstantExpr:
		return nil
	case AndExpr:
		for _, c := range e.Children {
			if err := validateExprFields(c, schema); err != nil {
				return err
			}
		}
		return nil
	case OrExpr:
		for _, c := range e.Children {
			if err := validateExprFields(c, schema); err != nil {
				return err
			}
		}
		return nil
	case NotExpr:
		return validateExprFields(e.Child, schema)
	case Predicate:
		if _, ok := schema.Field(e.Field); !ok {
			return fmt.Errorf("%w: predicate field id %d is not in schema %d",
				ErrSchema, e.Field, schema.SchemaID)
		}
		return nil
	default:
		return fmt.Errorf("iceberg: unsupported expression %T", expr)
	}
}

func deleteAppliesToTask(md *Metadata, data, del DataFile) bool {
	if del.IsPosition() {
		// POSITION_DELETE uses <=: a delete written in the same commit may
		// refer to a data file from that commit.
		if data.SequenceNumber > del.SequenceNumber {
			return false
		}
		targets := positionDeleteTargets(del)
		if len(targets) > 0 {
			for _, p := range targets {
				if p == data.Path {
					return true
				}
			}
			return false
		}
		return deletePartitionApplies(md, del, data)
	}
	if del.IsEquality() {
		// EQUALITY_DELETE is strictly <: a delete must never remove rows
		// written by the same or a later transaction.
		if data.SequenceNumber >= del.SequenceNumber {
			return false
		}
		return deletePartitionApplies(md, del, data)
	}
	return false
}
