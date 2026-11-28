package iceberg

import "fmt"

type rebaseChanges struct {
	baseData       map[fileKey]DataFile
	baseDeletes    map[fileKey]DataFile
	currentData    map[fileKey]DataFile
	currentDeletes map[fileKey]DataFile
	addedData      []DataFile
	addedDeletes   []DataFile
	removedData    []DataFile
	removedDeletes []DataFile
}

func validateRebase(base, current Metadata, op tableOperation, opts commitOptions) error {
	baseHead, err := branchHead(&base, opts.Branch)
	if err != nil {
		return conflict(op.operationName(), fmt.Sprintf("base branch %q is missing", opts.Branch))
	}
	currentHead, err := branchHead(&current, opts.Branch)
	if err != nil {
		return conflict(op.operationName(), fmt.Sprintf("concurrent commit dropped branch %q", opts.Branch))
	}
	if baseHead == currentHead {
		return nil
	}
	baseData, baseDeletes, err := liveFileMap(&base, baseHead)
	if err != nil {
		return conflict(op.operationName(), err.Error())
	}
	currentData, currentDeletes, err := liveFileMap(&current, currentHead)
	if err != nil {
		return conflict(op.operationName(), err.Error())
	}
	ch := diffFileMaps(baseData, baseDeletes, currentData, currentDeletes)

	switch o := op.(type) {
	case *AppendOperation:
		// Appends are commutative: new data files are always later than
		// concurrent deletes, and they do not invalidate concurrent writes.
		return nil
	case *RowDeltaOperation:
		return validateRowDeltaRebase(&current, ch, o)
	case *OverwriteOperation:
		return validateOverwriteRebase(&current, ch, o, opts)
	case *RewriteOperation:
		return validateRewriteRebase(&current, ch, o, opts)
	default:
		return conflict(op.operationName(), "unsupported operation")
	}
}

func liveFileMap(md *Metadata, snapshotID int64) (map[fileKey]DataFile, map[fileKey]DataFile, error) {
	data := map[fileKey]DataFile{}
	deletes := map[fileKey]DataFile{}
	if snapshotID == 0 {
		return data, deletes, nil
	}
	snapshot, ok := md.SnapshotByID(snapshotID)
	if !ok {
		return nil, nil, fmt.Errorf("%w: %d", ErrNoSuchSnapshot, snapshotID)
	}
	for _, f := range snapshot.ManifestList.Manifests {
		for _, file := range f.LiveFiles() {
			if file.IsData() {
				data[keyOf(file)] = file
			} else {
				deletes[keyOf(file)] = file
			}
		}
	}
	return data, deletes, nil
}

func diffFileMaps(baseData, baseDeletes, currentData, currentDeletes map[fileKey]DataFile) rebaseChanges {
	out := rebaseChanges{
		baseData:       baseData,
		baseDeletes:    baseDeletes,
		currentData:    currentData,
		currentDeletes: currentDeletes,
	}
	for k, f := range currentData {
		if _, ok := baseData[k]; !ok {
			out.addedData = append(out.addedData, f)
		}
	}
	for k, f := range baseData {
		if _, ok := currentData[k]; !ok {
			out.removedData = append(out.removedData, f)
		}
	}
	for k, f := range currentDeletes {
		if _, ok := baseDeletes[k]; !ok {
			out.addedDeletes = append(out.addedDeletes, f)
		}
	}
	for k, f := range baseDeletes {
		if _, ok := currentDeletes[k]; !ok {
			out.removedDeletes = append(out.removedDeletes, f)
		}
	}
	return out
}

func validateRowDeltaRebase(md *Metadata, ch rebaseChanges, op *RowDeltaOperation) error {
	// Equality deletes are the dangerous case. They are committed after the
	// concurrent data and would see it as "older" unless we reject the
	// rebase. Bounds / explicit equality values decide whether the
	// concurrent file can actually contain a matching row.
	for _, del := range op.EqualityDeleteFiles {
		del = effectiveNewFile(md, del)
		for _, data := range ch.addedData {
			if equalityDeleteMayMatchData(md, del, data) {
				return conflict("row-delta",
					fmt.Sprintf("concurrent data file %q may match equality delete %q",
						data.Path, del.Path))
			}
		}
	}
	// Position deletes name their target files. A target removed by a
	// concurrent rewrite/overwrite cannot be safely deleted later.
	for _, del := range op.PositionDeleteFiles {
		for _, target := range positionDeleteTargets(del) {
			key := fileKey{Content: ContentData, Path: target}
			if _, wasLive := ch.baseData[key]; !wasLive {
				if _, appeared := ch.currentData[key]; appeared {
					return conflict("row-delta",
						fmt.Sprintf("position delete target %q appeared concurrently", target))
				}
				continue
			}
			if _, stillLive := ch.currentData[key]; !stillLive {
				return conflict("row-delta",
					fmt.Sprintf("position delete target %q was concurrently removed", target))
			}
		}
	}
	return nil
}

func validateOverwriteRebase(md *Metadata, ch rebaseChanges, op *OverwriteOperation, opts commitOptions) error {
	if err := validateExplicitRemovals(ch, op.DeleteDataFilePaths, ch.baseData, ch.currentData, "overwrite"); err != nil {
		return err
	}
	if err := validateExplicitRemovals(ch, op.DeleteDeleteFilePaths, ch.baseDeletes, ch.currentDeletes, "overwrite"); err != nil {
		return err
	}
	if op.Filter == nil {
		return nil
	}
	for _, data := range ch.addedData {
		if fileMayMatchExpr(md, data, op.Filter) {
			return conflict("overwrite",
				fmt.Sprintf("concurrent data file %q may fall inside the overwrite filter", data.Path))
		}
	}
	for _, del := range ch.addedDeletes {
		// Snapshot isolation can tolerate a concurrent delete in the
		// overwrite region (the row was already deleted). Serializable
		// isolation must account for both sides of the conflict interval.
		if opts.Isolation == Serializable && fileMayMatchExpr(md, del, op.Filter) {
			return conflict("overwrite",
				fmt.Sprintf("concurrent delete file %q may fall inside the overwrite filter", del.Path))
		}
	}
	return nil
}

func validateRewriteRebase(md *Metadata, ch rebaseChanges, op *RewriteOperation, opts commitOptions) error {
	if err := validateExplicitRemovals(ch, op.RemoveDataFilePaths, ch.baseData, ch.currentData, "rewrite-files"); err != nil {
		return err
	}
	if err := validateExplicitRemovals(ch, op.RemoveDeleteFilePaths, ch.baseDeletes, ch.currentDeletes, "rewrite-files"); err != nil {
		return err
	}
	removed := map[fileKey]bool{}
	for _, p := range op.RemoveDataFilePaths {
		removed[fileKey{Content: ContentData, Path: p}] = true
	}
	for _, del := range ch.addedDeletes {
		for k := range removed {
			data, ok := ch.baseData[k]
			if !ok {
				continue
			}
			if deleteMayApplyToData(md, del, data) {
				return conflict("rewrite-files",
					fmt.Sprintf("concurrent delete file %q applies to rewritten data file %q",
						del.Path, data.Path))
			}
		}
	}
	return nil
}

func validateExplicitRemovals(ch rebaseChanges, paths []string, base, current map[fileKey]DataFile, opName string) error {
	for _, p := range paths {
		var key fileKey
		baseFound := false
		for k := range base {
			if k.Path == p {
				key, baseFound = k, true
				break
			}
		}
		currentFound := false
		if baseFound {
			_, currentFound = current[key]
		} else {
			for k := range current {
				if k.Path == p {
					key, currentFound = k, true
					break
				}
			}
		}
		if baseFound && !currentFound {
			return conflict(opName, fmt.Sprintf("file %q was concurrently removed", p))
		}
		if !baseFound && currentFound {
			return conflict(opName, fmt.Sprintf("file %q appeared concurrently", p))
		}
	}
	return nil
}

func effectiveNewFile(md *Metadata, f DataFile) DataFile {
	out := f.Clone()
	if out.SchemaID == 0 {
		out.SchemaID = md.SchemaID
	}
	if out.SpecID == 0 && md.DefaultSpecID != 0 {
		if len(out.Partition) == 0 || !partitionKeysMatchSpec(md, 0, out.Partition) {
			out.SpecID = md.DefaultSpecID
		}
	}
	return out
}

func positionDeleteTargets(f DataFile) []string {
	if len(f.ReferencedDataFiles) > 0 {
		return f.ReferencedDataFiles
	}
	if len(f.DeletePositions) > 0 {
		out := make([]string, 0, len(f.DeletePositions))
		for p := range f.DeletePositions {
			out = append(out, p)
		}
		return out
	}
	return nil
}

func deleteMayApplyToData(md *Metadata, del, data DataFile) bool {
	if !deletePartitionApplies(md, del, data) {
		return false
	}
	if del.IsPosition() {
		targets := positionDeleteTargets(del)
		if len(targets) == 0 {
			return true
		}
		for _, p := range targets {
			if p == data.Path {
				return data.SequenceNumber <= del.SequenceNumber
			}
		}
		return false
	}
	if del.IsEquality() {
		if data.SequenceNumber >= del.SequenceNumber {
			return false
		}
		return equalityDeleteMayMatchData(md, del, data)
	}
	return false
}

func deletePartitionApplies(md *Metadata, del, data DataFile) bool {
	spec, ok := md.SpecByID(del.SpecID)
	if !ok {
		return false
	}
	if spec.IsUnpartitioned() || len(del.Partition) == 0 {
		return true
	}
	if del.SpecID != data.SpecID {
		return false
	}
	eq, err := PartitionsEqual(spec, del.Partition, data.Partition)
	return err == nil && eq
}

func equalityDeleteMayMatchData(md *Metadata, del, data DataFile) bool {
	if !del.IsEquality() {
		return false
	}
	if !deletePartitionApplies(md, del, data) {
		return false
	}
	dataSchema, ok := md.SchemaByID(data.SchemaID)
	if !ok {
		if s, err := md.CurrentSchema(); err == nil {
			dataSchema = s
		}
	}
	if len(del.EqualityValues) > 0 {
		for _, row := range del.EqualityValues {
			if equalityRowMayMatchBounds(dataSchema, del.EqualityFieldIDs, row, data) {
				return true
			}
		}
		return false
	}
	// Without explicit equality values, use delete-file bounds as a
	// conservative range. Missing bounds mean "might match".
	for _, id := range del.EqualityFieldIDs {
		dl, okLo := del.LowerBounds[id]
		du, okHi := del.UpperBounds[id]
		fl, okFl := data.LowerBounds[id]
		fu, okFu := data.UpperBounds[id]
		if !okLo || !okHi || !okFl || !okFu {
			continue
		}
		field, ok := dataSchema.Field(id)
		if !ok {
			return false
		}
		c1, err1 := CompareValues(field.Type, du, fl)
		c2, err2 := CompareValues(field.Type, dl, fu)
		if err1 == nil && err2 == nil && (c1 < 0 || c2 > 0) {
			return false
		}
	}
	return true
}

func equalityRowMayMatchBounds(schema Schema, ids []FieldID, row Record, data DataFile) bool {
	for _, id := range ids {
		v := row[id]
		lo, okLo := data.LowerBounds[id]
		hi, okHi := data.UpperBounds[id]
		if !okLo || !okHi {
			continue
		}
		field, ok := schema.Field(id)
		if !ok {
			return false
		}
		if v == nil {
			if n, ok := data.NullCounts[id]; ok && n == 0 {
				return false
			}
			continue
		}
		c1, err1 := CompareValues(field.Type, v, lo)
		c2, err2 := CompareValues(field.Type, v, hi)
		if err1 == nil && err2 == nil && (c1 < 0 || c2 > 0) {
			return false
		}
	}
	return true
}

// fileMayMatchExpr is a conservative file-level pruning check used both by
// scans and overwrite conflict detection.
func fileMayMatchExpr(md *Metadata, f DataFile, expr Expr) bool {
	if expr == nil {
		return true
	}
	schema, ok := md.SchemaByID(f.SchemaID)
	if !ok {
		if cur, err := md.CurrentSchema(); err == nil {
			schema = cur
		} else {
			return true
		}
	}
	if spec, ok := md.SpecByID(f.SpecID); ok && len(spec.Fields) > 0 {
		if !MayMatchPartition(schema, spec, f.Partition, expr) {
			return false
		}
	}
	// Intersect the filter with file-level value bounds. A missing bound is
	// unknown, and unknown never prunes.
	ids := make(map[FieldID]bool)
	for id := range f.LowerBounds {
		ids[id] = true
	}
	for id := range f.UpperBounds {
		ids[id] = true
	}
	for id := range ids {
		lo, okLo := f.LowerBounds[id]
		hi, okHi := f.UpperBounds[id]
		field, ok := schema.Field(id)
		if !ok || !okLo || !okHi {
			continue
		}
		containsNull := true
		if n, ok := f.NullCounts[id]; ok {
			containsNull = n > 0
		}
		if !MayMatchRange(field.Type, expr, id, lo, hi, containsNull) {
			return false
		}
	}
	return true
}
