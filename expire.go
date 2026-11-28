package iceberg

import (
	"context"
	"fmt"
	"sort"
	"time"
)

// ExpireOptions controls snapshot retention. The snapshot a branch or tag
// points at is always retained, regardless of age.
type ExpireOptions struct {
	// MaxAge expires snapshots older than this when they are not required by
	// MinSnapshotsToKeep. Zero disables age-based retention.
	MaxAge time.Duration
	// MinSnapshotsToKeep is the minimum contiguous history retained on each
	// branch, including the head.
	MinSnapshotsToKeep int
	// Now is injectable for deterministic tests.
	Now time.Time
}

// ExpireResult describes the metadata changes and the files that became
// unreferenced. It is a garbage-collection plan; callers may delete the
// listed object paths after the metadata commit succeeds.
type ExpireResult struct {
	ExpiredSnapshotIDs       []int64
	RetainedSnapshotIDs      []int64
	RemovedManifestListPaths []string
	RemovedManifestPaths     []string
	RemovedFilePaths         []string
}

// ExpireSnapshots removes old snapshots and returns unreferenced
// manifest-list, manifest, and data/delete file paths. Files referenced by
// *any* retained branch or tag snapshot are never reported for deletion.
func (t *Table) ExpireSnapshots(ctx context.Context, opts ExpireOptions) (ExpireResult, error) {
	var result ExpireResult
	if opts.Now.IsZero() {
		opts.Now = time.Now().UTC()
	}
	if opts.MinSnapshotsToKeep < 0 {
		opts.MinSnapshotsToKeep = 0
	}
	err := t.update(ctx, func(md *Metadata) error {
		r, err := expireSnapshotsInPlace(md, opts)
		if err != nil {
			return err
		}
		result = r
		return nil
	})
	return result, err
}

// ExpireSnapshots computes expiry on a metadata copy without a catalog.
func ExpireSnapshots(md Metadata, opts ExpireOptions) (Metadata, ExpireResult, error) {
	if err := md.Validate(); err != nil {
		return Metadata{}, ExpireResult{}, err
	}
	out := md.Clone()
	if opts.Now.IsZero() {
		opts.Now = time.Now().UTC()
	}
	result, err := expireSnapshotsInPlace(&out, opts)
	if err != nil {
		return Metadata{}, ExpireResult{}, err
	}
	if err := out.Validate(); err != nil {
		return Metadata{}, ExpireResult{}, err
	}
	return out, result, nil
}

func expireSnapshotsInPlace(md *Metadata, opts ExpireOptions) (ExpireResult, error) {
	oldSnapshots := md.Snapshots
	allManifestLists, allManifests, allFiles := collectKnownPaths(oldSnapshots)
	retained := retainedSnapshotSet(md, opts)

	result := ExpireResult{}
	for _, s := range oldSnapshots {
		if retained[s.ID] {
			result.RetainedSnapshotIDs = append(result.RetainedSnapshotIDs, s.ID)
		} else {
			result.ExpiredSnapshotIDs = append(result.ExpiredSnapshotIDs, s.ID)
		}
	}
	sort.Slice(result.ExpiredSnapshotIDs, func(i, j int) bool {
		return result.ExpiredSnapshotIDs[i] < result.ExpiredSnapshotIDs[j]
	})
	sort.Slice(result.RetainedSnapshotIDs, func(i, j int) bool {
		return result.RetainedSnapshotIDs[i] < result.RetainedSnapshotIDs[j]
	})

	// Rebuild snapshots in original order.
	kept := make([]Snapshot, 0, len(oldSnapshots))
	for _, s := range oldSnapshots {
		if retained[s.ID] {
			kept = append(kept, s)
		}
	}
	activeLists, activeManifests, activeFiles := collectKnownPaths(kept)
	result.RemovedManifestListPaths = pathSetDifference(allManifestLists, activeLists)
	result.RemovedManifestPaths = pathSetDifference(allManifests, activeManifests)
	result.RemovedFilePaths = pathSetDifference(allFiles, activeFiles)

	md.Snapshots = kept
	md.SnapshotLog = filterSnapshotLog(md.SnapshotLog, retained)
	// Refs are all retained by construction. Repair main if necessary.
	if md.CurrentSnapshotID != 0 && !retained[md.CurrentSnapshotID] {
		return ExpireResult{}, fmt.Errorf("%w: refusing to expire the current snapshot %d",
			ErrInvalidMetadata, md.CurrentSnapshotID)
	}
	if main, ok := md.Refs["main"]; ok {
		if !retained[main.SnapshotID] {
			return ExpireResult{}, fmt.Errorf("%w: refusing to expire the main ref target %d",
				ErrInvalidMetadata, main.SnapshotID)
		}
	}
	for name, ref := range md.Refs {
		if !retained[ref.SnapshotID] {
			return ExpireResult{}, fmt.Errorf("%w: refusing to expire snapshot %d referenced by %q",
				ErrInvalidMetadata, ref.SnapshotID, name)
		}
	}
	if md.CurrentSnapshotID != 0 {
		if _, ok := md.SnapshotByID(md.CurrentSnapshotID); !ok {
			return ExpireResult{}, fmt.Errorf("%w: current snapshot %d disappeared", ErrInvalidMetadata, md.CurrentSnapshotID)
		}
	}
	md.LastUpdatedMS = opts.Now.UnixMilli()
	return result, nil
}

func retainedSnapshotSet(md *Metadata, opts ExpireOptions) map[int64]bool {
	kept := map[int64]bool{}
	byID := map[int64]Snapshot{}
	for _, s := range md.Snapshots {
		byID[s.ID] = s
	}
	if md.CurrentSnapshotID != 0 {
		kept[md.CurrentSnapshotID] = true
	}
	// Branches retain a contiguous suffix of their history.
	for _, ref := range md.Refs {
		if ref.Type == TagRef {
			kept[ref.SnapshotID] = true
			continue
		}
		minKeep := opts.MinSnapshotsToKeep
		if ref.MinSnapshotsToKeep > minKeep {
			minKeep = ref.MinSnapshotsToKeep
		}
		if minKeep < 1 {
			minKeep = 1
		}
		maxAge := opts.MaxAge
		if ref.MaxSnapshotAgeMS > 0 {
			maxAge = time.Duration(ref.MaxSnapshotAgeMS) * time.Millisecond
		}
		id := ref.SnapshotID
		index := 0
		for id != 0 {
			s, ok := byID[id]
			if !ok {
				break
			}
			young := maxAge > 0 && opts.Now.Sub(time.UnixMilli(s.TimestampMS)) <= maxAge
			if index < minKeep || young {
				kept[id] = true
				id = s.ParentID
				index++
				continue
			}
			break
		}
	}
	return kept
}

func collectKnownPaths(snapshots []Snapshot) (lists, manifests, files map[string]bool) {
	lists = map[string]bool{}
	manifests = map[string]bool{}
	files = map[string]bool{}
	for _, s := range snapshots {
		if s.ManifestList.Path != "" {
			lists[s.ManifestList.Path] = true
		}
		for _, mf := range s.ManifestList.Manifests {
			if mf.Path != "" {
				manifests[mf.Path] = true
			}
			for _, e := range mf.Entries {
				if e.DataFile.Path != "" {
					files[e.DataFile.Path] = true
				}
			}
		}
	}
	return lists, manifests, files
}

func pathSetDifference(all, active map[string]bool) []string {
	out := make([]string, 0)
	for p := range all {
		if !active[p] {
			out = append(out, p)
		}
	}
	sort.Strings(out)
	return out
}

func filterSnapshotLog(log []SnapshotLogEntry, retained map[int64]bool) []SnapshotLogEntry {
	out := make([]SnapshotLogEntry, 0, len(log))
	for _, e := range log {
		if retained[e.SnapshotID] {
			out = append(out, e)
		}
	}
	return out
}
