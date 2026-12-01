package partition

import (
	"fmt"
	"sync"
)

// EpochEntry is one monotonic Leader Epoch -> start offset mapping.
type EpochEntry struct {
	Epoch       int32
	StartOffset int64
}

// LeaderEpochCache is a KIP-101 style per-replica leader epoch cache. Epochs
// are strictly increasing and start offsets are non-decreasing.
type LeaderEpochCache struct {
	mu      sync.RWMutex
	entries []EpochEntry
}

// NewLeaderEpochCache creates an empty epoch cache.
func NewLeaderEpochCache() *LeaderEpochCache {
	return &LeaderEpochCache{}
}

// Assign records the boundary for a leader epoch. An existing identical entry
// is idempotent; a conflicting mapping is rejected.
func (c *LeaderEpochCache) Assign(epoch int32, startOffset int64) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	if epoch < 0 {
		return fmt.Errorf("%w: negative epoch %d", ErrBadOffset, epoch)
	}
	if startOffset < 0 {
		return fmt.Errorf("%w: negative epoch start %d", ErrBadOffset, startOffset)
	}

	for _, entry := range c.entries {
		if entry.Epoch == epoch {
			if entry.StartOffset != startOffset {
				return fmt.Errorf("partition: conflicting epoch mapping for %d: %d != %d",
					epoch, entry.StartOffset, startOffset)
			}
			return nil
		}
	}

	if len(c.entries) > 0 {
		last := c.entries[len(c.entries)-1]
		if epoch <= last.Epoch {
			return fmt.Errorf("partition: epoch mappings must be monotonic: %d after %d", epoch, last.Epoch)
		}
		if startOffset < last.StartOffset {
			return fmt.Errorf("partition: epoch start offsets must be monotonic: %d < %d",
				startOffset, last.StartOffset)
		}
	}

	c.entries = append(c.entries, EpochEntry{Epoch: epoch, StartOffset: startOffset})
	return nil
}

// ObserveRecord adds the epoch boundary for the first record of an epoch when
// a replica applies replicated records.
func (c *LeaderEpochCache) ObserveRecord(record Record) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	for _, entry := range c.entries {
		if entry.Epoch == record.Epoch {
			return nil
		}
	}

	if len(c.entries) > 0 {
		last := c.entries[len(c.entries)-1]
		if record.Epoch < last.Epoch {
			// Truncation and reconciliation must remove stale tail mappings
			// before older/branched records are applied. Keep this explicit
			// rather than silently inserting out-of-order history.
			return fmt.Errorf("partition: record epoch %d is older than cached epoch %d",
				record.Epoch, last.Epoch)
		}
		if record.Offset < last.StartOffset {
			return fmt.Errorf("partition: epoch %d record offset %d precedes boundary %d",
				record.Epoch, record.Offset, last.StartOffset)
		}
	}

	c.entries = append(c.entries, EpochEntry{Epoch: record.Epoch, StartOffset: record.Offset})
	return nil
}

// Get returns the mapping for an epoch.
func (c *LeaderEpochCache) Get(epoch int32) (EpochEntry, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	for _, entry := range c.entries {
		if entry.Epoch == epoch {
			return entry, true
		}
	}
	return EpochEntry{}, false
}

// Latest returns the highest epoch mapping.
func (c *LeaderEpochCache) Latest() (EpochEntry, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	if len(c.entries) == 0 {
		return EpochEntry{}, false
	}
	return c.entries[len(c.entries)-1], true
}

// EndOffset returns the exclusive end offset of an epoch. If a later epoch
// boundary exists, that boundary's start offset is the answer; otherwise the
// supplied log end offset is used.
func (c *LeaderEpochCache) EndOffset(epoch int32, logEndOffset int64) int64 {
	c.mu.RLock()
	defer c.mu.RUnlock()

	for index, entry := range c.entries {
		if entry.Epoch != epoch {
			continue
		}
		if index+1 < len(c.entries) {
			return c.entries[index+1].StartOffset
		}
		return logEndOffset
	}
	return logEndOffset
}

// FirstBoundaryAfter returns the start offset of the first cached epoch newer
// than requested. It lets OffsetsForLeaderEpoch resolve a gap when a replica
// missed an entire leader epoch.
func (c *LeaderEpochCache) FirstBoundaryAfter(requestedEpoch int32) (int64, bool) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	for _, entry := range c.entries {
		if entry.Epoch > requestedEpoch {
			return entry.StartOffset, true
		}
	}
	return 0, false
}

// Entries returns a copy of the monotonic mappings.
func (c *LeaderEpochCache) Entries() []EpochEntry {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return append([]EpochEntry(nil), c.entries...)
}

// TruncateStartsAfter removes mappings whose boundary is beyond logEndOffset.
// Boundaries equal to the new LEO are retained because they mark the next
// append position.
func (c *LeaderEpochCache) TruncateStartsAfter(logEndOffset int64) {
	c.mu.Lock()
	defer c.mu.Unlock()

	kept := c.entries[:0]
	for _, entry := range c.entries {
		if entry.StartOffset <= logEndOffset {
			kept = append(kept, entry)
		}
	}
	c.entries = append([]EpochEntry(nil), kept...)
}

// Validate checks strict epoch ordering and non-decreasing start offsets.
func (c *LeaderEpochCache) Validate() error {
	c.mu.RLock()
	defer c.mu.RUnlock()

	for i := 1; i < len(c.entries); i++ {
		previous := c.entries[i-1]
		current := c.entries[i]
		if current.Epoch <= previous.Epoch {
			return fmt.Errorf("partition: epoch order violation at %d", current.Epoch)
		}
		if current.StartOffset < previous.StartOffset {
			return fmt.Errorf("partition: start offset order violation at epoch %d", current.Epoch)
		}
	}
	return nil
}
