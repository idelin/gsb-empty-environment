package dcache

import (
	"fmt"
	"sort"
	"sync"
)

// lockOrder returns the distinct directory locks that a rename must acquire,
// sorted by the globally monotonic Dentry.id. Every rename transaction acquires
// its parent locks in this same total order, so two concurrent cross-directory
// renames can never deadlock on the pair of parent locks (classic ordered-lock
// discipline). Cache.mu is always acquired afterwards; no cache critical
// section ever acquires a directory lock, which fixes the lock hierarchy.
func lockOrder(a, b *Dentry) []*sync.Mutex {
	type candidate struct {
		id  uint64
		mu  *sync.Mutex
		ent *Dentry
	}
	cands := make([]candidate, 0, 2)
	seen := make(map[uint64]bool, 2)
	for _, e := range []*Dentry{a, b} {
		if e == nil || seen[e.id] {
			continue
		}
		seen[e.id] = true
		cands = append(cands, candidate{id: e.id, mu: &e.dirMu, ent: e})
	}
	sort.Slice(cands, func(i, j int) bool { return cands[i].id < cands[j].id })
	out := make([]*sync.Mutex, len(cands))
	for i, c := range cands {
		out[i] = c.mu
	}
	return out
}

// isAncestorLocked reports whether maybeAncestor lies on the parent chain of
// d (including d itself). Callers hold c.mu (or otherwise serialize parent
// pointer mutations).
func isAncestorLocked(maybeAncestor, d *Dentry) bool {
	for cur := d; cur != nil; cur = cur.parent {
		if cur == maybeAncestor {
			return true
		}
	}
	return false
}

// hasPositiveChildrenLocked reports whether the directory has at least one
// real (positive, inodeID != 0) cached child. Negative children are cached
// absences and do not count toward ENOTEMPTY. Callers hold c.mu.
func hasPositiveChildrenLocked(d *Dentry) bool {
	for _, ch := range d.children {
		if ch.inodeID != 0 && !ch.dead {
			return true
		}
	}
	return false
}

// Rename performs a strict atomic POSIX rename of (oldParent, oldName) to
// (newParent, newName) inside the cache tree.
//
// Semantics implemented:
//
//   - Renaming a directory onto itself or into any of its own descendant
//     directories is rejected with ErrEINVAL after an explicit parent-chain
//     ancestor walk.
//   - The two parent directory locks are acquired in global Dentry.id order
//     before the global index lock, preventing deadlock under concurrent
//     cross-directory renames; the ancestor and target checks are re-run under
//     the index lock so the cycle guard is linearizable.
//   - A missing source yields ErrENOENT; a non-directory parent yields
//     ErrENOTDIR.
//   - Existing destination handling:
//     same-type files are atomically overwritten; an empty destination
//     directory is atomically replaced by a directory source; a non-empty
//     destination directory yields ErrENOTEMPTY; file-source/dir-dest yields
//     ErrEISDIR; dir-source/file-dest yields ErrENOTDIR.
//   - A negative destination is treated as absent and atomically replaced.
//
// On success the moved dentry is returned. All checks and the commit happen
// in one cache critical section, so concurrent renames are linearizable and
// the tree can never acquire a cycle.
func (c *Cache) Rename(oldParent *Dentry, oldName string, newParent *Dentry, newName string) (*Dentry, error) {
	if oldParent == nil || newParent == nil {
		return nil, fmt.Errorf("%w: nil parent dentry", ErrEINVAL)
	}
	if oldName == "" || newName == "" {
		return nil, fmt.Errorf("%w: empty entry name", ErrEINVAL)
	}
	if oldParent.cache != c || newParent.cache != c {
		return nil, fmt.Errorf("%w: parent dentry belongs to a different Cache", ErrEINVAL)
	}

	// POSIX rename(2) no-op: renaming an entry to its exact current key.
	if oldParent == newParent && oldName == newName {
		if e, ok := c.Lookup(oldParent, oldName); ok {
			return e, nil
		}
		return nil, fmt.Errorf("%w: %q", ErrENOENT, oldName)
	}

	locks := lockOrder(oldParent, newParent)
	for _, mu := range locks {
		mu.Lock()
	}
	defer func() {
		for i := len(locks) - 1; i >= 0; i-- {
			locks[i].Unlock()
		}
	}()

	c.mu.Lock()
	defer c.mu.Unlock()

	if oldParent.dead || newParent.dead {
		return nil, fmt.Errorf("%w: parent handle was invalidated", ErrStale)
	}
	if oldParent.typ != TypeDir || newParent.typ != TypeDir {
		return nil, fmt.Errorf("%w: rename parent is not a directory", ErrENOTDIR)
	}

	src := c.index[indexKey{parent: oldParent, name: oldName}]
	if src == nil {
		return nil, fmt.Errorf("%w: %q in %s", ErrENOENT, oldName, oldParent.PathLocked())
	}
	if src.negativeExpired(c.now()) {
		c.detachLocked(src)
		c.invalidated++
		return nil, fmt.Errorf("%w: source %q is an expired negative entry", ErrENOENT, oldName)
	}
	if src.dead {
		return nil, fmt.Errorf("%w: source %q was invalidated", ErrStale, oldName)
	}

	dst := c.index[indexKey{parent: newParent, name: newName}]
	if dst != nil && dst.negativeExpired(c.now()) {
		c.detachLocked(dst)
		c.invalidated++
		dst = nil
	}
	if dst != nil && dst.dead {
		return nil, fmt.Errorf("%w: destination %q was invalidated", ErrStale, newName)
	}

	// Cycle guard: moving a directory under newParent creates a cycle iff
	// newParent is the source itself or a descendant of the source. Walking
	// newParent's parent chain upward detects exactly that, including chains
	// that cross directories moved by concurrent renames (we hold c.mu).
	if src.typ == TypeDir {
		if dst == src {
			return src, nil
		}
		if isAncestorLocked(src, newParent) {
			return nil, fmt.Errorf("%w: cannot rename directory %q into itself or a descendant",
				ErrEINVAL, src.PathLocked())
		}
	}

	// Existing-target type matrix (POSIX errno mapping).
	if dst != nil {
		switch {
		case dst.inodeID == 0:
			// A fresh negative dentry is a cached ENOENT (absence), so the
			// rename atomically replaces it exactly like an absent target.
		case src.typ == TypeFile && dst.typ == TypeDir:
			return nil, fmt.Errorf("%w: rename file %q onto directory %q", ErrEISDIR,
				src.PathLocked(), dst.PathLocked())
		case src.typ == TypeDir && dst.typ == TypeFile:
			return nil, fmt.Errorf("%w: rename directory %q onto file %q", ErrENOTDIR,
				src.PathLocked(), dst.PathLocked())
		case src.typ == TypeDir && dst.typ == TypeDir:
			if hasPositiveChildrenLocked(dst) {
				return nil, fmt.Errorf("%w: destination directory %q has cached children",
					ErrENOTEMPTY, dst.PathLocked())
			}
			// Empty directory target: atomic replacement proceeds.
		case src.typ == TypeFile && dst.typ == TypeFile:
			// Atomic same-type file overwrite proceeds.
		default:
			return nil, fmt.Errorf("%w: incompatible entry types src=%v dst=%v",
				ErrEINVAL, src.typ, dst.typ)
		}
	}

	// ---- atomic commit (all state mutation under c.mu + parent locks) ----

	// Remove the source from its old key/tree/LRU without marking it dead:
	// the same object is reinserted at the destination key.
	c.unlinkLocked(src)

	if dst != nil {
		// Replace the target. Its object stays alive for any outstanding Ref
		// but is detached from every cache structure and marked dead.
		c.detachLocked(dst)
		c.overwrites++
	}

	src.parent = newParent
	src.name = newName
	src.dead = false
	if newParent.children == nil {
		newParent.children = make(map[string]*Dentry)
	}
	c.index[indexKey{parent: newParent, name: newName}] = src
	newParent.children[newName] = src
	c.lruPushNewestLocked(src)
	c.renames++

	return src, nil
}

// RenamePath resolves slash-separated paths and calls Rename. The resolution is
// advisory; Rename re-validates everything under its locks.
func (c *Cache) RenamePath(oldPath, newPath string) (*Dentry, error) {
	oldParent, oldName, err := c.resolvePath(oldPath)
	if err != nil {
		return nil, err
	}
	newParent, newName, err := c.resolvePath(newPath)
	if err != nil {
		return nil, err
	}
	return c.Rename(oldParent, oldName, newParent, newName)
}

// Unlink removes a regular file dentry. Removing a directory with Unlink is
// rejected with ErrEISDIR; use Rmdir for directories.
func (c *Cache) Unlink(parent *Dentry, name string) error {
	if parent == nil || name == "" {
		return fmt.Errorf("%w: nil parent or empty name", ErrEINVAL)
	}
	if parent.cache != c {
		return fmt.Errorf("%w: parent belongs to a different Cache", ErrEINVAL)
	}
	parent.dirMu.Lock()
	defer parent.dirMu.Unlock()

	c.mu.Lock()
	defer c.mu.Unlock()
	if parent.dead || parent.typ != TypeDir {
		return fmt.Errorf("%w: parent is not a live directory", ErrENOTDIR)
	}
	e := c.index[indexKey{parent: parent, name: name}]
	if e == nil {
		return fmt.Errorf("%w: %q", ErrENOENT, name)
	}
	if e.negativeExpired(c.now()) {
		c.detachLocked(e)
		c.invalidated++
		return fmt.Errorf("%w: %q", ErrENOENT, name)
	}
	if e.typ == TypeDir {
		return fmt.Errorf("%w: unlink on directory %q; use Rmdir", ErrEISDIR, e.PathLocked())
	}
	c.detachLocked(e)
	return nil
}

// UnlinkPath is the path-based convenience wrapper around Unlink.
func (c *Cache) UnlinkPath(path string) error {
	parent, name, err := c.resolvePath(path)
	if err != nil {
		return err
	}
	return c.Unlink(parent, name)
}

// Rmdir removes a directory dentry. It rejects non-directories with
// ErrENOTDIR and directories that still contain positive cached entries with
// ErrENOTEMPTY. Any cached negative children are dropped together with the
// directory subtree.
func (c *Cache) Rmdir(parent *Dentry, name string) error {
	if parent == nil || name == "" {
		return fmt.Errorf("%w: nil parent or empty name", ErrEINVAL)
	}
	if parent.cache != c {
		return fmt.Errorf("%w: parent belongs to a different Cache", ErrEINVAL)
	}
	parent.dirMu.Lock()
	defer parent.dirMu.Unlock()

	c.mu.Lock()
	defer c.mu.Unlock()
	if parent.dead || parent.typ != TypeDir {
		return fmt.Errorf("%w: parent is not a live directory", ErrENOTDIR)
	}
	e := c.index[indexKey{parent: parent, name: name}]
	if e == nil {
		return fmt.Errorf("%w: %q", ErrENOENT, name)
	}
	if e.negativeExpired(c.now()) {
		c.detachLocked(e)
		c.invalidated++
		return fmt.Errorf("%w: %q", ErrENOENT, name)
	}
	if e.typ != TypeDir {
		return fmt.Errorf("%w: rmdir on non-directory %q", ErrENOTDIR, e.PathLocked())
	}
	if hasPositiveChildrenLocked(e) {
		return fmt.Errorf("%w: directory %q has cached entries", ErrENOTEMPTY, e.PathLocked())
	}
	c.invalidateSubtreeLocked(e)
	return nil
}

// RmdirPath is the path-based convenience wrapper around Rmdir.
func (c *Cache) RmdirPath(path string) error {
	parent, name, err := c.resolvePath(path)
	if err != nil {
		return err
	}
	return c.Rmdir(parent, name)
}
