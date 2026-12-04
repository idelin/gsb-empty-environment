# dcache

A concurrency-safe, embeddable hierarchical directory-entry cache (dcache)
and atomic rename engine for a distributed file-system client. Standard
library only.

```go
import "prescreen.local/ps-8ba287b475/dcache"

c := dcache.New(
    dcache.WithNegativeTTL(2 * time.Second), // independent short TTL for ENOENT cache
)
root := c.Root()

// Positive cache fill after a server lookup / lease grant.
dir, _ := c.Create(root, "data", 1001, dcache.TypeDir, leaseVersion)
file, _ := c.Create(dir, "a.bin", 2002, dcache.TypeFile, leaseVersion)

// Cache a high-frequency ENOENT; a later Create on the same key promotes the
// very same *Dentry atomically (no stale ENOENT window).
neg, _ := c.CacheNegative(dir, "missing")
promoted, _ := c.Create(dir, "missing", 3003, dcache.TypeFile, leaseVersion)
_ = neg == promoted

// Strict POSIX rename with cycle guard and target-type matrix.
moved, err := c.Rename(dir, "a.bin", root, "archive/a.bin")
if errors.Is(err, dcache.ErrEINVAL) { /* rename into self/descendant */ }
if errors.Is(err, dcache.ErrENOTEMPTY) { /* non-empty directory target */ }
if errors.Is(err, dcache.ErrEISDIR) { /* file onto directory */ }
if errors.Is(err, dcache.ErrENOTDIR) { /* directory onto file */ }

// Lease revocation: recursively drop the whole subtree.
_ = c.InvalidateSubtree(dir)

// Reference pinning + LRU reclamation (only refCount==0 childless leaves;
// parents cascade once they become empty and unreferenced).
f := moved.Ref()
f.Unref()
n := c.Evict(0)

// Self-check used by tests and embedders.
_ = c.Validate()
```

## Design notes

- **Index**: `map[indexKey{parent *Dentry, name string}]*Dentry` is the
  `(parent_ptr, name)` hash index; each `Dentry` also links into its parent's
  child map and a global LRU list.
- **Entries**: positive dentries carry non-zero `inodeID` and a lease version;
  negative dentries have `inodeID == 0` and their own short TTL (inject a clock
  with `WithClock` for deterministic tests).
- **Rename locking**: the two parent `dirMu` locks are acquired in global
  `Dentry.id` order, then `Cache.mu`; no cache critical section takes a
  directory lock, so concurrent cross-directory renames cannot deadlock. The
  ancestor/cycle check and all target checks run under `Cache.mu` with the
  commit, making renames linearizable and the tree acyclic.
- **Reclamation**: `Evict(limit)` scans LRU oldest-first and only removes
  live entries with `RefCount()==0` and no children; removing a leaf may
  cascade-reclaim a parent that became childless and unreferenced.
- **Invalidation**: `InvalidateSubtree` / `InvalidateChildren` /
  `InvalidatePath` recursively detach subtrees; externally `Ref`-pinned
  objects stay alive until `Unref`.

## Tests

```sh
go test ./dcache/ -count=1
go test -race ./dcache/ -count=1
```

The suite covers concurrent cross-rename anti-cycle/anti-deadlock stress,
negative promotion and TTL expiry, the full rename target matrix (including
`ENOTEMPTY`/`EISDIR`/`ENOTDIR`), LRU ordering with refcount pinning and
cascade, refcount conservation, and recursive subtree invalidation.
