package raft

// raftLog stores the suffix of the log that is not covered by a snapshot.
// entries[0] has index snapshot.Index+1.
type raftLog struct {
	snapshot Snapshot
	entries  []Entry
}

func newLog(conf Configuration) raftLog {
	return raftLog{snapshot: Snapshot{Conf: conf.Clone()}}
}

func (l *raftLog) firstIndex() uint64 { return l.snapshot.Index + 1 }

func (l *raftLog) lastIndex() uint64 {
	return l.snapshot.Index + uint64(len(l.entries))
}

func (l *raftLog) lastTerm() uint64 {
	if len(l.entries) == 0 {
		return l.snapshot.Term
	}
	return l.entries[len(l.entries)-1].Term
}

func (l *raftLog) term(index uint64) (uint64, error) {
	if index == 0 {
		return 0, nil
	}
	if index < l.snapshot.Index {
		return 0, ErrCompacted
	}
	if index == l.snapshot.Index {
		return l.snapshot.Term, nil
	}
	if index > l.lastIndex() {
		return 0, ErrUnavailable
	}
	return l.entries[index-l.snapshot.Index-1].Term, nil
}

func (l *raftLog) mustTerm(index uint64) uint64 {
	t, err := l.term(index)
	if err != nil {
		panic(err)
	}
	return t
}

func (l *raftLog) entryAt(index uint64) (Entry, bool) {
	if index <= l.snapshot.Index || index > l.lastIndex() {
		return Entry{}, false
	}
	return l.entries[index-l.snapshot.Index-1], true
}

func (l *raftLog) slice(lo, hi uint64) []Entry {
	if lo < l.firstIndex() {
		lo = l.firstIndex()
	}
	if hi > l.lastIndex()+1 {
		hi = l.lastIndex() + 1
	}
	if lo >= hi {
		return nil
	}
	start := lo - l.snapshot.Index - 1
	end := hi - l.snapshot.Index - 1
	out := make([]Entry, end-start)
	copy(out, l.entries[start:end])
	for i := range out {
		out[i].Data = append([]byte(nil), out[i].Data...)
	}
	return out
}

func (l *raftLog) append(entries ...Entry) {
	for _, e := range entries {
		e.Index = l.lastIndex() + 1
		e.Data = append([]byte(nil), e.Data...)
		l.entries = append(l.entries, e)
	}
}

// truncateFrom removes index and all following entries. It must never be
// called for an index at or below the committed index.
func (l *raftLog) truncateFrom(index uint64) {
	if index > l.lastIndex() {
		return
	}
	if index <= l.snapshot.Index {
		l.entries = nil
		return
	}
	l.entries = l.entries[:index-l.snapshot.Index-1]
}

func (l *raftLog) matchTerm(index, term uint64) bool {
	if index == 0 {
		return term == 0
	}
	if index == l.snapshot.Index {
		return l.snapshot.Term == term
	}
	e, ok := l.entryAt(index)
	return ok && e.Term == term
}

func (l *raftLog) restore(s Snapshot) {
	l.snapshot = s.Clone()
	l.entries = nil
}

func (l *raftLog) compactTo(index uint64, data []byte, conf Configuration) {
	if index <= l.snapshot.Index {
		return
	}
	term := l.mustTerm(index)
	// Keep the suffix strictly after index. The snapshot configuration is the
	// configuration in effect at index, which may differ from the latest
	// (possibly uncommitted) configuration still present in the suffix.
	var suffix []Entry
	if index < l.lastIndex() {
		suffix = make([]Entry, l.lastIndex()-index)
		copy(suffix, l.entries[index-l.snapshot.Index:])
	}
	l.snapshot = Snapshot{
		Index: index,
		Term:  term,
		Conf:  conf.Clone(),
		Data:  append([]byte(nil), data...),
	}
	l.entries = suffix
}

func (l *raftLog) clone() raftLog {
	out := raftLog{snapshot: l.snapshot.Clone()}
	out.entries = make([]Entry, len(l.entries))
	for i, e := range l.entries {
		out.entries[i] = e
		out.entries[i].Data = append([]byte(nil), e.Data...)
	}
	return out
}
