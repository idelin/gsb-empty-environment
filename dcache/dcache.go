// Package dcache implements an embeddable, concurrency-safe hierarchical
// directory-entry cache (dcache) for a distributed file-system client.
//
// The cache models a Linux-VFS-style dentry tree:
//
//   - Every cached entry is a *Dentry* linked into a tree through its parent
//     pointer and the parent's child map.
//   - A hash index keyed by (parent pointer, name) gives O(1) lookup and is
//     the authoritative lookup structure.
//   - Positive dentries bind a non-zero inodeID to a lease version.
//   - Negative dentries have inodeID == 0 and carry an independent, shorter
//     TTL so that cached ENOENT answers expire promptly.
//   - Rename implements strict POSIX semantics with a deterministic global
//     lock order over the two parent directories, an ancestor/cycle guard and
//     the full existing-target type matrix.
//   - LRU reclamation only evicts unreferenced, childless leaf entries and
//     cascades to parents that become childless and unreferenced.
//   - Lease revocation drives recursive subtree invalidation.
//
// Only the Go standard library is used.
package dcache

import (
	"errors"
	"fmt"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// Sentinel errors mirror the POSIX errno vocabulary used by Rename and the
// directory mutations. Callers should use errors.Is to classify them.
var (
	// ErrEINVAL covers malformed arguments and the rename-into-descendant
	// cycle case.
	ErrEINVAL = errors.New("dcache: invalid argument (EINVAL)")
	// ErrENOENT is returned when a referenced dentry does not exist.
	ErrENOENT = errors.New("dcache: no such entry (ENOENT)")
	// ErrENOTEMPTY is returned when a directory rename target is non-empty.
	ErrENOTEMPTY = errors.New("dcache: directory not empty (ENOTEMPTY)")
	// ErrEISDIR is returned when a file is renamed onto an existing directory.
	ErrEISDIR = errors.New("dcache: is a directory (EISDIR)")
	// ErrENOTDIR is returned when a directory is renamed onto a non-directory.
	ErrENOTDIR = errors.New("dcache: not a directory (ENOTDIR)")
	// ErrEEXIST is returned by exclusive create helpers on collision.
	ErrEEXIST = errors.New("dcache: entry already exists (EEXIST)")
	// ErrStale is returned when a handle refers to an entry that was removed
	// by invalidation or an overwrite while the operation was in flight.
	ErrStale = errors.New("dcache: stale dentry (lease invalidated or replaced)")
)

// DefaultNegativeTTL is the independent short TTL applied to negative
// dentries when no WithNegativeTTL option is supplied.
const DefaultNegativeTTL = 2 * time.Second

// RootInodeID is the inodeID assigned to the synthetic root dentry when no
// WithRootInode option is supplied. It is always non-zero so the root is
// never mistaken for a negative dentry (negative means inodeID == 0).
const RootInodeID uint64 = 1

// Type is the cached inode type of a positive dentry.
type Type uint8

// Cached inode types.
const (
	// TypeUnknown marks a negative dentry (cached absence, inodeID == 0).
	TypeUnknown Type = 0
	// TypeFile is a regular file.
	TypeFile Type = 1
	// TypeDir is a directory.
	TypeDir Type = 2
)

// String returns the POSIX-ish type name.
func (t Type) String() string {
	switch t {
	case TypeFile:
		return "file"
	case TypeDir:
		return "dir"
	default:
		return "unknown"
	}
}

// indexKey is the hash-index key: the parent dentry identity (a stable
// pointer, the Go realization of the "(parent_ptr, name)" key) plus the name.
type indexKey struct {
	parent *Dentry
	name   string
}

// Dentry is one cached directory entry. Pointers to Dentry values are the
// handles exchanged with embedding clients.
//
// Structural fields (name, parent, children, inode identity, TTL, LRU links,
// dead) are guarded by Cache.mu. refCount is atomic so Ref/Unref are safe
// without the cache lock. The per-directory dirMu participates in the
// deterministic rename lock protocol and is never held while acquiring Cache.mu
// from the GC/invalidation paths.
type Dentry struct {
	cache *Cache

	id   uint64 // monotonic, cache-unique; defines global lock ordering
	name string

	parent   *Dentry
	children map[string]*Dentry // non-nil only for TypeDir; guarded by Cache.mu

	inodeID  uint64 // 0 => negative dentry
	typ      Type
	leaseVer uint64 // lease version bound to positive cache entries

	expiresAt time.Time // zero means no TTL (positive, lease-bound)

	refCount atomic.Int64

	// dirMu serializes directory-content mutations that name this dentry as
	// a parent. Rename locks the two parents in ascending id order.
	dirMu sync.Mutex

	// LRU doubly-linked list links, guarded by Cache.mu. Head is oldest.
	lruPrev   *Dentry
	lruNext   *Dentry
	lruLinked bool

	dead bool // removed from index/tree (unlink, overwrite, invalidation)
}

// ID returns the cache-unique monotonic identity of the dentry. It is stable
// for the lifetime of the object and is the key used for deterministic lock
// ordering.
func (e *Dentry) ID() uint64 { return e.id }

// Name returns the current entry name.
func (e *Dentry) Name() string {
	e.cache.mu.Lock()
	defer e.cache.mu.Unlock()
	return e.name
}

// Parent returns the current parent dentry (nil for the cache root).
func (e *Dentry) Parent() *Dentry {
	e.cache.mu.Lock()
	defer e.cache.mu.Unlock()
	return e.parent
}

// InodeID returns the bound inode id. Zero means the dentry is negative.
func (e *Dentry) InodeID() uint64 {
	e.cache.mu.Lock()
	defer e.cache.mu.Unlock()
	return e.inodeID
}

// Type returns the cached inode type.
func (e *Dentry) Type() Type {
	e.cache.mu.Lock()
	defer e.cache.mu.Unlock()
	return e.typ
}

// LeaseVersion returns the lease version the positive entry is bound to.
func (e *Dentry) LeaseVersion() uint64 {
	e.cache.mu.Lock()
	defer e.cache.mu.Unlock()
	return e.leaseVer
}

// IsNegative reports whether the dentry is a negative cache entry
// (inodeID == 0).
func (e *Dentry) IsNegative() bool { return e.inodeID == 0 }

// RefCount returns the current external reference count.
func (e *Dentry) RefCount() int64 { return e.refCount.Load() }

// Ref increments the reference count and returns the dentry for chaining.
// A caller that retains a *Dentry across cache operations must hold a Ref and
// release it with Unref. The cache itself keeps entries reachable through the
// index/tree/LRU until eviction; refcounts only pin entries against
// reclamation.
func (e *Dentry) Ref() *Dentry {
	e.refCount.Add(1)
	return e
}

// Unref decrements the reference count. It panics on unbalanced use.
func (e *Dentry) Unref() {
	if n := e.refCount.Add(-1); n < 0 {
		e.refCount.Add(1)
		panic("dcache: unbalanced Unref on dentry " + e.name)
	}
}

// Path returns the slash-separated absolute path of the dentry in the current
// tree (e.g. "/a/b"). It takes the cache lock and is safe for concurrent use.
func (e *Dentry) Path() string {
	e.cache.mu.Lock()
	defer e.cache.mu.Unlock()
	var parts []string
	for cur := e; cur != nil && cur != e.cache.root; cur = cur.parent {
		parts = append(parts, cur.name)
	}
	for i, j := 0, len(parts)-1; i < j; i, j = i+1, j-1 {
		parts[i], parts[j] = parts[j], parts[i]
	}
	return "/" + strings.Join(parts, "/")
}

// Stats is a point-in-time snapshot of cache accounting.
type Stats struct {
	// LiveEntries counts index entries plus the synthetic root.
	LiveEntries int
	// Positive counts positive dentries in the index.
	Positive int
	// Negative counts negative dentries in the index.
	Negative int
	// Evicted is the cumulative number of dentries reclaimed by Evict.
	Evicted int64
	// Invalidated is the cumulative number of dentries removed by subtree
	// invalidation or expired-negative sweeping.
	Invalidated int64
	// Renames is the cumulative number of committed rename operations.
	Renames int64
	// Overwrites is the cumulative number of rename targets replaced.
	Overwrites int64
}

// Option configures a Cache at construction.
type Option func(*Cache)

// WithNegativeTTL sets the independent TTL of negative dentries. A non-positive
// duration is ignored.
func WithNegativeTTL(ttl time.Duration) Option {
	return func(c *Cache) {
		if ttl > 0 {
			c.negTTL = ttl
		}
	}
}

// WithClock injects the clock used for TTL evaluation. It is intended for
// deterministic tests; production code uses time.Now by default.
func WithClock(now func() time.Time) Option {
	return func(c *Cache) {
		if now != nil {
			c.now = now
		}
	}
}

// WithRootInode overrides the root dentry's inode id. It must be non-zero.
func WithRootInode(inode uint64) Option {
	return func(c *Cache) {
		if inode != 0 {
			c.rootInode = inode
		}
	}
}

// Cache is the dcache engine. All methods are safe for concurrent use.
type Cache struct {
	mu sync.Mutex

	// index is the (parent_ptr, name) hash index.
	index map[indexKey]*Dentry

	// LRU list: lruOldest is the eviction candidate head, lruNewest the MRU
	// tail. All links are guarded by mu.
	lruOldest *Dentry
	lruNewest *Dentry

	nextID    uint64
	root      *Dentry
	rootInode uint64

	negTTL time.Duration
	now    func() time.Time

	evicted     int64
	invalidated int64
	renames     int64
	overwrites  int64
}

// New creates an empty dcache with a synthetic root directory.
func New(opts ...Option) *Cache {
	c := &Cache{
		index:     make(map[indexKey]*Dentry),
		negTTL:    DefaultNegativeTTL,
		now:       time.Now,
		rootInode: RootInodeID,
	}
	for _, opt := range opts {
		opt(c)
	}
	c.root = c.newDentryLocked(nil, "/", TypeDir, c.rootInode, 0)
	return c
}

// NewCache is an alias for New, provided for callers that prefer the
// constructor name NewCache.
func NewCache(opts ...Option) *Cache { return New(opts...) }

// Root returns the synthetic root directory dentry.
func (c *Cache) Root() *Dentry { return c.root }

// Stats returns a consistent snapshot of cache counters.
func (c *Cache) Stats() Stats {
	c.mu.Lock()
	defer c.mu.Unlock()
	s := Stats{
		LiveEntries: len(c.index) + 1,
		Evicted:     c.evicted,
		Invalidated: c.invalidated,
		Renames:     c.renames,
		Overwrites:  c.overwrites,
	}
	for _, e := range c.index {
		if e.inodeID == 0 {
			s.Negative++
		} else {
			s.Positive++
		}
	}
	return s
}

// newDentryLocked allocates a dentry with a fresh monotonic id. Callers hold
// c.mu.
func (c *Cache) newDentryLocked(parent *Dentry, name string, typ Type, inodeID, leaseVer uint64) *Dentry {
	c.nextID++
	e := &Dentry{
		cache:    c,
		id:       c.nextID,
		name:     name,
		parent:   parent,
		inodeID:  inodeID,
		typ:      typ,
		leaseVer: leaseVer,
	}
	if typ == TypeDir {
		e.children = make(map[string]*Dentry)
	}
	return e
}

// negativeExpired reports whether a negative dentry's independent TTL has
// elapsed. Positive entries never expire by TTL (they are lease-bound and are
// invalidated explicitly).
func (e *Dentry) negativeExpired(now time.Time) bool {
	return e.inodeID == 0 && !e.expiresAt.IsZero() && !now.Before(e.expiresAt)
}

// lruRemoveLocked unlinks e from the LRU list. Callers hold c.mu.
func (c *Cache) lruRemoveLocked(e *Dentry) {
	if !e.lruLinked {
		return
	}
	if e.lruPrev != nil {
		e.lruPrev.lruNext = e.lruNext
	} else {
		c.lruOldest = e.lruNext
	}
	if e.lruNext != nil {
		e.lruNext.lruPrev = e.lruPrev
	} else {
		c.lruNewest = e.lruPrev
	}
	e.lruPrev = nil
	e.lruNext = nil
	e.lruLinked = false
}

// lruPushNewestLocked inserts (or moves) e at the MRU tail. Callers hold c.mu.
func (c *Cache) lruPushNewestLocked(e *Dentry) {
	c.lruRemoveLocked(e)
	e.lruPrev = c.lruNewest
	e.lruNext = nil
	if c.lruNewest != nil {
		c.lruNewest.lruNext = e
	} else {
		c.lruOldest = e
	}
	c.lruNewest = e
	e.lruLinked = true
}

// lruTouchLocked marks e as recently used.
func (c *Cache) lruTouchLocked(e *Dentry) {
	if e.lruLinked {
		c.lruPushNewestLocked(e)
	}
}

// unlinkLocked removes e from the hash index, its parent's child map and the
// LRU list. It does not mark e dead; rename reuses the object afterwards.
// Callers hold c.mu.
func (c *Cache) unlinkLocked(e *Dentry) {
	key := indexKey{parent: e.parent, name: e.name}
	if cur := c.index[key]; cur == e {
		delete(c.index, key)
	}
	if e.parent != nil && e.parent.children != nil {
		if cur := e.parent.children[e.name]; cur == e {
			delete(e.parent.children, e.name)
		}
	}
	c.lruRemoveLocked(e)
}

// detachLocked removes e from all cache structures and marks it dead. Any
// external Ref keeps the object alive until Unref; it is simply unreachable
// from the cache afterwards. Callers hold c.mu.
func (c *Cache) detachLocked(e *Dentry) {
	c.unlinkLocked(e)
	e.dead = true
}

// addLocked inserts a fresh dentry into the index/tree/LRU. Callers hold c.mu.
func (c *Cache) addLocked(e *Dentry) {
	c.index[indexKey{parent: e.parent, name: e.name}] = e
	if e.parent != nil {
		if e.parent.children == nil {
			e.parent.children = make(map[string]*Dentry)
		}
		e.parent.children[e.name] = e
	}
	c.lruPushNewestLocked(e)
}

// Lookup resolves (parent, name) through the hash index. A fresh negative
// entry is returned as well (use IsNegative to distinguish). An expired
// negative is lazily evicted and yields (nil, false). The returned pointer is
// a borrowed reference: retain it across operations with Ref if needed.
func (c *Cache) Lookup(parent *Dentry, name string) (*Dentry, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	e := c.index[indexKey{parent: parent, name: name}]
	if e == nil {
		return nil, false
	}
	if e.negativeExpired(c.now()) {
		c.detachLocked(e)
		c.invalidated++
		return nil, false
	}
	c.lruTouchLocked(e)
	return e, true
}

// Peek returns the indexed dentry for (parent, name) without updating LRU
// recency and without lazily expiring entries. It is an inspection hook for
// tests and embedders that need existence checks without perturbing LRU
// order. A dead/detached entry is reported as absent.
func (c *Cache) Peek(parent *Dentry, name string) (*Dentry, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	e := c.index[indexKey{parent: parent, name: name}]
	if e == nil || e.dead {
		return nil, false
	}
	return e, true
}

// CacheNegative inserts (or refreshes) a negative dentry for (parent, name)
// with the configured short TTL. An existing positive dentry is never
// downgraded. Repeated calls on a fresh negative return the same entry.
func (c *Cache) CacheNegative(parent *Dentry, name string) (*Dentry, error) {
	if parent == nil || name == "" {
		return nil, fmt.Errorf("%w: nil parent or empty name", ErrEINVAL)
	}
	if parent.cache != c {
		return nil, fmt.Errorf("%w: parent belongs to a different Cache", ErrEINVAL)
	}
	parent.dirMu.Lock()
	defer parent.dirMu.Unlock()

	c.mu.Lock()
	defer c.mu.Unlock()
	if parent.dead || parent.typ != TypeDir {
		return nil, fmt.Errorf("%w: parent is not a live directory", ErrENOTDIR)
	}
	key := indexKey{parent: parent, name: name}
	if e := c.index[key]; e != nil {
		if e.inodeID != 0 {
			c.lruTouchLocked(e)
			return e, nil
		}
		if !e.negativeExpired(c.now()) {
			c.lruTouchLocked(e)
			return e, nil
		}
		c.detachLocked(e)
		c.invalidated++
	}
	e := c.newDentryLocked(parent, name, TypeUnknown, 0, 0)
	e.expiresAt = c.now().Add(c.negTTL)
	c.addLocked(e)
	return e, nil
}

// Create inserts a positive dentry bound to inodeID and leaseVer. It is the
// atomic create/fill path: when a negative dentry occupies the key it is
// promoted in place (the same *Dentry pointer is returned) so that no stale
// ENOENT can survive a successful server-side creation. An existing positive
// entry with the same inode is refreshed to leaseVer; a positive entry with a
// different inode is replaced (stale name reuse), dropping the old directory
// subtree when the type flips.
func (c *Cache) Create(parent *Dentry, name string, inodeID uint64, typ Type, leaseVer uint64) (*Dentry, error) {
	if parent == nil || name == "" {
		return nil, fmt.Errorf("%w: nil parent or empty name", ErrEINVAL)
	}
	if parent.cache != c {
		return nil, fmt.Errorf("%w: parent belongs to a different Cache", ErrEINVAL)
	}
	if inodeID == 0 {
		return nil, fmt.Errorf("%w: positive dentry requires non-zero inodeID", ErrEINVAL)
	}
	if typ != TypeFile && typ != TypeDir {
		return nil, fmt.Errorf("%w: invalid dentry type %d", ErrEINVAL, typ)
	}
	parent.dirMu.Lock()
	defer parent.dirMu.Unlock()

	c.mu.Lock()
	defer c.mu.Unlock()
	if parent.dead || parent.typ != TypeDir {
		return nil, fmt.Errorf("%w: parent is not a live directory", ErrENOTDIR)
	}
	if parent.children == nil {
		parent.children = make(map[string]*Dentry)
	}
	key := indexKey{parent: parent, name: name}
	e := c.index[key]
	if e != nil && e.negativeExpired(c.now()) {
		c.detachLocked(e)
		c.invalidated++
		e = nil
	}

	if e == nil {
		e = c.newDentryLocked(parent, name, typ, inodeID, leaseVer)
		c.addLocked(e)
		return e, nil
	}

	if e.inodeID == 0 {
		// Atomic negative -> positive promotion.
		e.inodeID = inodeID
		e.typ = typ
		e.leaseVer = leaseVer
		e.expiresAt = time.Time{}
		e.dead = false
		if typ == TypeDir && e.children == nil {
			e.children = make(map[string]*Dentry)
		}
		c.lruPushNewestLocked(e)
		return e, nil
	}

	if e.typ == TypeDir && typ != TypeDir {
		// The cached subtree belonged to the replaced directory inode.
		c.invalidateDescendantsLocked(e)
		e.children = make(map[string]*Dentry)
	}
	e.inodeID = inodeID
	e.typ = typ
	e.leaseVer = leaseVer
	e.expiresAt = time.Time{}
	if typ == TypeDir && e.children == nil {
		e.children = make(map[string]*Dentry)
	}
	c.lruPushNewestLocked(e)
	return e, nil
}

// SetLeaseVersion rebinds the lease version of a live positive dentry (lease
// renewal).
func (c *Cache) SetLeaseVersion(e *Dentry, version uint64) error {
	if e == nil {
		return ErrEINVAL
	}
	if e.cache != c {
		return fmt.Errorf("%w: dentry belongs to a different Cache", ErrEINVAL)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if e.dead || e.inodeID == 0 {
		return ErrStale
	}
	e.leaseVer = version
	return nil
}

// splitPath parses a slash-separated path. Empty segments (leading/trailing/
// repeated slashes) and "." are ignored; ".." is rejected because the cache
// tree has no parent-walk semantics beyond Dentry.Parent.
func splitPath(path string) ([]string, error) {
	parts := strings.Split(path, "/")
	out := make([]string, 0, len(parts))
	for _, p := range parts {
		switch p {
		case "", ".":
			continue
		case "..":
			return nil, fmt.Errorf("%w: '..' is not supported in cache paths", ErrEINVAL)
		default:
			if strings.ContainsAny(p, "\x00") {
				return nil, fmt.Errorf("%w: NUL in path", ErrEINVAL)
			}
			out = append(out, p)
		}
	}
	return out, nil
}

// resolvePath resolves a path to its immediate parent dentry and final name.
func (c *Cache) resolvePath(path string) (*Dentry, string, error) {
	parts, err := splitPath(path)
	if err != nil {
		return nil, "", err
	}
	if len(parts) == 0 {
		return nil, "", fmt.Errorf("%w: empty path", ErrEINVAL)
	}
	cur := c.root
	for _, comp := range parts[:len(parts)-1] {
		next, ok := c.Lookup(cur, comp)
		if !ok {
			return nil, "", fmt.Errorf("%w: path component %q", ErrENOENT, comp)
		}
		if next.Type() != TypeDir {
			return nil, "", fmt.Errorf("%w: path component %q is not a directory", ErrENOTDIR, comp)
		}
		cur = next
	}
	return cur, parts[len(parts)-1], nil
}

// LookupPath resolves a slash-separated path from the root and returns the
// dentry if present and non-expired.
func (c *Cache) LookupPath(path string) (*Dentry, bool) {
	parent, name, err := c.resolvePath(path)
	if err != nil {
		return nil, false
	}
	return c.Lookup(parent, name)
}

// CreatePath is the path-based convenience wrapper around Create.
func (c *Cache) CreatePath(path string, inodeID uint64, typ Type, leaseVer uint64) (*Dentry, error) {
	parent, name, err := c.resolvePath(path)
	if err != nil {
		return nil, err
	}
	return c.Create(parent, name, inodeID, typ, leaseVer)
}

// CacheNegativePath is the path-based convenience wrapper around
// CacheNegative.
func (c *Cache) CacheNegativePath(path string) (*Dentry, error) {
	parent, name, err := c.resolvePath(path)
	if err != nil {
		return nil, err
	}
	return c.CacheNegative(parent, name)
}

// Validate checks the internal invariants of the cache and returns a
// descriptive error if any are violated. It is intended for tests and
// embedders' self-checks:
//
//   - every index key matches the dentry's parent/name and child map;
//   - every child-map edge is backed by the index;
//   - the tree reachable from the root is acyclic and covers every indexed
//     dentry exactly once;
//   - the LRU list is internally linked and contains every live entry.
func (c *Cache) Validate() error {
	c.mu.Lock()
	defer c.mu.Unlock()

	for key, e := range c.index {
		if e.dead {
			return fmt.Errorf("validate: indexed dentry %q is marked dead", e.name)
		}
		if key.parent != e.parent || key.name != e.name {
			return fmt.Errorf("validate: index key %+v does not match dentry (%p,%q)", key, e.parent, e.name)
		}
		if e.parent != nil {
			if e.parent.dead {
				return fmt.Errorf("validate: dentry %q has dead parent", e.name)
			}
			got, ok := e.parent.children[e.name]
			if !ok || got != e {
				return fmt.Errorf("validate: parent %q child map missing %q", e.parent.name, e.name)
			}
		}
	}

	visited := make(map[*Dentry]bool)
	var walk func(e *Dentry, depth int) error
	walk = func(e *Dentry, depth int) error {
		if e == nil {
			return errors.New("validate: nil dentry in tree")
		}
		if visited[e] {
			return fmt.Errorf("validate: cycle or shared node at %q (depth %d)", e.PathLocked(), depth)
		}
		visited[e] = true
		if e.typ == TypeDir {
			for name, ch := range e.children {
				if ch.name != name {
					return fmt.Errorf("validate: child map key %q != dentry name %q", name, ch.name)
				}
				if ch.parent != e {
					return fmt.Errorf("validate: child %q parent pointer mismatch", name)
				}
				if err := walk(ch, depth+1); err != nil {
					return err
				}
			}
		} else if len(e.children) != 0 {
			return fmt.Errorf("validate: non-directory %q has children", e.name)
		}
		return nil
	}
	if err := walk(c.root, 0); err != nil {
		return err
	}
	if len(visited) != len(c.index)+1 {
		return fmt.Errorf("validate: reachable dentries %d != index entries %d + root", len(visited), len(c.index))
	}

	seenLRU := make(map[*Dentry]bool)
	var prev *Dentry
	for e := c.lruOldest; e != nil; e = e.lruNext {
		if seenLRU[e] {
			return errors.New("validate: cycle in LRU list")
		}
		seenLRU[e] = true
		if e.lruPrev != prev {
			return fmt.Errorf("validate: LRU prev link broken at %q", e.name)
		}
		prev = e
		if !e.lruLinked {
			return fmt.Errorf("validate: LRU node %q not marked linked", e.name)
		}
		if _, ok := c.index[indexKey{parent: e.parent, name: e.name}]; !ok {
			return fmt.Errorf("validate: LRU entry %q absent from index", e.name)
		}
	}
	if c.lruNewest != prev {
		return errors.New("validate: LRU tail mismatch")
	}
	if len(seenLRU) != len(c.index) {
		return fmt.Errorf("validate: LRU length %d != index length %d", len(seenLRU), len(c.index))
	}
	return nil
}

// PathLocked builds the path while the caller holds c.mu.
func (e *Dentry) PathLocked() string {
	var parts []string
	for cur := e; cur != nil && cur != e.cache.root; cur = cur.parent {
		parts = append(parts, cur.name)
	}
	for i, j := 0, len(parts)-1; i < j; i, j = i+1, j-1 {
		parts[i], parts[j] = parts[j], parts[i]
	}
	return "/" + strings.Join(parts, "/")
}
