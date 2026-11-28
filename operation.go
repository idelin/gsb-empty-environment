package iceberg

import (
	"context"
	"fmt"
	"sort"
	"strings"
	"time"
)

// IsolationLevel controls how a stale handle is rebased onto a concurrent
// commit. Serializable is the safe default.
type IsolationLevel int

const (
	Serializable IsolationLevel = iota
	SnapshotIsolation
)

// CommitRequest contains exactly one operation plus commit options.
type CommitRequest struct {
	Branch    string
	Isolation IsolationLevel
	Now       time.Time

	Append    *AppendOperation
	RowDelta  *RowDeltaOperation
	Overwrite *OverwriteOperation
	Rewrite   *RewriteOperation
}

// AppendOperation adds data files without touching existing rows.
type AppendOperation struct {
	DataFiles []DataFile
}

// RowDeltaOperation adds data files and position/equality delete files.
// Newly added equality deletes receive the new snapshot sequence number and
// therefore cannot match data files added in the same snapshot.
type RowDeltaOperation struct {
	DataFiles           []DataFile
	PositionDeleteFiles []DataFile
	EqualityDeleteFiles []DataFile
}

// OverwriteOperation replaces whole data files. DeleteDataFilePaths and
// DeleteDeleteFilePaths identify files to remove; Filter is an additional
// file-level selector and, crucially, the conflict boundary used when a
// concurrent commit added files that may match the filter.
type OverwriteOperation struct {
	Filter                Expr
	DeleteDataFilePaths   []string
	DeleteDeleteFilePaths []string
	AddDataFiles          []DataFile
	AddDeleteFiles        []DataFile
}

// RewriteOperation replaces files without changing logical table contents.
// When PreserveSequences is true, an added file with a non-zero
// SequenceNumber keeps that sequence (useful when rewriting a data file that
// must remain visible to existing delete files).
type RewriteOperation struct {
	RemoveDataFilePaths   []string
	RemoveDeleteFilePaths []string
	AddDataFiles          []DataFile
	AddDeleteFiles        []DataFile
	PreserveSequences     bool
}

// Commit applies one operation using this handle's metadata generation and
// the catalog's CAS boundary.
func (t *Table) Commit(ctx context.Context, req CommitRequest) error {
	t.commitMu.Lock()
	defer t.commitMu.Unlock()
	op, err := operationFromRequest(req)
	if err != nil {
		return err
	}
	baseMD, baseVersion := t.snapshotState()
	md, version, err := t.catalog.commit(ctx, t.name, baseVersion, baseMD, op, commitOptions{
		Branch:    normalizeBranch(req.Branch),
		Isolation: req.Isolation,
		Now:       req.Now,
	})
	if err != nil {
		return err
	}
	t.setState(md, version)
	return nil
}

func operationFromRequest(req CommitRequest) (tableOperation, error) {
	count := 0
	var op tableOperation
	if req.Append != nil {
		count++
		op = req.Append
	}
	if req.RowDelta != nil {
		count++
		op = req.RowDelta
	}
	if req.Overwrite != nil {
		count++
		op = req.Overwrite
	}
	if req.Rewrite != nil {
		count++
		op = req.Rewrite
	}
	if count != 1 {
		return nil, fmt.Errorf("iceberg: commit request must contain exactly one operation")
	}
	return op, nil
}

// Append is the common append-only fast path.
func (t *Table) Append(ctx context.Context, files ...DataFile) error {
	return t.Commit(ctx, CommitRequest{Append: &AppendOperation{DataFiles: files}})
}

// AppendTo appends to a named branch (empty means main).
func (t *Table) AppendTo(ctx context.Context, branch string, files ...DataFile) error {
	return t.Commit(ctx, CommitRequest{
		Branch: branch,
		Append: &AppendOperation{DataFiles: files},
	})
}

// RowDelta commits data files and/or delete files atomically.
func (t *Table) RowDelta(ctx context.Context, delta RowDeltaOperation) error {
	return t.Commit(ctx, CommitRequest{RowDelta: &delta})
}

// Overwrite commits file replacement with a filter-based conflict boundary.
func (t *Table) Overwrite(ctx context.Context, op OverwriteOperation) error {
	return t.Commit(ctx, CommitRequest{Overwrite: &op})
}

// RewriteFiles atomically replaces data/delete files.
func (t *Table) RewriteFiles(ctx context.Context, op RewriteOperation) error {
	return t.Commit(ctx, CommitRequest{Rewrite: &op})
}

func normalizeBranch(branch string) string {
	if branch == "" {
		return "main"
	}
	return branch
}

type commitOptions struct {
	Branch    string
	Isolation IsolationLevel
	Now       time.Time
}

type tableOperation interface {
	operationName() string
	prepare(md *Metadata, parent *Snapshot, seq, snapID int64, opts commitOptions) (operationResult, error)
}

type operationResult struct {
	removals  map[fileKey]bool
	additions []DataFile
	summary   map[string]string
}

type fileKey struct {
	Content FileContent
	Path    string
}

func keyOf(f DataFile) fileKey { return fileKey{Content: f.Content, Path: f.Path} }

func (o *AppendOperation) operationName() string { return "append" }

func (o *AppendOperation) prepare(md *Metadata, parent *Snapshot, seq, snapID int64, opts commitOptions) (operationResult, error) {
	if len(o.DataFiles) == 0 {
		return operationResult{}, fmt.Errorf("iceberg: append requires at least one data file")
	}
	adds, err := prepareNewFiles(md, o.DataFiles, seq, false)
	if err != nil {
		return operationResult{}, err
	}
	for _, f := range adds {
		if !f.IsData() {
			return operationResult{}, fmt.Errorf("%w: append file %q is not a data file", ErrDataFile, f.Path)
		}
	}
	return operationResult{removals: map[fileKey]bool{}, additions: adds}, nil
}

func (o *RowDeltaOperation) operationName() string { return "row-delta" }

func (o *RowDeltaOperation) prepare(md *Metadata, parent *Snapshot, seq, snapID int64, opts commitOptions) (operationResult, error) {
	var input []DataFile
	input = append(input, o.DataFiles...)
	input = append(input, o.PositionDeleteFiles...)
	input = append(input, o.EqualityDeleteFiles...)
	if len(input) == 0 {
		return operationResult{}, fmt.Errorf("iceberg: row delta has no files")
	}
	adds, err := prepareNewFiles(md, input, seq, false)
	if err != nil {
		return operationResult{}, err
	}
	nData := len(o.DataFiles)
	nPos := len(o.PositionDeleteFiles)
	for i, f := range adds {
		switch {
		case i < nData:
			if !f.IsData() {
				return operationResult{}, fmt.Errorf("%w: row delta data file %q has delete content", ErrDataFile, f.Path)
			}
		case i < nData+nPos:
			if !f.IsPosition() {
				return operationResult{}, fmt.Errorf("%w: position delete %q has wrong content", ErrDataFile, f.Path)
			}
		default:
			if !f.IsEquality() {
				return operationResult{}, fmt.Errorf("%w: equality delete %q has wrong content", ErrDataFile, f.Path)
			}
		}
	}
	return operationResult{removals: map[fileKey]bool{}, additions: adds}, nil
}

func (o *OverwriteOperation) operationName() string { return "overwrite" }

func (o *OverwriteOperation) prepare(md *Metadata, parent *Snapshot, seq, snapID int64, opts commitOptions) (operationResult, error) {
	liveData, liveDeletes, err := liveFilesOfSnapshot(md, parent)
	if err != nil {
		return operationResult{}, err
	}
	removals := map[fileKey]bool{}
	if err := collectExplicitRemovals(removals, liveData, o.DeleteDataFilePaths); err != nil {
		return operationResult{}, err
	}
	if err := collectExplicitRemovals(removals, liveDeletes, o.DeleteDeleteFilePaths); err != nil {
		return operationResult{}, err
	}
	if o.Filter != nil {
		for _, f := range liveData {
			if fileMayMatchExpr(md, f, o.Filter) {
				removals[keyOf(f)] = true
			}
		}
	}
	input := append([]DataFile(nil), o.AddDataFiles...)
	input = append(input, o.AddDeleteFiles...)
	adds, err := prepareNewFiles(md, input, seq, false)
	if err != nil {
		return operationResult{}, err
	}
	for i, f := range adds {
		if i < len(o.AddDataFiles) && !f.IsData() {
			return operationResult{}, fmt.Errorf("%w: overwrite data file %q has delete content", ErrDataFile, f.Path)
		}
		if i >= len(o.AddDataFiles) && !f.IsDelete() {
			return operationResult{}, fmt.Errorf("%w: overwrite delete file %q has data content", ErrDataFile, f.Path)
		}
	}
	return operationResult{removals: removals, additions: adds}, nil
}

func (o *RewriteOperation) operationName() string { return "rewrite-files" }

func (o *RewriteOperation) prepare(md *Metadata, parent *Snapshot, seq, snapID int64, opts commitOptions) (operationResult, error) {
	liveData, liveDeletes, err := liveFilesOfSnapshot(md, parent)
	if err != nil {
		return operationResult{}, err
	}
	removals := map[fileKey]bool{}
	if err := collectExplicitRemovals(removals, liveData, o.RemoveDataFilePaths); err != nil {
		return operationResult{}, err
	}
	if err := collectExplicitRemovals(removals, liveDeletes, o.RemoveDeleteFilePaths); err != nil {
		return operationResult{}, err
	}
	input := append([]DataFile(nil), o.AddDataFiles...)
	input = append(input, o.AddDeleteFiles...)
	adds, err := prepareNewFiles(md, input, seq, o.PreserveSequences)
	if err != nil {
		return operationResult{}, err
	}
	for i, f := range adds {
		if i < len(o.AddDataFiles) && !f.IsData() {
			return operationResult{}, fmt.Errorf("%w: rewrite data file %q has delete content", ErrDataFile, f.Path)
		}
		if i >= len(o.AddDataFiles) && !f.IsDelete() {
			return operationResult{}, fmt.Errorf("%w: rewrite delete file %q has data content", ErrDataFile, f.Path)
		}
	}
	return operationResult{removals: removals, additions: adds}, nil
}

func liveFilesOfSnapshot(md *Metadata, snapshot *Snapshot) ([]DataFile, []DataFile, error) {
	if snapshot == nil {
		return nil, nil, nil
	}
	data, deletes := snapshot.ManifestList.LiveFiles()
	return data, deletes, nil
}

func collectExplicitRemovals(removals map[fileKey]bool, live []DataFile, paths []string) error {
	if len(paths) == 0 {
		return nil
	}
	byPath := make(map[string]DataFile, len(live))
	for _, f := range live {
		byPath[f.Path] = f
	}
	for _, p := range paths {
		f, ok := byPath[p]
		if !ok {
			return fmt.Errorf("%w: file %q is not live in the base snapshot", ErrDataFile, p)
		}
		removals[keyOf(f)] = true
	}
	return nil
}

func prepareNewFiles(md *Metadata, files []DataFile, seq int64, preserveSequences bool) ([]DataFile, error) {
	if _, err := md.DefaultSpec(); err != nil {
		return nil, err
	}
	out := make([]DataFile, 0, len(files))
	for _, src := range files {
		f := src.Clone()
		if f.SchemaID == 0 {
			f.SchemaID = md.SchemaID
		}
		if f.SpecID == 0 && md.DefaultSpecID != 0 {
			if len(f.Partition) == 0 || !partitionKeysMatchSpec(md, 0, f.Partition) {
				f.SpecID = md.DefaultSpecID
			}
		}
		if f.Format == "" {
			f.Format = "parquet"
		}
		if preserveSequences && f.SequenceNumber > 0 {
			// Keep the explicitly supplied data sequence so existing
			// deletes retain their visibility relationship.
		} else {
			f.SequenceNumber = seq
		}
		if f.RecordCount < 0 || f.FileSizeInBytes < 0 {
			return nil, fmt.Errorf("%w: file %q has negative counts", ErrDataFile, f.Path)
		}
		if err := f.Validate(); err != nil {
			return nil, err
		}
		if f.IsEquality() {
			schema, ok := md.SchemaByID(f.SchemaID)
			if !ok {
				return nil, fmt.Errorf("%w: equality delete %q references unknown schema %d",
					ErrDataFile, f.Path, f.SchemaID)
			}
			for _, id := range f.EqualityFieldIDs {
				if _, ok := schema.Field(id); !ok {
					return nil, fmt.Errorf("%w: equality delete %q references field id %d absent from schema %d",
						ErrDataFile, f.Path, id, schema.SchemaID)
				}
			}
		}
		if _, ok := md.SpecByID(f.SpecID); !ok {
			return nil, fmt.Errorf("%w: file %q references unknown partition spec %d",
				ErrDataFile, f.Path, f.SpecID)
		}
		out = append(out, f)
	}
	// Detect duplicate addition paths before they reach a manifest.
	seen := map[string]bool{}
	for _, f := range out {
		if seen[f.Path] {
			return nil, fmt.Errorf("%w: duplicate added file %q", ErrDataFile, f.Path)
		}
		seen[f.Path] = true
	}
	return out, nil
}

func partitionKeysMatchSpec(md *Metadata, specID int, partition map[FieldID]any) bool {
	spec, ok := md.SpecByID(specID)
	if !ok {
		return false
	}
	if len(partition) != len(spec.Fields) {
		return false
	}
	for _, f := range spec.Fields {
		if _, ok := partition[f.FieldID]; !ok {
			return false
		}
	}
	return true
}

func (c *Catalog) commit(ctx context.Context, name string, baseVersion int64, baseMD Metadata, op tableOperation, opts commitOptions) (Metadata, int64, error) {
	if err := ctx.Err(); err != nil {
		return Metadata{}, 0, err
	}
	if opts.Branch == "" {
		opts.Branch = "main"
	}
	if opts.Now.IsZero() {
		opts.Now = time.Now().UTC()
	}

	c.mu.Lock()
	defer c.mu.Unlock()
	e, ok := c.tables[name]
	if !ok {
		return Metadata{}, 0, fmt.Errorf("%w: %s", ErrTableNotFound, name)
	}
	cur := e.metadata.Clone()
	if e.version != baseVersion {
		if err := validateRebase(baseMD, cur, op, opts); err != nil {
			return Metadata{}, 0, err
		}
	}
	seq := cur.LastSequenceNumber + 1
	snapID := nextSnapshotID(&cur)
	if err := applyOperation(&cur, op, seq, snapID, opts); err != nil {
		return Metadata{}, 0, err
	}
	if err := cur.Validate(); err != nil {
		return Metadata{}, 0, err
	}
	e.metadata = cur.Clone()
	e.version++
	return cur.Clone(), e.version, nil
}

func nextSnapshotID(md *Metadata) int64 {
	var max int64
	for _, s := range md.Snapshots {
		if s.ID > max {
			max = s.ID
		}
	}
	return max + 1
}

func branchHead(md *Metadata, branch string) (int64, error) {
	branch = normalizeBranch(branch)
	if branch == "main" {
		return md.CurrentSnapshotID, nil
	}
	ref, ok := md.Refs[branch]
	if !ok {
		return 0, fmt.Errorf("%w: branch %q", ErrNoSuchRef, branch)
	}
	if ref.Type != BranchRef {
		return 0, fmt.Errorf("iceberg: ref %q is a %s, not a branch", branch, ref.Type)
	}
	return ref.SnapshotID, nil
}

func applyOperation(md *Metadata, op tableOperation, seq, snapID int64, opts commitOptions) error {
	if md.Refs == nil {
		md.Refs = map[string]SnapshotRef{}
	}
	headID, err := branchHead(md, opts.Branch)
	if err != nil {
		return err
	}
	var parent *Snapshot
	if headID != 0 {
		s, ok := md.SnapshotByID(headID)
		if !ok {
			return fmt.Errorf("%w: branch %q points at missing snapshot %d",
				ErrNoSuchSnapshot, opts.Branch, headID)
		}
		parent = &s
	}
	result, err := op.prepare(md, parent, seq, snapID, opts)
	if err != nil {
		return err
	}
	ml, err := buildManifestList(md, parent, seq, snapID, result.removals, result.additions)
	if err != nil {
		return err
	}
	nowMS := opts.Now.UnixMilli()
	snapshot := Snapshot{
		ID:             snapID,
		ParentID:       headID,
		SequenceNumber: seq,
		TimestampMS:    nowMS,
		SchemaID:       md.SchemaID,
		Summary:        map[string]string{"operation": op.operationName()},
		ManifestList:   ml,
	}
	for k, v := range result.summary {
		snapshot.Summary[k] = v
	}
	fillSnapshotSummary(&snapshot, parent, result)
	md.Snapshots = append(md.Snapshots, snapshot)
	md.LastSequenceNumber = seq
	md.LastUpdatedMS = nowMS
	if opts.Branch == "main" {
		md.CurrentSnapshotID = snapID
		ref := md.Refs["main"]
		ref.Type = BranchRef
		ref.SnapshotID = snapID
		md.Refs["main"] = ref
	} else {
		ref := md.Refs[opts.Branch]
		ref.SnapshotID = snapID
		ref.Type = BranchRef
		md.Refs[opts.Branch] = ref
	}
	md.SnapshotLog = append(md.SnapshotLog, SnapshotLogEntry{SnapshotID: snapID, TimestampMS: nowMS})
	return nil
}

func fillSnapshotSummary(snapshot *Snapshot, parent *Snapshot, result operationResult) {
	var beforeData, beforeDeletes []DataFile
	if parent != nil {
		beforeData, beforeDeletes = parent.ManifestList.LiveFiles()
	}
	var addedData, addedDeletes int
	var addedRecords int64
	for _, f := range result.additions {
		if f.IsData() {
			addedData++
			addedRecords += f.RecordCount
		} else {
			addedDeletes++
		}
	}
	afterData, afterDeletes := snapshot.ManifestList.LiveFiles()
	var afterRecords int64
	for _, f := range afterData {
		afterRecords += f.RecordCount
	}
	removedData := len(beforeData) - (len(afterData) - addedData)
	removedDeletes := len(beforeDeletes) - (len(afterDeletes) - addedDeletes)
	if snapshot.Summary == nil {
		snapshot.Summary = map[string]string{}
	}
	snapshot.Summary["added-data-files"] = fmt.Sprint(addedData)
	snapshot.Summary["added-delete-files"] = fmt.Sprint(addedDeletes)
	snapshot.Summary["added-records"] = fmt.Sprint(addedRecords)
	snapshot.Summary["removed-data-files"] = fmt.Sprint(maxInt(removedData, 0))
	snapshot.Summary["removed-delete-files"] = fmt.Sprint(maxInt(removedDeletes, 0))
	snapshot.Summary["total-data-files"] = fmt.Sprint(len(afterData))
	snapshot.Summary["total-delete-files"] = fmt.Sprint(len(afterDeletes))
	snapshot.Summary["total-records"] = fmt.Sprint(afterRecords)
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

func buildManifestList(md *Metadata, parent *Snapshot, seq, snapID int64, removals map[fileKey]bool, additions []DataFile) (ManifestList, error) {
	var manifests []ManifestFile
	used := map[string]bool{}
	if parent != nil {
		for _, mf := range parent.ManifestList.Manifests {
			if mf.Path != "" {
				used[mf.Path] = true
			}
		}
	}
	idx := 0
	nextPath := func() string {
		for {
			p := manifestPath(md.Location, snapID, idx)
			idx++
			if !used[p] {
				used[p] = true
				return p
			}
		}
	}
	if parent != nil {
		for _, mf := range parent.ManifestList.Manifests {
			entries := make([]ManifestEntry, 0, len(mf.Entries))
			changed := false
			for _, e := range mf.Entries {
				if e.Status != EntryDeleted && removals[keyOf(e.DataFile)] {
					changed = true
					continue
				}
				entries = append(entries, e.Clone())
			}
			if len(entries) == 0 {
				continue
			}
			if changed {
				mf.Entries = entries
				for i := range mf.Entries {
					if mf.Entries[i].Status == EntryAdded {
						mf.Entries[i].Status = EntryExisting
					}
				}
				mf.Path = nextPath()
				mf.SequenceNumber = seq
				mf.AddedSnapshotID = snapID
				live := mf.LiveFiles()
				if len(live) > 0 {
					mf.MinSequenceNumber = live[0].SequenceNumber
					for _, f := range live[1:] {
						if f.SequenceNumber < mf.MinSequenceNumber {
							mf.MinSequenceNumber = f.SequenceNumber
						}
					}
				}
				if spec, ok := md.SpecByID(mf.SpecID); ok {
					mf.PartitionSummary = summarizePartitions(spec, live)
				}
			} else {
				used[mf.Path] = true
			}
			manifests = append(manifests, mf.Clone())
		}
	}
	groups := map[fileKey][]DataFile{}
	for _, f := range additions {
		k := fileKey{Content: f.Content, Path: ""} // group key only uses content + spec
		k.Path = fmt.Sprintf("%d", f.SpecID)
		groups[k] = append(groups[k], f)
	}
	order := make([]fileKey, 0, len(groups))
	for k := range groups {
		order = append(order, k)
	}
	sort.Slice(order, func(i, j int) bool {
		if order[i].Content != order[j].Content {
			return order[i].Content < order[j].Content
		}
		return order[i].Path < order[j].Path
	})
	for _, k := range order {
		files := groups[k]
		if len(files) == 0 {
			continue
		}
		specID := files[0].SpecID
		minSeq := files[0].SequenceNumber
		entries := make([]ManifestEntry, len(files))
		for i, f := range files {
			if f.SequenceNumber < minSeq {
				minSeq = f.SequenceNumber
			}
			entries[i] = ManifestEntry{Status: EntryAdded, SnapshotID: snapID, DataFile: f}
		}
		mf := ManifestFile{
			Path:              nextPath(),
			SpecID:            specID,
			Content:           k.Content,
			SequenceNumber:    seq,
			MinSequenceNumber: minSeq,
			AddedSnapshotID:   snapID,
			Entries:           entries,
		}
		if spec, ok := md.SpecByID(specID); ok {
			mf.PartitionSummary = summarizePartitions(spec, files)
		}
		manifests = append(manifests, mf)
	}
	return ManifestList{Path: manifestListPath(md.Location, snapID), Manifests: manifests}, nil
}

func manifestPath(location string, snapID int64, index int) string {
	base := strings.TrimRight(location, "/")
	name := fmt.Sprintf("%d-m%d.avro", snapID, index)
	if base == "" {
		return "metadata/" + name
	}
	return base + "/metadata/" + name
}

func manifestListPath(location string, snapID int64) string {
	base := strings.TrimRight(location, "/")
	name := fmt.Sprintf("snap-%d.avro", snapID)
	if base == "" {
		return "metadata/" + name
	}
	return base + "/metadata/" + name
}
