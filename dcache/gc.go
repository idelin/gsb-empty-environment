package dcache

import "fmt"

// evictableLocked reports whether e is eligible for LRU reclamation: it must
// be a live LRU node with no external reference and no cached children. Only
// leaf positive or negative dentries qualify; the root never does. Callers
// hold c.mu.
func (c *Cache) evictableLocked(e *Dentry) bool {
	return e != c.root &&
		!e.dead &&
		e.lruLinked &&
		e.refCount.Load() == 0 &&
		len(e.children) == 0
}

// nextEvictableLocked returns the oldest LRU entry that is currently
// evictable, scanning from the LRU head. Pinned or non-leaf entries are
// skipped (their LRU position is preserved). Callers hold c.mu.
func (c *Cache) nextEvictableLocked() *Dentry {
	for e := c.lruOldest; e != nil; e = e.lruNext {
		if c.evictableLocked(e) {
			return e
		}
	}
	return nil
}

// Evict reclaims up to limit eligible leaf dentries in LRU order. A limit <= 0
// means "evict every currently eligible entry".
//
// When a leaf removal makes its parent childless and the parent has no
// outstanding reference, the parent is cascade-reclaimed in the same sweep,
// and the cascade continues up the tree. Entries with refCount > 0 or with
// children are never evicted. The returned count includes cascade removals.
func (c *Cache) Evict(limit int) int {
	c.mu.Lock()
	defer c.mu.Unlock()

	removed := 0
	for limit <= 0 || removed < limit {
		victim := c.nextEvictableLocked()
		if victim == nil {
			break
		}
		c.detachLocked(victim)
		c.evicted++
		removed++

		// Cascade: the removed leaf's parent may now be an unreferenced,
		// childless leaf itself.
		parent := victim.parent
		for parent != nil && parent != c.root {
			if !c.evictableLocked(parent) {
				break
			}
			c.detachLocked(parent)
			c.evicted++
			removed++
			parent = parent.parent
		}
	}
	return removed
}

// EvictableCount returns the number of entries that are immediately eligible
// for eviction (without performing cascade analysis beyond the current tree).
func (c *Cache) EvictableCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	n := 0
	for e := c.lruOldest; e != nil; e = e.lruNext {
		if c.evictableLocked(e) {
			n++
		}
	}
	return n
}

// SweepExpired removes expired negative dentries from the index. Expired
// entries with outstanding references are detached from the cache (so lookups
// stop observing them) but the objects remain alive until Unref. Returns the
// number of entries detached.
func (c *Cache) SweepExpired() int {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.now()
	var expired []*Dentry
	for _, e := range c.index {
		if e.negativeExpired(now) {
			expired = append(expired, e)
		}
	}
	for _, e := range expired {
		if cur := c.index[indexKey{parent: e.parent, name: e.name}]; cur != e {
			continue
		}
		c.detachLocked(e)
		c.invalidated++
	}
	return len(expired)
}

// collectSubtreeLocked returns d followed by every descendant via child maps.
// Callers hold c.mu.
func collectSubtreeLocked(d *Dentry) []*Dentry {
	out := make([]*Dentry, 0, 16)
	stack := []*Dentry{d}
	for len(stack) > 0 {
		e := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		out = append(out, e)
		for _, ch := range e.children {
			stack = append(stack, ch)
		}
	}
	return out
}

// invalidateSubtreeLocked detaches d and the entire descendant tree from the
// cache. Entries held by external Refs survive as detached dead objects.
// Returns the number of dentries removed. Callers hold c.mu.
func (c *Cache) invalidateSubtreeLocked(d *Dentry) int {
	subtree := collectSubtreeLocked(d)
	for _, e := range subtree {
		c.detachLocked(e)
	}
	c.invalidated += int64(len(subtree))
	return len(subtree)
}

// invalidateDescendantsLocked detaches all descendants of d but keeps d
// itself (used when a positive entry's identity is replaced). Returns the
// number removed. Callers hold c.mu.
func (c *Cache) invalidateDescendantsLocked(d *Dentry) int {
	var descendants []*Dentry
	for _, ch := range d.children {
		descendants = append(descendants, collectSubtreeLocked(ch)...)
	}
	for _, e := range descendants {
		c.detachLocked(e)
	}
	c.invalidated += int64(len(descendants))
	return len(descendants)
}

// InvalidateSubtree recursively invalidates the whole subtree rooted at d.
// This is the lease-revocation hook: when a directory lease is revoked the
// client calls it for the leased directory and every cached descendant is
// dropped so subsequent lookups revalidate against the server. It is
// idempotent for an already-detached handle.
func (c *Cache) InvalidateSubtree(d *Dentry) error {
	if d == nil {
		return ErrEINVAL
	}
	if d.cache != c {
		return fmt.Errorf("%w: dentry belongs to a different Cache", ErrEINVAL)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if d.dead {
		return nil
	}
	c.invalidateSubtreeLocked(d)
	return nil
}

// InvalidatePath resolves path and invalidates its subtree.
func (c *Cache) InvalidatePath(path string) error {
	d, ok := c.LookupPath(path)
	if !ok {
		return ErrENOENT
	}
	return c.InvalidateSubtree(d)
}

// InvalidateChildren recursively invalidates all descendants of d while
// retaining d itself (appropriate when only the directory's contents lease is
// revoked but the directory dentry remains valid).
func (c *Cache) InvalidateChildren(d *Dentry) (int, error) {
	if d == nil {
		return 0, ErrEINVAL
	}
	if d.cache != c {
		return 0, fmt.Errorf("%w: dentry belongs to a different Cache", ErrEINVAL)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if d.dead || d.typ != TypeDir {
		return 0, ErrENOTDIR
	}
	return c.invalidateDescendantsLocked(d), nil
}
