package mvcc

import "sort"

// generation is one life cycle of a key: it starts at the put that creates
// the key and ends at the delete that removes it. Only the last revision of
// a generation may be a tombstone, and tomb is set exactly then.
type generation struct {
	ver     int64 // number of puts in this generation
	created Revision
	revs    []Revision
	tomb    bool
}

func (g *generation) isEmpty() bool { return len(g.revs) == 0 }

// keyIndex tracks every revision of one key as a list of generations.
type keyIndex struct {
	key         []byte
	modified    Revision
	generations []generation
}

// put records a write at (main, sub). If the key does not currently exist
// (no generations yet, or the last generation was ended by a tombstone) a
// brand new generation is opened and Version restarts from 1.
func (ki *keyIndex) put(main, sub int64) {
	rev := Revision{Main: main, Sub: sub}
	if len(ki.generations) == 0 || ki.generations[len(ki.generations)-1].tomb {
		ki.generations = append(ki.generations, generation{created: rev})
	}
	g := &ki.generations[len(ki.generations)-1]
	g.ver++
	g.revs = append(g.revs, rev)
	ki.modified = rev
}

// tombstone ends the current generation with a delete marker at (main, sub).
func (ki *keyIndex) tombstone(main, sub int64) error {
	if len(ki.generations) == 0 {
		return ErrRevisionNotFound
	}
	g := &ki.generations[len(ki.generations)-1]
	if g.tomb || g.isEmpty() {
		return ErrRevisionNotFound
	}
	rev := Revision{Main: main, Sub: sub}
	g.revs = append(g.revs, rev)
	g.tomb = true
	ki.modified = rev
	return nil
}

// get returns the modified revision, created revision and version of the key
// as of atRev. The returned modified revision may be a tombstone; callers
// must check the stored entry to tell deletes apart from puts.
func (ki *keyIndex) get(atRev int64) (modified, created Revision, ver int64, err error) {
	g := ki.findGeneration(atRev)
	if g == nil || g.isEmpty() {
		return Revision{}, Revision{}, 0, ErrRevisionNotFound
	}
	// last revision with Main <= atRev
	n := sort.Search(len(g.revs), func(i int) bool { return g.revs[i].Main > atRev }) - 1
	if n < 0 {
		return Revision{}, Revision{}, 0, ErrRevisionNotFound
	}
	putsAfter := len(g.revs) - 1 - n
	if g.tomb && n < len(g.revs)-1 {
		// the trailing tombstone is not a put
		putsAfter--
	}
	return g.revs[n], g.created, g.ver - int64(putsAfter), nil
}

// findGeneration returns the generation that contains atRev, i.e. the last
// generation created at or before atRev.
func (ki *keyIndex) findGeneration(atRev int64) *generation {
	n := sort.Search(len(ki.generations), func(i int) bool {
		return ki.generations[i].created.Main > atRev
	}) - 1
	if n < 0 {
		return nil
	}
	return &ki.generations[n]
}

// compact drops every revision strictly shadowed at atRev: fully covered
// finished generations (including their tombstones) are removed entirely,
// and within the first surviving generation only the newest revision at or
// below atRev is kept as the base. The version alive at atRev is never
// removed. Dropped revisions are recorded in available so the store can
// purge their values.
func (ki *keyIndex) compact(atRev int64, available map[Revision]struct{}) {
	if len(ki.generations) == 0 {
		return
	}
	i := 0
	for ; i < len(ki.generations); i++ {
		g := &ki.generations[i]
		last := g.revs[len(g.revs)-1]
		if last.Main > atRev {
			break
		}
		if i == len(ki.generations)-1 {
			// The newest generation is fully covered: keep its last
			// revision (possibly a tombstone) as the base.
			for _, r := range g.revs[:len(g.revs)-1] {
				available[r] = struct{}{}
			}
			g.revs = []Revision{last}
			ki.generations = ki.generations[i:]
			ki.modified = last
			return
		}
		// A finished generation whose tombstone is covered by atRev is
		// invisible at and after atRev: drop it entirely.
		for _, r := range g.revs {
			available[r] = struct{}{}
		}
	}
	ki.generations = ki.generations[i:]
	g := &ki.generations[0]
	// Keep the newest revision <= atRev as the base, drop everything older.
	n := sort.Search(len(g.revs), func(j int) bool { return g.revs[j].Main > atRev })
	if n > 1 {
		for _, r := range g.revs[:n-1] {
			available[r] = struct{}{}
		}
		kept := make([]Revision, len(g.revs)-(n-1))
		copy(kept, g.revs[n-1:])
		g.revs = kept
	}
	lastGen := ki.generations[len(ki.generations)-1]
	ki.modified = lastGen.revs[len(lastGen.revs)-1]
}

func (ki *keyIndex) isEmpty() bool { return len(ki.generations) == 0 }
