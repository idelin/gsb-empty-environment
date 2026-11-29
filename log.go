package kraft

import "sort"

type writeAheadLog struct {
	base    Offset
	entries []LogEntry
}

func newWriteAheadLog(base Offset) writeAheadLog {
	return writeAheadLog{base: base}
}

func (wal *writeAheadLog) end() Offset {
	return wal.base + Offset(len(wal.entries)) - 1
}

func (wal *writeAheadLog) entryAt(offset Offset) (LogEntry, bool) {
	if offset < wal.base || offset > wal.end() {
		return LogEntry{}, false
	}
	return wal.entries[int(offset-wal.base)], true
}

func (wal *writeAheadLog) append(entry LogEntry) {
	wal.entries = append(wal.entries, entry)
}

func (wal *writeAheadLog) truncateFrom(offset Offset) {
	if offset > wal.end() {
		return
	}
	if offset <= wal.base {
		wal.entries = nil
		return
	}
	keep := int(offset - wal.base)
	if keep < 0 {
		keep = 0
	}
	wal.entries = wal.entries[:keep]
}

func (wal *writeAheadLog) suffixFrom(offset Offset) []LogEntry {
	if offset < wal.base {
		return nil
	}
	start := int(offset - wal.base)
	if start >= len(wal.entries) {
		return nil
	}
	entries := make([]LogEntry, 0, len(wal.entries)-start)
	for _, entry := range wal.entries[start:] {
		entries = append(entries, entry.Clone())
	}
	return entries
}

func (wal *writeAheadLog) cloneEntries() []LogEntry {
	return wal.suffixFrom(wal.base)
}

func sortOffsets(offsets []Offset) {
	sort.Slice(offsets, func(left, right int) bool {
		return offsets[left] < offsets[right]
	})
}
