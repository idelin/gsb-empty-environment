package isis

import (
	"errors"
	"fmt"
	"sort"
	"sync"
)

var (
	// ErrLevelMismatch indicates an LSP was offered to the wrong level.
	ErrLevelMismatch = errors.New("isis: LSP level mismatch")
	// ErrStaleLSP indicates an older sequence number than the stored LSP.
	ErrStaleLSP = errors.New("isis: stale LSP sequence number")
	// ErrSequenceConflict indicates equal sequence numbers with different
	// contents.  A synchronizer resolves this with a PSNP request or by
	// regenerating a locally originated PDU.
	ErrSequenceConflict = errors.New("isis: equal sequence number with different LSP contents")
)

// LSDB is one independent IS-IS level database.  It is safe for concurrent use.
type LSDB struct {
	mu      sync.RWMutex
	level   Level
	entries map[LSPID]LSP
}

// NewLSDB creates an empty database for level.
func NewLSDB(level Level) *LSDB {
	return &LSDB{
		level:   level,
		entries: make(map[LSPID]LSP),
	}
}

// Level returns the database's routing level.
func (db *LSDB) Level() Level {
	if db == nil {
		return 0
	}
	return db.level
}

// Len returns the number of stored LSPs, including zero-lifetime tombstones.
func (db *LSDB) Len() int {
	if db == nil {
		return 0
	}
	db.mu.RLock()
	defer db.mu.RUnlock()
	return len(db.entries)
}

// Get returns a deep copy of an LSP.
func (db *LSDB) Get(id LSPID) (LSP, bool) {
	if db == nil {
		return LSP{}, false
	}
	db.mu.RLock()
	defer db.mu.RUnlock()
	lsp, ok := db.entries[id]
	if !ok {
		return LSP{}, false
	}
	return lsp.Clone(), true
}

// Entries returns a stable, LSP-ID-sorted snapshot.
func (db *LSDB) Entries() []LSP {
	if db == nil {
		return nil
	}
	db.mu.RLock()
	defer db.mu.RUnlock()
	return sortedLSPs(db.entries)
}

// LSPIDs returns sorted identifiers for all stored LSPs.
func (db *LSDB) LSPIDs() []LSPID {
	if db == nil {
		return nil
	}
	db.mu.RLock()
	defer db.mu.RUnlock()
	ids := make([]LSPID, 0, len(db.entries))
	for id := range db.entries {
		ids = append(ids, id)
	}
	SortLSPIDs(ids)
	return ids
}

// Put installs an LSP subject to IS-IS sequence-number ordering.
//
// A newer sequence number always wins.  Equal sequence numbers are accepted
// only when the content (and therefore checksum) matches; an equal-sequence
// purge is also allowed to replace a live copy.  Older sequence numbers and
// equal-sequence content conflicts are rejected with ErrStaleLSP or
// ErrSequenceConflict so the caller can flood or request the correct PDU.
func (db *LSDB) Put(lsp LSP) (bool, error) {
	if db == nil {
		return false, errors.New("isis: nil LSDB")
	}
	if !db.level.Valid() {
		return false, fmt.Errorf("%w: %d", ErrLevelMismatch, db.level)
	}
	if err := lsp.Validate(); err != nil {
		return false, err
	}

	db.mu.Lock()
	defer db.mu.Unlock()
	current, exists := db.entries[lsp.LSPID]
	if !exists {
		db.entries[lsp.LSPID] = lsp.Clone()
		return true, nil
	}
	if lsp.SeqNum < current.SeqNum {
		return false, fmt.Errorf("%w: have %d, got %d", ErrStaleLSP, current.SeqNum, lsp.SeqNum)
	}
	if lsp.SeqNum == current.SeqNum {
		if lsp.Checksum != current.Checksum {
			return false, fmt.Errorf("%w: %s seq %d", ErrSequenceConflict, lsp.LSPID, lsp.SeqNum)
		}
		switch {
		case lsp.IsPurge() && !current.IsPurge():
			purge := current.Clone()
			purge.RemainingLifetime = 0
			db.entries[lsp.LSPID] = purge
			return true, nil
		case lsp.IsPurge():
			return false, nil
		case lsp.RemainingLifetime < current.RemainingLifetime:
			refreshed := current.Clone()
			refreshed.RemainingLifetime = lsp.RemainingLifetime
			db.entries[lsp.LSPID] = refreshed
			return true, nil
		default:
			return false, nil
		}
	}
	db.entries[lsp.LSPID] = lsp.Clone()
	return true, nil
}

// Upsert is an alias for Put.
func (db *LSDB) Upsert(lsp LSP) (bool, error) {
	return db.Put(lsp)
}

// Delete removes an entry.  It is primarily a test/administration helper;
// protocol purges should be installed as zero-lifetime LSPs.
func (db *LSDB) Delete(id LSPID) bool {
	if db == nil {
		return false
	}
	db.mu.Lock()
	defer db.mu.Unlock()
	if _, ok := db.entries[id]; !ok {
		return false
	}
	delete(db.entries, id)
	return true
}

// Age decrements every remaining lifetime and returns the changed LSPs.
// Entries that reach zero remain as purge tombstones.
func (db *LSDB) Age(seconds uint16) []LSP {
	if db == nil || seconds == 0 {
		return nil
	}
	db.mu.Lock()
	defer db.mu.Unlock()
	changed := make([]LSP, 0)
	for id, lsp := range db.entries {
		if lsp.RemainingLifetime == 0 {
			continue
		}
		if lsp.RemainingLifetime > seconds {
			lsp.RemainingLifetime -= seconds
		} else {
			lsp.RemainingLifetime = 0
		}
		db.entries[id] = lsp
		changed = append(changed, lsp.Clone())
	}
	sort.Slice(changed, func(i, j int) bool {
		return changed[i].LSPID.Compare(changed[j].LSPID) < 0
	})
	return changed
}

// RemoveExpired deletes zero-lifetime tombstones and returns how many were
// removed.
func (db *LSDB) RemoveExpired() int {
	if db == nil {
		return 0
	}
	db.mu.Lock()
	defer db.mu.Unlock()
	removed := 0
	for id, lsp := range db.entries {
		if lsp.IsPurge() {
			delete(db.entries, id)
			removed++
		}
	}
	return removed
}

// DualLSDB groups the independent Level-1 and Level-2 databases.
type DualLSDB struct {
	L1 *LSDB
	L2 *LSDB
}

// NewDualLSDB creates empty L1 and L2 databases.
func NewDualLSDB() *DualLSDB {
	return &DualLSDB{L1: NewLSDB(Level1), L2: NewLSDB(Level2)}
}

// ForLevel returns the database for level.
func (d *DualLSDB) ForLevel(level Level) (*LSDB, error) {
	if d == nil {
		return nil, errors.New("isis: nil dual LSDB")
	}
	switch level {
	case Level1:
		return d.L1, nil
	case Level2:
		return d.L2, nil
	default:
		return nil, fmt.Errorf("%w: %d", ErrLevelMismatch, level)
	}
}

func sortedLSPs(entries map[LSPID]LSP) []LSP {
	out := make([]LSP, 0, len(entries))
	for _, lsp := range entries {
		out = append(out, lsp.Clone())
	}
	sort.Slice(out, func(i, j int) bool {
		return out[i].LSPID.Compare(out[j].LSPID) < 0
	})
	return out
}
