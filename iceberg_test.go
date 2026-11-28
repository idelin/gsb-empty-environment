package iceberg

import (
	"context"
	"errors"
	"reflect"
	"testing"
	"time"
)

func testCatalog(t *testing.T, schema Schema, spec *PartitionSpec) (*Catalog, *Table) {
	t.Helper()
	cat := NewCatalog()
	tbl, err := cat.CreateTable(context.Background(), TableConfig{
		Name:          "t",
		Location:      "mem://warehouse/t",
		Schema:        schema,
		PartitionSpec: spec,
	})
	if err != nil {
		t.Fatalf("CreateTable: %v", err)
	}
	return cat, tbl
}

func TestEqualityDeleteStrictSequenceProtectsSameCommitUpsert(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{
		{ID: 1, Name: "id", Type: LongType(), Required: true},
		{ID: 2, Name: "value", Type: StringType()},
	}}
	_, tbl := testCatalog(t, schema, nil)
	store := NewMemoryFileStore()

	store.Put("d1", []Record{{1: int64(1), 2: "old"}})
	if err := tbl.Append(ctx, DataFile{Path: "d1", RecordCount: 1}); err != nil {
		t.Fatalf("append d1: %v", err)
	}

	// Same-transaction upsert: new row and equality delete have the same
	// sequence number, so the delete must not see the new row.
	store.Put("d2", []Record{{1: int64(1), 2: "new"}})
	err := tbl.RowDelta(ctx, RowDeltaOperation{
		DataFiles: []DataFile{{Path: "d2", RecordCount: 1}},
		EqualityDeleteFiles: []DataFile{{
			Path:             "eq1",
			Content:          ContentEqualityDeletes,
			RecordCount:      1,
			EqualityFieldIDs: []FieldID{1},
			EqualityValues:   []Record{{1: int64(1)}},
		}},
	})
	if err != nil {
		t.Fatalf("row delta: %v", err)
	}

	md := tbl.Metadata()
	if md.LastSequenceNumber != 2 {
		t.Fatalf("last sequence = %d, want 2", md.LastSequenceNumber)
	}
	plan, err := PlanScan(md, ScanOptions{})
	if err != nil {
		t.Fatalf("plan: %v", err)
	}
	for _, task := range plan.Tasks {
		switch task.DataFile.Path {
		case "d1":
			if len(task.DeleteFiles) != 1 {
				t.Fatalf("d1 delete count = %d, want 1", len(task.DeleteFiles))
			}
		case "d2":
			if len(task.DeleteFiles) != 0 {
				t.Fatalf("d2 must not bind same-sequence equality delete, got %d", len(task.DeleteFiles))
			}
		}
	}
	rows, err := plan.Read(ctx, store)
	if err != nil {
		t.Fatalf("read: %v", err)
	}
	if len(rows) != 1 {
		t.Fatalf("rows = %v, want only the new upsert row", rows)
	}
	if got := rows[0][2]; got != "new" {
		t.Fatalf("surviving value = %v, want new", got)
	}
}

func TestPositionDeleteUsesLessThanOrEqual(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	_, tbl := testCatalog(t, schema, nil)
	store := NewMemoryFileStore()

	store.Put("old", []Record{{1: int64(1)}})
	if err := tbl.Append(ctx, DataFile{Path: "old", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	store.Put("new", []Record{{1: int64(2)}})
	err := tbl.RowDelta(ctx, RowDeltaOperation{
		DataFiles: []DataFile{{Path: "new", RecordCount: 1}},
		PositionDeleteFiles: []DataFile{{
			Path:                "pos-same-commit",
			Content:             ContentPositionDeletes,
			RecordCount:         2,
			ReferencedDataFiles: []string{"old", "new"},
			DeletePositions:     map[string][]int64{"old": {0}, "new": {0}},
		}},
	})
	if err != nil {
		t.Fatal(err)
	}
	plan, err := PlanScan(tbl.Metadata(), ScanOptions{})
	if err != nil {
		t.Fatal(err)
	}
	for _, task := range plan.Tasks {
		if len(task.DeleteFiles) != 1 {
			t.Fatalf("%s delete count = %d, want 1 (<= applies to same sequence)",
				task.DataFile.Path, len(task.DeleteFiles))
		}
	}
	rows, err := plan.Read(ctx, store)
	if err != nil {
		t.Fatal(err)
	}
	if len(rows) != 0 {
		t.Fatalf("position deletes did not apply at <=: %v", rows)
	}
}

func ts(year int, month time.Month, day, hour, minute int) int64 {
	return time.Date(year, month, day, hour, minute, 0, 0, time.UTC).UnixMicro()
}

func TestPartitionEvolutionDayToHourPrunesAcrossSpecs(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{
		{ID: 1, Name: "ts", Type: TimestampType(), Required: true},
		{ID: 2, Name: "v", Type: StringType()},
	}}
	daySpec := PartitionSpec{Fields: []PartitionField{{
		SourceID: 1, FieldID: 1000, Name: "ts_day", Transform: Day(),
	}}}
	_, tbl := testCatalog(t, schema, &daySpec)
	store := NewMemoryFileStore()

	t0030 := ts(2024, 1, 1, 0, 30)
	t1230 := ts(2024, 1, 1, 12, 30)
	opStore := func(path string, rows []Record) { store.Put(path, rows) }
	opStore("day-file", []Record{
		{1: t0030, 2: "old-0030"},
		{1: t1230, 2: "old-1230"},
	})
	dayPart, _ := daySpec.Partition(schema, Record{1: t0030})
	if err := tbl.Append(ctx, DataFile{
		Path: "day-file", SpecID: 0, Partition: dayPart, RecordCount: 2,
		LowerBounds: map[FieldID]any{1: ts(2024, 1, 1, 0, 0)},
		UpperBounds: map[FieldID]any{1: ts(2024, 1, 1, 23, 59)},
	}); err != nil {
		t.Fatal(err)
	}

	hourSpecID, err := tbl.AddPartitionSpec(ctx, PartitionSpec{Fields: []PartitionField{{
		SourceID: 1, FieldID: 1001, Name: "ts_hour", Transform: Hour(),
	}}})
	if err != nil {
		t.Fatalf("add hour spec: %v", err)
	}
	new1230 := ts(2024, 1, 1, 12, 30)
	new1330 := ts(2024, 1, 1, 13, 30)
	opStore("hour-12", []Record{{1: new1230, 2: "new-1230"}})
	opStore("hour-13", []Record{{1: new1330, 2: "new-1330"}})
	for _, item := range []struct {
		path string
		t    int64
	}{
		{"hour-12", new1230},
		{"hour-13", new1330},
	} {
		hourPart, err := PartitionSpec{
			SpecID: hourSpecID,
			Fields: []PartitionField{{SourceID: 1, FieldID: 1001, Name: "ts_hour", Transform: Hour()}},
		}.Partition(schema, Record{1: item.t})
		if err != nil {
			t.Fatal(err)
		}
		start := time.UnixMicro(item.t).Truncate(time.Hour).UnixMicro()
		if err := tbl.Append(ctx, DataFile{
			Path: item.path, SpecID: hourSpecID, Partition: hourPart, RecordCount: 1,
			LowerBounds: map[FieldID]any{1: start},
			UpperBounds: map[FieldID]any{1: start + int64(time.Hour/time.Microsecond) - 1},
		}); err != nil {
			t.Fatal(err)
		}
	}

	filter := Between(1, ts(2024, 1, 1, 12, 0), ts(2024, 1, 1, 12, 59))
	plan, err := PlanScan(tbl.Metadata(), ScanOptions{Filter: filter, Projection: []FieldID{1, 2}})
	if err != nil {
		t.Fatal(err)
	}
	paths := map[string]bool{}
	for _, task := range plan.Tasks {
		paths[task.DataFile.Path] = true
	}
	if !paths["day-file"] || !paths["hour-12"] {
		t.Fatalf("expected old day file and new hour-12 file, got %v", paths)
	}
	if paths["hour-13"] {
		t.Fatalf("hour-13 should be pruned by its new-spec partition")
	}
	if plan.Stats.PrunedDataFiles == 0 {
		t.Fatalf("expected at least one pruned data file, stats=%+v", plan.Stats)
	}
	rows, err := plan.Read(ctx, store)
	if err != nil {
		t.Fatal(err)
	}
	if len(rows) != 2 {
		t.Fatalf("rows = %v, want old-1230 and new-1230", rows)
	}
	values := map[string]bool{}
	for _, r := range rows {
		values[r[2].(string)] = true
	}
	if !values["old-1230"] || !values["new-1230"] || values["old-0030"] || values["new-1330"] {
		t.Fatalf("unexpected filtered rows: %v", values)
	}
}

func TestColumnRenameAndAddReadByFieldID(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{
		{ID: 1, Name: "id", Type: LongType(), Required: true},
		{ID: 2, Name: "amount", Type: DoubleType()},
	}}
	_, tbl := testCatalog(t, schema, nil)
	store := NewMemoryFileStore()
	store.Put("d1", []Record{{1: int64(9), 2: 12.5}})
	if err := tbl.Append(ctx, DataFile{Path: "d1", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	if err := tbl.RenameColumn(ctx, 2, "total_amount"); err != nil {
		t.Fatal(err)
	}
	if err := tbl.AddColumn(ctx, "note", StringType(), false, ""); err != nil {
		t.Fatal(err)
	}
	if err := tbl.DropColumn(ctx, 1); err != nil {
		t.Fatal(err)
	}

	md := tbl.Metadata()
	cur, _ := md.CurrentSchema()
	if f, _ := cur.FieldByName("total_amount"); f.ID != 2 {
		t.Fatalf("renamed field id = %d, want 2", f.ID)
	}
	if _, ok := cur.FieldByName("amount"); ok {
		t.Fatalf("old name still present in current schema")
	}
	if old, _ := md.SchemaByID(0); old.Fields[1].Name != "amount" {
		t.Fatalf("historical schema was mutated: %+v", old.Fields)
	}

	plan, err := PlanScan(md, ScanOptions{Projection: []FieldID{2, 3}})
	if err != nil {
		t.Fatal(err)
	}
	if f, _ := plan.Schema.Field(2); f.Name != "total_amount" {
		t.Fatalf("plan schema name = %q", f.Name)
	}
	rows, err := plan.Read(ctx, store)
	if err != nil {
		t.Fatal(err)
	}
	if len(rows) != 1 {
		t.Fatalf("rows = %v", rows)
	}
	if rows[0][2] != 12.5 {
		t.Fatalf("renamed historical value = %v, want 12.5", rows[0][2])
	}
	if v, ok := rows[0][3]; !ok || v != nil {
		t.Fatalf("new column should project as nil, got %v (present=%v)", v, ok)
	}
	if _, ok := rows[0][1]; ok {
		t.Fatalf("dropped column leaked into projection")
	}
}

func TestOptimisticAppendMergeAndConflictBoundaries(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{
		{ID: 1, Name: "id", Type: LongType(), Required: true},
		{ID: 2, Name: "v", Type: StringType()},
	}}
	cat, tbl := testCatalog(t, schema, nil)
	store := NewMemoryFileStore()
	store.Put("base", []Record{{1: int64(0), 2: "base"}})
	if err := tbl.Append(ctx, DataFile{Path: "base", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}

	// Two stale handles appending concurrently: both should merge.
	a, _ := cat.LoadTable(ctx, "t")
	b, _ := cat.LoadTable(ctx, "t")
	store.Put("a", []Record{{1: int64(1), 2: "a"}})
	store.Put("b", []Record{{1: int64(2), 2: "b"}})
	if err := a.Append(ctx, DataFile{Path: "a", RecordCount: 1}); err != nil {
		t.Fatalf("append a: %v", err)
	}
	if err := b.Append(ctx, DataFile{Path: "b", RecordCount: 1}); err != nil {
		t.Fatalf("stale append b should merge: %v", err)
	}
	md := b.Metadata()
	plan, _ := PlanScan(md, ScanOptions{})
	if len(plan.Tasks) != 3 {
		t.Fatalf("data files = %d, want 3", len(plan.Tasks))
	}
	if md.LastSequenceNumber != 3 {
		t.Fatalf("sequence = %d, want 3", md.LastSequenceNumber)
	}

	// A concurrent data file matching an overwrite filter must conflict.
	c, _ := cat.LoadTable(ctx, "t")
	d, _ := cat.LoadTable(ctx, "t")
	store.Put("c", []Record{{1: int64(42), 2: "c"}})
	if err := c.Append(ctx, DataFile{
		Path: "c", RecordCount: 1,
		LowerBounds: map[FieldID]any{1: int64(42)},
		UpperBounds: map[FieldID]any{1: int64(42)},
	}); err != nil {
		t.Fatal(err)
	}
	store.Put("replacement", []Record{{1: int64(42), 2: "replacement"}})
	err := d.Overwrite(ctx, OverwriteOperation{
		Filter:       Equal(1, int64(42)),
		AddDataFiles: []DataFile{{Path: "replacement", RecordCount: 1}},
	})
	if !errors.Is(err, ErrValidationConflict) {
		t.Fatalf("overwrite error = %v, want ErrValidationConflict", err)
	}

	// A concurrent data file matching an equality delete must conflict.
	e, _ := cat.LoadTable(ctx, "t")
	f, _ := cat.LoadTable(ctx, "t")
	store.Put("e", []Record{{1: int64(7), 2: "e"}})
	if err := e.Append(ctx, DataFile{
		Path: "e", RecordCount: 1,
		LowerBounds: map[FieldID]any{1: int64(7)},
		UpperBounds: map[FieldID]any{1: int64(7)},
	}); err != nil {
		t.Fatal(err)
	}
	err = f.RowDelta(ctx, RowDeltaOperation{
		EqualityDeleteFiles: []DataFile{{
			Path:             "eq7",
			Content:          ContentEqualityDeletes,
			RecordCount:      1,
			EqualityFieldIDs: []FieldID{1},
			EqualityValues:   []Record{{1: int64(7)}},
		}},
	})
	if !errors.Is(err, ErrValidationConflict) {
		t.Fatalf("row delta error = %v, want ErrValidationConflict", err)
	}
}

func TestExpireSnapshotsRetainsSharedFilesForRefs(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	_, tbl := testCatalog(t, schema, nil)

	if err := tbl.Append(ctx, DataFile{Path: "A", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	snap1, _ := tbl.CurrentSnapshot()
	if err := tbl.CreateTag(ctx, "pin-a", snap1.ID); err != nil {
		t.Fatal(err)
	}
	if err := tbl.Append(ctx, DataFile{Path: "B", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	snap2, _ := tbl.CurrentSnapshot()
	if err := tbl.CreateBranch(ctx, "audit", snap2.ID); err != nil {
		t.Fatal(err)
	}
	if err := tbl.RewriteFiles(ctx, RewriteOperation{RemoveDataFilePaths: []string{"B"}}); err != nil {
		t.Fatal(err)
	}
	if err := tbl.Append(ctx, DataFile{Path: "C", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	snap4, _ := tbl.CurrentSnapshot()
	mdBefore := tbl.Metadata()
	snap1MD, _ := mdBefore.SnapshotByID(snap1.ID)
	manifestA := snap1MD.ManifestList.Manifests[0].Path
	snap2MD, _ := mdBefore.SnapshotByID(snap2.ID)
	var manifestB string
	for _, mf := range snap2MD.ManifestList.Manifests {
		for _, e := range mf.Entries {
			if e.DataFile.Path == "B" {
				manifestB = mf.Path
			}
		}
	}
	if manifestB == "" {
		t.Fatal("could not find manifest carrying B")
	}

	res1, err := tbl.ExpireSnapshots(ctx, ExpireOptions{MinSnapshotsToKeep: 1})
	if err != nil {
		t.Fatalf("expire 1: %v", err)
	}
	if contains(res1.RemovedFilePaths, "A") || contains(res1.RemovedFilePaths, "B") ||
		contains(res1.RemovedFilePaths, "C") {
		t.Fatalf("retained refs lost files: %v", res1.RemovedFilePaths)
	}
	if !containsInt64(res1.RetainedSnapshotIDs, snap2.ID) {
		t.Fatalf("audit branch snapshot %d not retained: %+v", snap2.ID, res1)
	}

	if err := tbl.DropRef(ctx, "audit"); err != nil {
		t.Fatal(err)
	}
	res2, err := tbl.ExpireSnapshots(ctx, ExpireOptions{MinSnapshotsToKeep: 1})
	if err != nil {
		t.Fatalf("expire 2: %v", err)
	}
	if !contains(res2.RemovedFilePaths, "B") {
		t.Fatalf("B should be garbage after dropping its branch: %v", res2.RemovedFilePaths)
	}
	if contains(res2.RemovedFilePaths, "A") || contains(res2.RemovedFilePaths, "C") {
		t.Fatalf("active files were removed: %v", res2.RemovedFilePaths)
	}
	if !contains(res2.RemovedManifestPaths, manifestB) {
		t.Fatalf("B manifest %q should be removed: %v", manifestB, res2.RemovedManifestPaths)
	}
	if contains(res2.RemovedManifestPaths, manifestA) {
		t.Fatalf("shared A manifest %q was removed", manifestA)
	}
	md := tbl.Metadata()
	for _, id := range []int64{snap1.ID, snap4.ID} {
		if _, ok := md.SnapshotByID(id); !ok {
			t.Fatalf("snapshot %d should be retained", id)
		}
	}
	if _, ok := md.SnapshotByID(snap2.ID); ok {
		t.Fatalf("snapshot %d should be expired", snap2.ID)
	}
	if _, ok := md.Refs["pin-a"]; !ok {
		t.Fatal("tag pin-a should remain")
	}
}

func TestNonOverlappingEqualityRowDeltaMerges(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	cat, tbl := testCatalog(t, schema, nil)
	store := NewMemoryFileStore()
	store.Put("base", []Record{{1: int64(1)}})
	if err := tbl.Append(ctx, DataFile{
		Path: "base", RecordCount: 1,
		LowerBounds: map[FieldID]any{1: int64(1)},
		UpperBounds: map[FieldID]any{1: int64(1)},
	}); err != nil {
		t.Fatal(err)
	}
	a, _ := cat.LoadTable(ctx, "t")
	b, _ := cat.LoadTable(ctx, "t")
	store.Put("key2", []Record{{1: int64(2)}})
	if err := a.Append(ctx, DataFile{
		Path: "key2", RecordCount: 1,
		LowerBounds: map[FieldID]any{1: int64(2)},
		UpperBounds: map[FieldID]any{1: int64(2)},
	}); err != nil {
		t.Fatal(err)
	}
	err := b.RowDelta(ctx, RowDeltaOperation{
		EqualityDeleteFiles: []DataFile{NewEqualityDeleteFile(
			"eq1", []FieldID{1}, Record{1: int64(1)})},
	})
	if err != nil {
		t.Fatalf("non-overlapping equality delete should merge: %v", err)
	}
	plan, err := PlanScan(b.Metadata(), ScanOptions{})
	if err != nil {
		t.Fatal(err)
	}
	rows, err := plan.Read(ctx, store)
	if err != nil {
		t.Fatal(err)
	}
	if len(rows) != 1 || rows[0][1] != int64(2) {
		t.Fatalf("rows = %v, want key2 only", rows)
	}
}

func TestRewriteConflictsWithConcurrentDeleteOnRemovedFile(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	cat, tbl := testCatalog(t, schema, nil)
	if err := tbl.Append(ctx, DataFile{
		Path: "victim", RecordCount: 1,
		LowerBounds: map[FieldID]any{1: int64(1)},
		UpperBounds: map[FieldID]any{1: int64(1)},
	}); err != nil {
		t.Fatal(err)
	}
	a, _ := cat.LoadTable(ctx, "t")
	b, _ := cat.LoadTable(ctx, "t")
	if err := a.RowDelta(ctx, RowDeltaOperation{
		EqualityDeleteFiles: []DataFile{NewEqualityDeleteFile(
			"eq1", []FieldID{1}, Record{1: int64(1)})},
	}); err != nil {
		t.Fatal(err)
	}
	err := b.RewriteFiles(ctx, RewriteOperation{RemoveDataFilePaths: []string{"victim"}})
	if !errors.Is(err, ErrValidationConflict) {
		t.Fatalf("rewrite error = %v, want ErrValidationConflict", err)
	}
}

func TestSnapshotChainIsImmutableAndMonotonic(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	_, tbl := testCatalog(t, schema, nil)
	if err := tbl.Append(ctx, DataFile{Path: "A", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	snap1, _ := tbl.CurrentSnapshot()
	snap1Copy := snap1.Clone()
	if err := tbl.Append(ctx, DataFile{Path: "B", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	snap2, _ := tbl.CurrentSnapshot()
	md := tbl.Metadata()
	snap1After, _ := md.SnapshotByID(snap1.ID)
	if !reflect.DeepEqual(snap1Copy.ManifestList, snap1After.ManifestList) {
		t.Fatal("historical snapshot manifests were mutated by a later commit")
	}
	if snap2.ParentID != snap1.ID {
		t.Fatalf("snapshot parent = %d, want %d", snap2.ParentID, snap1.ID)
	}
	if snap2.SequenceNumber <= snap1.SequenceNumber {
		t.Fatalf("sequence did not increase: %d -> %d", snap1.SequenceNumber, snap2.SequenceNumber)
	}
}

func TestTimeBasedExpireRetainsMinimumHead(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	_, tbl := testCatalog(t, schema, nil)
	t0 := time.Date(2024, 1, 1, 0, 0, 0, 0, time.UTC)
	for i, path := range []string{"A", "B", "C", "D"} {
		err := tbl.Commit(ctx, CommitRequest{
			Now:    t0.Add(time.Duration(i) * time.Hour),
			Append: &AppendOperation{DataFiles: []DataFile{{Path: path, RecordCount: 1}}},
		})
		if err != nil {
			t.Fatal(err)
		}
	}
	head, _ := tbl.CurrentSnapshot()
	res, err := tbl.ExpireSnapshots(ctx, ExpireOptions{
		MaxAge:             time.Hour,
		MinSnapshotsToKeep: 1,
		Now:                t0.Add(4 * time.Hour),
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(res.ExpiredSnapshotIDs) != 3 {
		t.Fatalf("expired %v, want three old snapshots", res.ExpiredSnapshotIDs)
	}
	md := tbl.Metadata()
	if len(md.Snapshots) != 1 || md.Snapshots[0].ID != head.ID {
		t.Fatalf("retained snapshots = %+v, want only head %d", md.Snapshots, head.ID)
	}
}

func TestMetadataJSONRoundTrip(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{
		{ID: 1, Name: "ts", Type: TimestampType()},
		{ID: 2, Name: "v", Type: StringType()},
	}}
	spec := PartitionSpec{Fields: []PartitionField{{
		SourceID: 1, FieldID: 1000, Name: "ts_day", Transform: Day(),
	}}}
	_, tbl := testCatalog(t, schema, &spec)
	rowTS := ts(2024, 1, 1, 12, 0)
	part, _ := spec.Partition(schema, Record{1: rowTS})
	if err := tbl.Append(ctx, DataFile{
		Path: "d1", Partition: part, RecordCount: 1,
		LowerBounds: map[FieldID]any{1: rowTS},
		UpperBounds: map[FieldID]any{1: rowTS},
	}); err != nil {
		t.Fatal(err)
	}
	md := tbl.Metadata()
	data, err := MarshalMetadata(md)
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	out, err := UnmarshalMetadata(data)
	if err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if out.LastSequenceNumber != md.LastSequenceNumber {
		t.Fatalf("sequence = %d, want %d", out.LastSequenceNumber, md.LastSequenceNumber)
	}
	plan, err := PlanScan(out, ScanOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if len(plan.Tasks) != 1 || plan.Tasks[0].DataFile.Path != "d1" {
		t.Fatalf("round-tripped plan = %+v", plan.Tasks)
	}
}

func TestBranchCommitIsIsolatedAndScannable(t *testing.T) {
	ctx := context.Background()
	schema := Schema{Fields: []Field{{ID: 1, Name: "id", Type: LongType()}}}
	_, tbl := testCatalog(t, schema, nil)
	if err := tbl.Append(ctx, DataFile{Path: "main-A", RecordCount: 1}); err != nil {
		t.Fatal(err)
	}
	snap1, _ := tbl.CurrentSnapshot()
	if err := tbl.CreateBranch(ctx, "dev", snap1.ID); err != nil {
		t.Fatal(err)
	}
	if err := tbl.AppendTo(ctx, "dev", DataFile{Path: "dev-B", RecordCount: 1}); err != nil {
		t.Fatalf("branch append: %v", err)
	}
	mainPlan, err := PlanScan(tbl.Metadata(), ScanOptions{})
	if err != nil {
		t.Fatal(err)
	}
	if len(mainPlan.Tasks) != 1 || mainPlan.Tasks[0].DataFile.Path != "main-A" {
		t.Fatalf("main branch leaked dev data: %+v", mainPlan.Tasks)
	}
	devPlan, err := PlanScan(tbl.Metadata(), ScanOptions{Branch: "dev"})
	if err != nil {
		t.Fatal(err)
	}
	if len(devPlan.Tasks) != 2 {
		t.Fatalf("dev branch tasks = %d, want 2", len(devPlan.Tasks))
	}
	devSnap, _ := tbl.Metadata().Refs["dev"]
	if devSnap.SnapshotID == snap1.ID {
		t.Fatal("branch head did not advance")
	}
}

func contains(values []string, want string) bool {
	for _, v := range values {
		if v == want {
			return true
		}
	}
	return false
}

func containsInt64(values []int64, want int64) bool {
	for _, v := range values {
		if v == want {
			return true
		}
	}
	return false
}
