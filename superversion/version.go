package superversion

import (
	"fmt"
	"regexp"
	"sort"
	"sync/atomic"
)

// FileMetadata describes one SST data file referenced by a version.
type FileMetadata struct {
	FileNumber uint64
	Size       int64
}

// SuperVersion is an immutable view over the complete set of SST files
// visible at one point in time. Iterators and checkpoint snapshots acquire a
// reference and must call Unref exactly once when they finish.
type SuperVersion struct {
	sequence int64
	files    []FileMetadata
	index    map[uint64]FileMetadata

	refs     atomic.Int64
	obsolete atomic.Bool
	vs       *VersionSet
}

func newSuperVersion(vs *VersionSet, sequence int64, set map[uint64]FileMetadata) *SuperVersion {
	files := make([]FileMetadata, 0, len(set))
	for _, meta := range set {
		files = append(files, meta)
	}
	sort.Slice(files, func(i, j int) bool { return files[i].FileNumber < files[j].FileNumber })

	index := make(map[uint64]FileMetadata, len(files))
	for _, meta := range files {
		index[meta.FileNumber] = meta
	}

	sv := &SuperVersion{
		sequence: sequence,
		files:    files,
		index:    index,
		vs:       vs,
	}
	sv.refs.Store(1)
	return sv
}

// Sequence returns the monotonically increasing version sequence number.
func (sv *SuperVersion) Sequence() int64 { return sv.sequence }

// Files returns the ordered, immutable file list of this view.
func (sv *SuperVersion) Files() []FileMetadata { return sv.files }

// Lookup reports whether this view references a file number.
func (sv *SuperVersion) Lookup(num uint64) (FileMetadata, bool) {
	meta, ok := sv.index[num]
	return meta, ok
}

// Refs returns the current reference count, primarily for diagnostics.
func (sv *SuperVersion) Refs() int64 { return sv.refs.Load() }

// IsObsolete reports whether a newer SuperVersion has replaced this one. An
// obsolete view remains valid and pins its files until its last reference
// is released.
func (sv *SuperVersion) IsObsolete() bool { return sv.obsolete.Load() }

func (sv *SuperVersion) acquire() *SuperVersion {
	for {
		n := sv.refs.Load()
		if n <= 0 {
			panic("superversion: acquire on a destroyed SuperVersion")
		}
		if sv.refs.CompareAndSwap(n, n+1) {
			return sv
		}
	}
}

// Unref releases one reference. When the final reference is released the
// view is destroyed and any files that are no longer referenced by any live
// version are scheduled for safe reclamation.
func (sv *SuperVersion) Unref() {
	if sv == nil {
		return
	}
	n := sv.refs.Add(-1)
	switch {
	case n < 0:
		panic("superversion: SuperVersion Unref underflow")
	case n == 0:
		sv.vs.destroySuperVersion(sv)
	}
}

var sstNameRE = regexp.MustCompile(`^(\d{12})\.sst$`)

// SSTFileName returns the on-disk SST name allocated to a file number.
func SSTFileName(num uint64) string {
	return fmt.Sprintf("%012d.sst", num)
}

func parseSSTNumber(name string) (uint64, bool) {
	m := sstNameRE.FindStringSubmatch(name)
	if m == nil {
		return 0, false
	}
	var num uint64
	for _, ch := range m[1] {
		num = num*10 + uint64(ch-'0')
	}
	return num, true
}
