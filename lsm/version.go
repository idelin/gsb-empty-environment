package lsm

import "sort"

// FileMetadata describes a single SSTable within a Version.
//
// Smallest/Largest are the inclusive bounds of the point keys in the file.
// If the file also contains range tombstones, HasRangeTombstones is set and
// TombstoneSmallest/TombstoneLargest hold the inclusive bounds of the
// tombstone key ranges, which may extend beyond the point-key bounds.
type FileMetadata struct {
	Number   uint64
	Size     uint64
	Smallest string
	Largest  string

	HasRangeTombstones bool
	TombstoneSmallest  string
	TombstoneLargest   string
}

// overlapsRange reports whether the file's point-key range intersects the
// inclusive range [lo, hi].
func (f *FileMetadata) overlapsRange(lo, hi string) bool {
	return f.Smallest <= hi && f.Largest >= lo
}

// tombstoneOutOfBounds reports whether the file's range tombstones reach
// beyond its point-key bounds. Such files must not be trivially moved,
// because overlap checks based on point-key bounds alone would miss the
// tombstone coverage in the target level.
func (f *FileMetadata) tombstoneOutOfBounds() bool {
	return f.HasRangeTombstones &&
		(f.TombstoneSmallest < f.Smallest || f.TombstoneLargest > f.Largest)
}

// Version is an immutable snapshot of the file metadata of one LSM
// incarnation. Files[0] (L0) may contain files with overlapping key ranges;
// Files[1..] (L1..Ln) each contain files sorted by key range with strictly
// non-overlapping ranges.
type Version struct {
	NumLevels int
	Files     [][]*FileMetadata
}

// Options tunes the compaction picker.
type Options struct {
	// L0CompactionTrigger is the number of L0 files that scores L0 at 1.0.
	L0CompactionTrigger int
	// L1Capacity is the nominal total byte size of L1.
	L1Capacity uint64
	// LevelMultiplier is the capacity growth factor per level below L1.
	LevelMultiplier float64
	// MaxGrandparentOverlapBytes bounds the total size of grandparent
	// (level+2) files overlapping a compaction before a trivial move is
	// disallowed.
	MaxGrandparentOverlapBytes uint64
}

// Compaction describes a picked compaction.
type Compaction struct {
	Level       int
	TargetLevel int
	// Inputs[0] are the files from Level, Inputs[1] the overlapping files
	// from TargetLevel.
	Inputs [2][]*FileMetadata
	// Score is the compaction score of Level that triggered the pick.
	Score float64
	// TrivialMove is true when the compaction consists of a single input
	// file with no overlap in the target level, acceptable grandparent
	// overlap, and no out-of-bounds range tombstones; the file may be
	// moved to TargetLevel without rewriting its data.
	TrivialMove bool
}

func (o Options) levelCapacity(level int) float64 {
	c := float64(o.L1Capacity)
	for i := 1; i < level; i++ {
		c *= o.LevelMultiplier
	}
	return c
}

// Score returns the compaction score of the given level: L0 is scored by
// file count, L1..Ln by total size relative to their capacity.
func (v *Version) Score(level int, o Options) float64 {
	if level == 0 {
		if o.L0CompactionTrigger <= 0 {
			return 0
		}
		return float64(len(v.Files[0])) / float64(o.L0CompactionTrigger)
	}
	var size uint64
	for _, f := range v.Files[level] {
		size += f.Size
	}
	return float64(size) / o.levelCapacity(level)
}

// keyRange returns the inclusive [lo, hi] bounds spanning all files.
func keyRange(files []*FileMetadata) (lo, hi string) {
	lo, hi = files[0].Smallest, files[0].Largest
	for _, f := range files[1:] {
		if f.Smallest < lo {
			lo = f.Smallest
		}
		if f.Largest > hi {
			hi = f.Largest
		}
	}
	return lo, hi
}

// overlappingFiles returns the files in level whose point-key ranges
// intersect the inclusive range [lo, hi]. For L1..Ln the result is
// computed with a binary search over the sorted, non-overlapping files.
func (v *Version) overlappingFiles(level int, lo, hi string) []*FileMetadata {
	files := v.Files[level]
	if level == 0 {
		var out []*FileMetadata
		for _, f := range files {
			if f.overlapsRange(lo, hi) {
				out = append(out, f)
			}
		}
		return out
	}
	// First file whose Largest >= lo; scan while Smallest <= hi.
	i := sort.Search(len(files), func(i int) bool { return files[i].Largest >= lo })
	var out []*FileMetadata
	for ; i < len(files) && files[i].Smallest <= hi; i++ {
		out = append(out, files[i])
	}
	return out
}

// expandL0Closure returns the transitive overlap closure of the seed file
// within L0: the seed plus every L0 file whose key range overlaps the
// growing range, recursively.
func (v *Version) expandL0Closure(seed *FileMetadata) []*FileMetadata {
	lo, hi := seed.Smallest, seed.Largest
	picked := map[uint64]bool{seed.Number: true}
	for {
		grown := false
		for _, f := range v.Files[0] {
			if picked[f.Number] || !f.overlapsRange(lo, hi) {
				continue
			}
			picked[f.Number] = true
			if f.Smallest < lo {
				lo = f.Smallest
			}
			if f.Largest > hi {
				hi = f.Largest
			}
			grown = true
		}
		if !grown {
			break
		}
	}
	var out []*FileMetadata
	for _, f := range v.Files[0] {
		if picked[f.Number] {
			out = append(out, f)
		}
	}
	return out
}

// HasOverlapBelow reports whether any level deeper than level contains a
// file whose key range overlaps the inclusive range [lo, hi]. It is used to
// decide whether a compaction targeting a given level is bottommost for a
// key range, i.e. whether tombstones may be elided.
func (v *Version) HasOverlapBelow(level int, lo, hi string) bool {
	for l := level + 1; l < v.NumLevels; l++ {
		if len(v.overlappingFiles(l, lo, hi)) > 0 {
			return true
		}
	}
	return false
}

// PickCompaction selects the highest-scored level with score > 1 and plans
// the input files: the seed file (expanded to the transitive overlap
// closure for L0) plus every overlapping file in the next level.
func (v *Version) PickCompaction(o Options) *Compaction {
	bestScore := 1.0
	bestLevel := -1
	for l := 0; l < v.NumLevels-1; l++ {
		s := v.Score(l, o)
		if s > bestScore {
			bestScore = s
			bestLevel = l
		}
	}
	if bestLevel < 0 {
		return nil
	}

	var inputs0 []*FileMetadata
	if bestLevel == 0 {
		inputs0 = v.expandL0Closure(v.Files[0][0])
	} else {
		inputs0 = []*FileMetadata{v.Files[bestLevel][0]}
	}
	lo, hi := keyRange(inputs0)
	inputs1 := v.overlappingFiles(bestLevel+1, lo, hi)

	c := &Compaction{
		Level:       bestLevel,
		TargetLevel: bestLevel + 1,
		Inputs:      [2][]*FileMetadata{inputs0, inputs1},
		Score:       bestScore,
	}

	// Grandparent overlap: bytes in TargetLevel+1 overlapping the combined
	// input range.
	var gpBytes uint64
	if bestLevel+2 < v.NumLevels {
		glo, ghi := lo, hi
		if len(inputs1) > 0 {
			lo1, hi1 := keyRange(inputs1)
			if lo1 < glo {
				glo = lo1
			}
			if hi1 > ghi {
				ghi = hi1
			}
		}
		for _, f := range v.overlappingFiles(bestLevel+2, glo, ghi) {
			gpBytes += f.Size
		}
	}

	c.TrivialMove = len(inputs0) == 1 &&
		len(inputs1) == 0 &&
		gpBytes <= o.MaxGrandparentOverlapBytes &&
		!inputs0[0].tombstoneOutOfBounds()
	return c
}
