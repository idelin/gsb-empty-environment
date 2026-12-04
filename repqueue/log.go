package repqueue

import "sort"

// Log is the replicated command log. Entries carry globally monotonic
// 1-based LogIndex values that are never reused, even after prefix
// truncation or snapshot compaction. Log is not thread-safe; Kernel
// serializes access.
type Log struct {
	entries []Command
	// next is the index that the next leader-assigned command receives.
	next uint64
}

func newLog() *Log {
	return &Log{next: 1}
}

// Append assigns the next monotonic LogIndex and stores the command.
func (l *Log) Append(command Command) Command {
	command.Index = l.next
	l.next++
	l.entries = append(l.entries, command)
	return command
}

// AppendEntry stores an already-indexed command received from replication or
// loaded from a snapshot tail. It advances the allocator past the entry.
func (l *Log) AppendEntry(command Command) {
	l.entries = append(l.entries, command)
	if command.Index >= l.next {
		l.next = command.Index + 1
	}
}

// Entries returns a copy of all currently retained commands in log order.
func (l *Log) Entries() []Command {
	return append([]Command(nil), l.entries...)
}

// EntriesAfter returns retained commands whose Index is greater than after.
func (l *Log) EntriesAfter(after uint64) []Command {
	var out []Command
	for _, command := range l.entries {
		if command.Index > after {
			out = append(out, command)
		}
	}
	return out
}

// Indices returns the retained LogIndex values in ascending order.
func (l *Log) Indices() []uint64 {
	out := make([]uint64, 0, len(l.entries))
	for _, command := range l.entries {
		out = append(out, command.Index)
	}
	return out
}

// BaseIndex returns the Index of the first retained entry, or 0 when empty.
func (l *Log) BaseIndex() uint64 {
	if len(l.entries) == 0 {
		return 0
	}
	return l.entries[0].Index
}

// LastIndex returns the Index of the last retained entry, or 0 when empty.
func (l *Log) LastIndex() uint64 {
	if len(l.entries) == 0 {
		return 0
	}
	return l.entries[len(l.entries)-1].Index
}

// TruncateBefore removes every entry with Index < before. It returns the
// new base index (the first retained index, or 0 if the log is empty).
//
// The watermark-driven call TruncateBefore(LowestUnackedIndex()) reclaims
// only the fully-settled prefix while preserving the lowest unresolved
// message's occupied offset and every later command.
func (l *Log) TruncateBefore(before uint64) uint64 {
	if before == 0 {
		return l.BaseIndex()
	}
	cut := sort.Search(len(l.entries), func(i int) bool {
		return l.entries[i].Index >= before
	})
	if cut == 0 {
		return l.BaseIndex()
	}
	if cut >= len(l.entries) {
		l.entries = nil
		return 0
	}
	retained := append([]Command(nil), l.entries[cut:]...)
	l.entries = retained
	return l.BaseIndex()
}

// TruncateThrough removes every entry with Index <= through.
func (l *Log) TruncateThrough(through uint64) uint64 {
	return l.TruncateBefore(through + 1)
}
