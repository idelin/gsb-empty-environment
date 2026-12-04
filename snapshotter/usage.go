package snapshotter

import (
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
)

// LayerUsage classifies the on-disk bytes owned by one snapshot layer.
// Exclusive is non-zero when exactly one live root filesystem reaches the
// layer; Shared is non-zero when two or more roots reach it.
type LayerUsage struct {
	ID        string `json:"id"`
	Key       string `json:"key,omitempty"`
	Name      string `json:"name,omitempty"`
	State     State  `json:"state"`
	Size      int64  `json:"size"`
	RefCount  int    `json:"refCount"`
	Exclusive int64  `json:"exclusive"`
	Shared    int64  `json:"shared"`
}

// RootUsage summarizes the layers reachable from one leaf root filesystem.
// Shared counts full layer sizes shared with another live root; callers that
// need apportioned accounting should use the per-layer report.
type RootUsage struct {
	Snapshot  string `json:"snapshot"`
	State     State  `json:"state"`
	Size      int64  `json:"size"`
	Exclusive int64  `json:"exclusive"`
	Shared    int64  `json:"shared"`
}

// UsageReport is a snapshot of layer accounting after GC or at an arbitrary
// point in time.
type UsageReport struct {
	Layers         map[string]LayerUsage `json:"layers"`
	Roots          map[string]RootUsage  `json:"roots"`
	TotalSize      int64                 `json:"totalSize"`
	TotalExclusive int64                 `json:"totalExclusive"`
	TotalShared    int64                 `json:"totalShared"`
	SharedLayers   int                   `json:"sharedLayers"`
}

// Usage computes exclusive and shared layer accounting for the current
// snapshot tree.
func (s *Snapshotter) Usage() (UsageReport, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.buildUsageLocked()
}

// UsageStats is an alias for Usage.
func (s *Snapshotter) UsageStats() (UsageReport, error) {
	return s.Usage()
}

// DiskUsage returns the number of bytes stored in the snapshot's own layer.
func (s *Snapshotter) DiskUsage(key string) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return 0, fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	return s.layerSizeLocked(record.ID)
}

func (s *Snapshotter) buildUsageLocked() (UsageReport, error) {
	report := UsageReport{
		Layers: make(map[string]LayerUsage),
		Roots:  make(map[string]RootUsage),
	}
	ids := sortedSnapshotIDs(s.byID)
	if len(ids) == 0 {
		return report, nil
	}

	sizes := make(map[string]int64, len(ids))
	refCounts := make(map[string]int, len(ids))
	children := make(map[string]int, len(ids))
	for _, id := range ids {
		size, err := s.layerSizeLocked(id)
		if err != nil {
			return UsageReport{}, err
		}
		sizes[id] = size
		refCounts[id] = 0
		if parentID := s.byID[id].parentID; parentID != "" {
			children[parentID]++
		}
	}

	leaves := make([]*snapshotRecord, 0, len(ids))
	for _, id := range ids {
		if children[id] == 0 {
			leaves = append(leaves, s.byID[id])
		}
	}

	leafChains := make(map[string][]*snapshotRecord, len(leaves))
	for _, leaf := range leaves {
		chain, err := s.parentChainLocked(leaf, true)
		if err != nil {
			return UsageReport{}, err
		}
		leafChains[leaf.ID] = chain
		for _, record := range chain {
			refCounts[record.ID]++
		}
	}

	for _, id := range ids {
		record := s.byID[id]
		size := sizes[id]
		usage := LayerUsage{
			ID:       record.ID,
			Key:      record.Key,
			Name:     record.Name,
			State:    record.State,
			Size:     size,
			RefCount: refCounts[id],
		}
		if usage.RefCount == 1 {
			usage.Exclusive = size
			report.TotalExclusive += size
		}
		if usage.RefCount > 1 {
			usage.Shared = size
			report.TotalShared += size
			report.SharedLayers++
		}
		report.TotalSize += size
		report.Layers[record.Identifier()] = usage
	}

	for _, leaf := range leaves {
		root := RootUsage{
			Snapshot: leaf.Identifier(),
			State:    leaf.State,
		}
		for _, record := range leafChains[leaf.ID] {
			size := sizes[record.ID]
			root.Size += size
			if refCounts[record.ID] > 1 {
				root.Shared += size
			} else {
				root.Exclusive += size
			}
		}
		report.Roots[leaf.Identifier()] = root
	}

	return report, nil
}

func (s *Snapshotter) layerSizeLocked(id string) (int64, error) {
	if !s.persist {
		return 0, nil
	}
	var total int64
	err := filepath.WalkDir(s.layerPath(id), func(path string, entry fs.DirEntry, walkErr error) error {
		if walkErr != nil {
			if os.IsNotExist(walkErr) {
				return nil
			}
			return walkErr
		}
		if entry.IsDir() {
			return nil
		}
		info, err := entry.Info()
		if err != nil {
			if os.IsNotExist(err) {
				return nil
			}
			return err
		}
		if info.Mode().IsRegular() {
			total += info.Size()
		}
		return nil
	})
	if err != nil && os.IsNotExist(err) {
		return 0, nil
	}
	return total, err
}
