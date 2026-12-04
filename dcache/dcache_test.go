package dcache_test

import (
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-8ba287b475/dcache"
)

// ptFakeClock is a deterministic injectable clock for TTL tests.
type ptFakeClock struct {
	mu sync.Mutex
	t  time.Time
}

func ptNewClock() *ptFakeClock {
	return &ptFakeClock{t: time.Date(2026, 12, 5, 9, 0, 0, 0, time.UTC)}
}

func (c *ptFakeClock) now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

func (c *ptFakeClock) advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.t = c.t.Add(d)
}

// ptMustDir creates a positive directory dentry or fails the test.
func ptMustDir(t *testing.T, c *dcache.Cache, parent *dcache.Dentry, name string, inode uint64) *dcache.Dentry {
	t.Helper()
	e, err := c.Create(parent, name, inode, dcache.TypeDir, 1)
	if err != nil {
		t.Fatalf("Create dir %q: %v", name, err)
	}
	return e
}

// ptMustFile creates a positive file dentry or fails the test.
func ptMustFile(t *testing.T, c *dcache.Cache, parent *dcache.Dentry, name string, inode uint64, lease uint64) *dcache.Dentry {
	t.Helper()
	e, err := c.Create(parent, name, inode, dcache.TypeFile, lease)
	if err != nil {
		t.Fatalf("Create file %q: %v", name, err)
	}
	return e
}

func ptMustNegative(t *testing.T, c *dcache.Cache, parent *dcache.Dentry, name string) *dcache.Dentry {
	t.Helper()
	e, err := c.CacheNegative(parent, name)
	if err != nil {
		t.Fatalf("CacheNegative %q: %v", name, err)
	}
	return e
}

func ptLookup(t *testing.T, c *dcache.Cache, parent *dcache.Dentry, name string) *dcache.Dentry {
	t.Helper()
	e, ok := c.Lookup(parent, name)
	if !ok {
		t.Fatalf("Lookup %q: expected entry", name)
	}
	return e
}

func ptRequireErrIs(t *testing.T, err error, target error, msg string) {
	t.Helper()
	if err == nil {
		t.Fatalf("%s: expected error wrapping %v, got nil", msg, target)
	}
	if !errors.Is(err, target) {
		t.Fatalf("%s: expected error wrapping %v, got %v", msg, target, err)
	}
}

// TestPT_NegativePromotion verifies the atomic negative -> positive transition
// preserves the dentry pointer and binds inodeID + lease version.
func TestPT_NegativePromotion(t *testing.T) {
	clk := ptNewClock()
	c := dcache.New(dcache.WithClock(clk.now), dcache.WithNegativeTTL(time.Second))
	root := c.Root()

	neg := ptMustNegative(t, c, root, "ghost")
	if !neg.IsNegative() || neg.InodeID() != 0 || neg.Type() != dcache.TypeUnknown {
		t.Fatalf("expected negative dentry, got inode=%d type=%v", neg.InodeID(), neg.Type())
	}
	if got, ok := c.Lookup(root, "ghost"); !ok || got != neg {
		t.Fatal("fresh negative lookup must return the cached pointer")
	}

	// Re-caching a fresh negative is idempotent and does not replace it.
	if again := ptMustNegative(t, c, root, "ghost"); again != neg {
		t.Fatal("CacheNegative on a fresh negative must return the same dentry")
	}

	promoted, err := c.Create(root, "ghost", 4242, dcache.TypeFile, 9)
	if err != nil {
		t.Fatalf("Create promoting negative: %v", err)
	}
	if promoted != neg {
		t.Fatal("atomic promotion must reuse the negative dentry pointer")
	}
	if promoted.IsNegative() || promoted.InodeID() != 4242 ||
		promoted.Type() != dcache.TypeFile || promoted.LeaseVersion() != 9 {
		t.Fatalf("promoted dentry not bound correctly: inode=%d type=%v lease=%d neg=%v",
			promoted.InodeID(), promoted.Type(), promoted.LeaseVersion(), promoted.IsNegative())
	}
	if got := ptLookup(t, c, root, "ghost"); got != promoted {
		t.Fatal("lookup after promotion must return the promoted dentry")
	}
	if st := c.Stats(); st.Negative != 0 || st.Positive != 1 {
		t.Fatalf("stats after promotion: %+v", st)
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}

	// A positive entry is never downgraded by a negative cache fill.
	if e := ptMustNegative(t, c, root, "ghost"); e != promoted {
		t.Fatal("CacheNegative must not downgrade a positive dentry")
	}
}

// TestPT_NegativeTTLExpiry verifies the independent short TTL: negatives expire
// at the deadline and lazy/sweep removal makes lookups miss, while positive
// lease-bound entries survive arbitrary clock jumps.
func TestPT_NegativeTTLExpiry(t *testing.T) {
	clk := ptNewClock()
	c := dcache.New(dcache.WithClock(clk.now), dcache.WithNegativeTTL(100*time.Millisecond))
	root := c.Root()

	neg := ptMustNegative(t, c, root, "ephemeral")
	clk.advance(99 * time.Millisecond)
	if got, ok := c.Lookup(root, "ephemeral"); !ok || got != neg {
		t.Fatal("negative must still be fresh at 99ms")
	}

	// Exactly at the TTL boundary the entry is expired.
	clk.advance(1 * time.Millisecond)
	if _, ok := c.Lookup(root, "ephemeral"); ok {
		t.Fatal("negative must expire at the TTL deadline")
	}
	if _, ok := c.Lookup(root, "ephemeral"); ok {
		t.Fatal("expired negative must be lazily removed (second lookup still misses)")
	}
	if st := c.Stats(); st.Negative != 0 || st.LiveEntries != 1 {
		t.Fatalf("expired negative should be gone from index: %+v", st)
	}

	// SweepExpired removes expired entries in bulk.
	ptMustNegative(t, c, root, "soon")
	clk.advance(200 * time.Millisecond)
	if n := c.SweepExpired(); n != 1 {
		t.Fatalf("SweepExpired removed %d, want 1", n)
	}
	if _, ok := c.Lookup(root, "soon"); ok {
		t.Fatal("swept negative still visible")
	}

	// Positive entries have no TTL of their own: a huge clock jump keeps them.
	pos := ptMustFile(t, c, root, "durable", 7, 1)
	clk.advance(24 * time.Hour)
	if got, ok := c.Lookup(root, "durable"); !ok || got != pos {
		t.Fatal("positive lease-bound entry must not expire on clock jump")
	}

	// After expiry the name can be re-cached and then promoted to a fresh
	// positive without stale ENOENT.
	neg2 := ptMustNegative(t, c, root, "ephemeral")
	fresh, err := c.Create(root, "ephemeral", 99, dcache.TypeFile, 1)
	if err != nil {
		t.Fatalf("re-create after expiry: %v", err)
	}
	if fresh != neg2 || fresh.InodeID() != 99 {
		t.Fatal("re-cached negative must promote in place to new inode")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

// TestPT_PathHelpers exercises slash-path resolution and wrappers.
func TestPT_PathHelpers(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	a := ptMustDir(t, c, root, "a", 1)
	b := ptMustDir(t, c, a, "b", 2)
	ptMustFile(t, c, b, "f", 3, 1)

	if got, ok := c.LookupPath("/a/b/f"); !ok || got.InodeID() != 3 {
		t.Fatalf("LookupPath absolute failed: %+v ok=%v", got, ok)
	}
	if got, ok := c.LookupPath("a//b/./f/"); !ok || got.InodeID() != 3 {
		t.Fatalf("LookupPath tolerant parsing failed: %+v ok=%v", got, ok)
	}
	if _, ok := c.LookupPath("/a/missing/f"); ok {
		t.Fatal("LookupPath through missing component must miss")
	}
	if _, err := c.CreatePath("/a/b/g", 4, dcache.TypeFile, 1); err != nil {
		t.Fatalf("CreatePath: %v", err)
	}
	if got, ok := c.LookupPath("/a/b/g"); !ok || got.InodeID() != 4 {
		t.Fatal("CreatePath did not populate cache")
	}
	if _, err := c.CreatePath("/a/../b", 1, dcache.TypeFile, 1); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("'..' path must be EINVAL, got %v", err)
	}
	if got := b.Path(); got != "/a/b" {
		t.Fatalf("Path() = %q, want /a/b", got)
	}
}

// TestPT_RenameNoOpAndMissing covers the POSIX same-key no-op and ENOENT.
func TestPT_RenameNoOpAndMissing(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	f := ptMustFile(t, c, root, "f", 1, 1)

	got, err := c.Rename(root, "f", root, "f")
	if err != nil || got != f {
		t.Fatalf("same-key rename must be no-op returning entry: got=%v err=%v", got, err)
	}
	if _, err := c.Rename(root, "nope", root, "x"); !errors.Is(err, dcache.ErrENOENT) {
		t.Fatalf("missing source must be ENOENT, got %v", err)
	}
	if _, err := c.Rename(nil, "f", root, "g"); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("nil parent must be EINVAL, got %v", err)
	}
}

// TestPT_RenameCycleGuard verifies the parent-chain ancestor detection rejects
// renaming a directory into itself or any descendant, via both pointer and
// path APIs, and leaves the tree intact.
func TestPT_RenameCycleGuard(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	top := ptMustDir(t, c, root, "top", 10)
	sub := ptMustDir(t, c, top, "sub", 11)
	deep := ptMustDir(t, c, sub, "deep", 12)
	ptMustFile(t, c, deep, "leaf", 13, 1)
	other := ptMustDir(t, c, root, "other", 14)
	ptMustFile(t, c, other, "keep", 15, 1)

	cases := []struct {
		name      string
		run       func() error
		wantEntry *dcache.Dentry
	}{
		{
			name: "dir into itself as new parent",
			run: func() error {
				_, err := c.Rename(top, "sub", sub, "moved")
				return err
			},
			wantEntry: sub,
		},
		{
			name: "dir into descendant dir",
			run: func() error {
				_, err := c.Rename(root, "top", sub, "inside")
				return err
			},
			wantEntry: top,
		},
		{
			name: "deep dir into own descendant",
			run: func() error {
				_, err := c.Rename(sub, "deep", deep, "x")
				return err
			},
			wantEntry: deep,
		},
		{
			name: "path form crossing two levels",
			run: func() error {
				_, err := c.RenamePath("/top/sub", "/top/sub/deep/relocated")
				return err
			},
			wantEntry: sub,
		},
		{
			name: "path form root dir into nested path",
			run: func() error {
				_, err := c.RenamePath("/top", "/top/sub/top-copy")
				return err
			},
			wantEntry: top,
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			err := tc.run()
			ptRequireErrIs(t, err, dcache.ErrEINVAL, tc.name)
			if got, ok := c.Lookup(root, tc.wantEntry.Name()); ok && got != tc.wantEntry {
				t.Fatalf("%s: original entry pointer changed after rejected rename", tc.name)
			}
			if err := c.Validate(); err != nil {
				t.Fatalf("%s: Validate after rejection: %v", tc.name, err)
			}
		})
	}

	// The tree is still the original acyclic shape.
	if got := ptLookup(t, c, deep, "leaf"); got.InodeID() != 13 {
		t.Fatal("deep leaf lost after cycle-guard attempts")
	}
	if _, ok := c.LookupPath("/top/sub/deep/relocated"); ok {
		t.Fatal("rejected rename must not create destination")
	}
	if _, ok := c.LookupPath("/top/sub/top-copy"); ok {
		t.Fatal("rejected rename must not create destination")
	}
}

// TestPT_RenameTargetMatrix exercises every existing-target rule.
func TestPT_RenameTargetMatrix(t *testing.T) {
	c := dcache.New()
	root := c.Root()

	// --- same-type file atomic overwrite ---
	dirA := ptMustDir(t, c, root, "A", 10)
	dirB := ptMustDir(t, c, root, "B", 11)
	srcFile := ptMustFile(t, c, dirA, "f", 100, 1)
	dstFile := ptMustFile(t, c, dirB, "f", 200, 1)
	dstFile.Ref() // simulate an open handle pinning the old target

	moved, err := c.Rename(dirA, "f", dirB, "f")
	if err != nil {
		t.Fatalf("file overwrite rename: %v", err)
	}
	if moved != srcFile {
		t.Fatal("rename must move the source dentry object")
	}
	if got := ptLookup(t, c, dirB, "f"); got != srcFile || got.InodeID() != 100 {
		t.Fatal("target must now be the source inode (atomic overwrite)")
	}
	if _, ok := c.Lookup(dirA, "f"); ok {
		t.Fatal("source key must be empty after rename")
	}
	if dstFile.RefCount() != 1 {
		t.Fatalf("pinned overwritten target must keep its external ref, got %d", dstFile.RefCount())
	}
	dstFile.Unref()
	if st := c.Stats(); st.Overwrites != 1 || st.Renames != 1 {
		t.Fatalf("counters wrong: %+v", st)
	}

	// --- empty directory atomic replacement ---
	empty1 := ptMustDir(t, c, root, "empty1", 30)
	empty2 := ptMustDir(t, c, root, "empty2", 31)
	empty2.Ref() // pin the replaced empty directory
	movedDir, err := c.Rename(root, "empty1", root, "empty2")
	if err != nil {
		t.Fatalf("empty-dir replace: %v", err)
	}
	if movedDir != empty1 {
		t.Fatal("empty directory replacement must move source dentry")
	}
	if got := ptLookup(t, c, root, "empty2"); got != empty1 {
		t.Fatal("empty2 key must alias the moved empty1 dentry")
	}
	if _, ok := c.Lookup(root, "empty1"); ok {
		t.Fatal("old empty1 key must be gone")
	}
	if empty2.RefCount() != 1 {
		t.Fatalf("replaced dir must retain external ref, got %d", empty2.RefCount())
	}
	empty2.Unref()

	// --- non-empty destination directory => ENOTEMPTY ---
	nonEmptyTarget := ptMustDir(t, c, root, "targetDir", 40)
	ptMustFile(t, c, nonEmptyTarget, "kid", 401, 1)
	emptySource := ptMustDir(t, c, root, "sourceDir", 41)
	_, err = c.Rename(root, "sourceDir", root, "targetDir")
	ptRequireErrIs(t, err, dcache.ErrENOTEMPTY, "non-empty dir overwrite")
	if got := ptLookup(t, c, root, "sourceDir"); got != emptySource {
		t.Fatal("source must remain after ENOTEMPTY")
	}
	if got := ptLookup(t, c, root, "targetDir"); got != nonEmptyTarget {
		t.Fatal("target must remain after ENOTEMPTY")
	}
	if got := ptLookup(t, c, nonEmptyTarget, "kid"); got.InodeID() != 401 {
		t.Fatal("target child must remain intact")
	}

	// --- file source onto directory destination => EISDIR ---
	plainFile := ptMustFile(t, c, root, "plainFile", 50, 1)
	plainDir := ptMustDir(t, c, root, "plainDir", 51)
	_, err = c.Rename(root, "plainFile", root, "plainDir")
	ptRequireErrIs(t, err, dcache.ErrEISDIR, "file onto dir")
	if got := ptLookup(t, c, root, "plainFile"); got != plainFile {
		t.Fatal("file source must remain after EISDIR")
	}
	if got := ptLookup(t, c, root, "plainDir"); got != plainDir {
		t.Fatal("dir target must remain after EISDIR")
	}

	// --- directory source onto file destination => ENOTDIR ---
	dirSource := ptMustDir(t, c, root, "dirSource", 60)
	fileTarget := ptMustFile(t, c, root, "fileTarget", 61, 1)
	_, err = c.Rename(root, "dirSource", root, "fileTarget")
	ptRequireErrIs(t, err, dcache.ErrENOTDIR, "dir onto file")
	if got := ptLookup(t, c, root, "dirSource"); got != dirSource {
		t.Fatal("dir source must remain after ENOTDIR")
	}
	if got := ptLookup(t, c, root, "fileTarget"); got != fileTarget {
		t.Fatal("file target must remain after ENOTDIR")
	}

	// --- negative destination is treated as absent and atomically replaced ---
	negDst := ptMustNegative(t, c, root, "negDst")
	realSrc := ptMustFile(t, c, root, "realSrc", 70, 1)
	m, err := c.Rename(root, "realSrc", root, "negDst")
	if err != nil {
		t.Fatalf("rename over negative target: %v", err)
	}
	if m != realSrc {
		t.Fatal("rename over negative must move source object")
	}
	if got := ptLookup(t, c, root, "negDst"); got != realSrc || got.InodeID() != 70 {
		t.Fatal("negative target must be replaced by the moved positive entry")
	}
	if negDst.RefCount() != 0 {
		t.Fatal("detached negative has no external refs")
	}

	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

// TestPT_UnlinkRmdir verifies the basic unlink/rmdir guards used alongside
// rename in the concurrency tests.
func TestPT_UnlinkRmdir(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	f := ptMustFile(t, c, root, "f", 1, 1)
	d := ptMustDir(t, c, root, "d", 2)
	child := ptMustFile(t, c, d, "c", 3, 1)
	if got := ptLookup(t, c, root, "f"); got != f {
		t.Fatal("initial file lookup identity mismatch")
	}

	if err := c.Unlink(root, "d"); !errors.Is(err, dcache.ErrEISDIR) {
		t.Fatalf("Unlink dir must be EISDIR, got %v", err)
	}
	if err := c.Rmdir(root, "d"); !errors.Is(err, dcache.ErrENOTEMPTY) {
		t.Fatalf("Rmdir non-empty must be ENOTEMPTY, got %v", err)
	}
	if got := ptLookup(t, c, d, "c"); got != child {
		t.Fatal("child lookup identity mismatch")
	}
	if err := c.Unlink(d, "c"); err != nil {
		t.Fatalf("Unlink child: %v", err)
	}
	if _, ok := c.Lookup(d, "c"); ok {
		t.Fatal("child still present after Unlink")
	}
	if err := c.Rmdir(root, "d"); err != nil {
		t.Fatalf("Rmdir empty dir: %v", err)
	}
	if err := c.Unlink(root, "f"); err != nil {
		t.Fatalf("Unlink file: %v", err)
	}
	if err := c.Unlink(root, "f"); !errors.Is(err, dcache.ErrENOENT) {
		t.Fatalf("repeat Unlink must be ENOENT, got %v", err)
	}
	notDir := ptMustFile(t, c, root, "notDir", 9, 1)
	if got, ok := c.Peek(root, "notDir"); !ok || got != notDir {
		t.Fatal("notDir setup failed")
	}
	if err := c.Rmdir(root, "notDir"); !errors.Is(err, dcache.ErrENOTDIR) {
		t.Fatalf("Rmdir file must be ENOTDIR, got %v", err)
	}
	if _, ok := c.Peek(root, "notDir"); !ok {
		t.Fatal("file target must survive rejected Rmdir")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

// TestPT_LRUTouchOrder verifies that Lookup refreshes LRU recency and Evict
// reclaims the oldest eligible entry first.
func TestPT_LRUTouchOrder(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	x := ptMustFile(t, c, root, "x", 1, 1)
	y := ptMustFile(t, c, root, "y", 2, 1)
	z := ptMustFile(t, c, root, "z", 3, 1)
	if got, ok := c.Peek(root, "y"); !ok || got != y {
		t.Fatal("y identity mismatch")
	}
	if got, ok := c.Peek(root, "z"); !ok || got != z {
		t.Fatal("z identity mismatch")
	}

	// Creation order is x, y, z (oldest -> newest). Touching x makes y the
	// oldest entry.
	if got := ptLookup(t, c, root, "x"); got != x {
		t.Fatal("lookup identity mismatch")
	}
	if n := c.Evict(1); n != 1 {
		t.Fatalf("Evict(1) removed %d, want 1", n)
	}
	if _, ok := c.Peek(root, "y"); ok {
		t.Fatal("LRU oldest (y) must be evicted after x was touched")
	}
	if _, ok := c.Peek(root, "x"); !ok {
		t.Fatal("recently touched x must survive")
	}
	if got, ok := c.Peek(root, "z"); !ok || got != z {
		t.Fatal("z must survive")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

// TestPT_EvictLRURefcountCascade verifies LRU order, reference pinning and
// cascade reclamation of newly-childless unreferenced parents. Peek is used
// for existence checks so the test's LRU ordering is not perturbed.
func TestPT_EvictLRURefcountCascade(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	dir := ptMustDir(t, c, root, "D", 1)
	f1 := ptMustFile(t, c, dir, "f1", 2, 1)
	f2 := ptMustFile(t, c, dir, "f2", 3, 1)
	neg := ptMustNegative(t, c, dir, "neg")
	aaa := ptMustFile(t, c, root, "aaa", 4, 1)
	bbb := ptMustFile(t, c, root, "bbb", 5, 1)
	if f2.InodeID() != 3 || neg.InodeID() != 0 || bbb.InodeID() != 5 {
		t.Fatal("setup identity mismatch")
	}

	// Touch aaa so the LRU oldest -> newest order becomes
	// D, f1, f2, neg, bbb, aaa.
	if got := ptLookup(t, c, root, "aaa"); got != aaa {
		t.Fatal("aaa touch identity mismatch")
	}

	// Pin the directory and one child: they must never be evicted.
	dir.Ref()
	f1.Ref()

	// D is non-leaf and f1 is pinned, so f2 is the oldest eligible victim.
	if n := c.Evict(1); n != 1 {
		t.Fatalf("Evict(1) removed %d, want 1 (f2 oldest eligible)", n)
	}
	if _, ok := c.Peek(dir, "f2"); ok {
		t.Fatal("f2 should be evicted as oldest eligible leaf")
	}
	if got, ok := c.Peek(dir, "f1"); !ok || got != f1 {
		t.Fatal("ref-pinned f1 must survive eviction")
	}
	if got, ok := c.Peek(root, "D"); !ok || got != dir {
		t.Fatal("ref-pinned directory must survive eviction")
	}

	// Next oldest eligible is the negative leaf (D still has f1).
	if n := c.Evict(1); n != 1 {
		t.Fatalf("Evict(1) removed %d, want 1 (negative)", n)
	}
	if _, ok := c.Peek(dir, "neg"); ok {
		t.Fatal("negative leaf should be evicted")
	}

	// Release f1: it is now the oldest eligible leaf. After it is removed D is
	// childless but still referenced, so the cascade must stop at D.
	f1.Unref()
	if n := c.Evict(1); n != 1 {
		t.Fatalf("Evict(1) removed %d, want 1 (f1)", n)
	}
	if _, ok := c.Peek(dir, "f1"); ok {
		t.Fatal("unpinned f1 should be evicted")
	}
	if got, ok := c.Peek(root, "D"); !ok || got != dir {
		t.Fatal("pinned D must survive even though childless")
	}
	if dir.RefCount() != 1 || f1.RefCount() != 0 {
		t.Fatalf("refcounts D=%d f1=%d, want D=1 f1=0", dir.RefCount(), f1.RefCount())
	}

	// Release D: it is now the oldest eligible entry and is reclaimed; the
	// cascade stops at the root boundary.
	dir.Unref()
	if n := c.Evict(1); n != 1 {
		t.Fatalf("Evict(1) removed %d, want 1 (D cascade root boundary)", n)
	}
	if _, ok := c.Peek(root, "D"); ok {
		t.Fatal("D should be evicted once unreferenced and childless")
	}
	if dir.RefCount() != 0 {
		t.Fatalf("D refCount = %d, want 0", dir.RefCount())
	}

	// Remaining root leaves bbb then aaa are reclaimed in LRU order.
	if n := c.Evict(2); n != 2 {
		t.Fatalf("Evict(2) removed %d, want 2 (bbb, aaa)", n)
	}
	if _, ok := c.Peek(root, "aaa"); ok {
		t.Fatal("aaa should be evicted")
	}
	if _, ok := c.Peek(root, "bbb"); ok {
		t.Fatal("bbb should be evicted")
	}
	if st := c.Stats(); st.LiveEntries != 1 || st.Evicted != 6 {
		t.Fatalf("cache should be down to root with 6 evictions; stats=%+v", st)
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

// TestPT_RefcountConservation pins a large batch, proves eviction respects
// pins, balances every Ref/Unref, and reclaims everything afterwards.
func TestPT_RefcountConservation(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	const nDirs, nFiles = 20, 50

	type pin struct {
		e     *dcache.Dentry
		count int64
	}
	var pins []pin
	var totalRefs int64

	for d := 0; d < nDirs; d++ {
		dir := ptMustDir(t, c, root, fmt.Sprintf("d%d", d), uint64(1000+d))
		k := int64(d%3 + 1)
		for i := int64(0); i < k; i++ {
			dir.Ref()
			atomic.AddInt64(&totalRefs, 1)
		}
		pins = append(pins, pin{dir, k})
		for f := 0; f < nFiles; f++ {
			file := ptMustFile(t, c, dir, fmt.Sprintf("f%d", f), uint64(2000+d*nFiles+f), 1)
			kf := int64((d+f)%4 + 1)
			for i := int64(0); i < kf; i++ {
				file.Ref()
				atomic.AddInt64(&totalRefs, 1)
			}
			pins = append(pins, pin{file, kf})
		}
	}

	// Aggressive eviction must not touch any pinned entry (all have ref>0).
	if n := c.Evict(0); n != 0 {
		t.Fatalf("nothing is evictable while every entry is pinned, removed %d", n)
	}
	for _, p := range pins {
		if p.e.RefCount() != p.count {
			t.Fatalf("refcount drifted for %s: got %d want %d", p.e.Path(), p.e.RefCount(), p.count)
		}
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate while pinned: %v", err)
	}

	// Release exactly the references taken.
	var released int64
	for _, p := range pins {
		for i := int64(0); i < p.count; i++ {
			p.e.Unref()
			atomic.AddInt64(&released, 1)
		}
	}
	if released != totalRefs {
		t.Fatalf("released %d refs, took %d", released, totalRefs)
	}
	for _, p := range pins {
		if p.e.RefCount() != 0 {
			t.Fatalf("%s refcount %d after balanced Unref", p.e.Path(), p.e.RefCount())
		}
	}

	// Now the whole tree is reclaimable via cascade.
	if n := c.Evict(0); n != nDirs*(1+nFiles) {
		t.Fatalf("cascade eviction removed %d, want %d", n, nDirs*(1+nFiles))
	}
	if st := c.Stats(); st.LiveEntries != 1 {
		t.Fatalf("only root should remain, stats=%+v", st)
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate after full eviction: %v", err)
	}
}

// TestPT_SubtreeInvalidation verifies recursive lease-revocation invalidation,
// including pinned entries and the keep-parent variant.
func TestPT_SubtreeInvalidation(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	leaseDir := ptMustDir(t, c, root, "leaseDir", 1)
	ptMustFile(t, c, leaseDir, "c1", 2, 1)
	sub := ptMustDir(t, c, leaseDir, "sub", 3)
	deep := ptMustFile(t, c, sub, "c2", 4, 1)
	ptMustNegative(t, c, sub, "neg")
	ptMustFile(t, c, leaseDir, "c3", 5, 1)
	deep.Ref() // pin a deep entry across invalidation

	if err := c.InvalidateSubtree(leaseDir); err != nil {
		t.Fatalf("InvalidateSubtree: %v", err)
	}
	for _, path := range []string{"/leaseDir", "/leaseDir/c1", "/leaseDir/sub", "/leaseDir/sub/c2", "/leaseDir/sub/neg", "/leaseDir/c3"} {
		if _, ok := c.LookupPath(path); ok {
			t.Fatalf("path %s still visible after subtree invalidation", path)
		}
	}
	if deep.RefCount() != 1 {
		t.Fatalf("pinned deep entry refCount = %d, want 1", deep.RefCount())
	}
	deep.Unref()
	if st := c.Stats(); st.LiveEntries != 1 {
		t.Fatalf("only root remains after invalidation: %+v", st)
	}
	// Idempotent on the detached handle.
	if err := c.InvalidateSubtree(leaseDir); err != nil {
		t.Fatalf("repeat InvalidateSubtree must be idempotent: %v", err)
	}
	if err := c.InvalidateSubtree(nil); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("nil invalidation must be EINVAL, got %v", err)
	}
	if err := c.InvalidatePath("/missing"); !errors.Is(err, dcache.ErrENOENT) {
		t.Fatalf("InvalidatePath missing must be ENOENT, got %v", err)
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}

	// InvalidateChildren drops descendants but keeps the leased directory.
	keep := ptMustDir(t, c, root, "keep", 10)
	ptMustFile(t, c, keep, "x", 11, 1)
	subKeep := ptMustDir(t, c, keep, "k", 12)
	ptMustFile(t, c, subKeep, "y", 13, 1)
	n, err := c.InvalidateChildren(keep)
	if err != nil {
		t.Fatalf("InvalidateChildren: %v", err)
	}
	if n != 3 { // x, k, y
		t.Fatalf("InvalidateChildren removed %d, want 3", n)
	}
	if got := ptLookup(t, c, root, "keep"); got != keep {
		t.Fatal("leased directory itself must survive InvalidateChildren")
	}
	if _, ok := c.Lookup(keep, "x"); ok {
		t.Fatal("child x must be invalidated")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate after InvalidateChildren: %v", err)
	}
}

// TestPT_RenameDirectoryCarriesSubtree verifies that moving a directory with
// cached descendants only rekeys the moved dentry itself: descendant
// (parent_ptr, name) index entries stay valid and the whole subtree is
// reachable at the new path.
func TestPT_RenameDirectoryCarriesSubtree(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	srcParent := ptMustDir(t, c, root, "src", 1)
	moved := ptMustDir(t, c, srcParent, "tree", 2)
	child := ptMustFile(t, c, moved, "child", 3, 1)
	grand := ptMustDir(t, c, moved, "grand", 4)
	grandChild := ptMustFile(t, c, grand, "g", 5, 1)
	neg := ptMustNegative(t, c, moved, "nope")
	dstParent := ptMustDir(t, c, root, "dst", 6)

	m, err := c.Rename(srcParent, "tree", dstParent, "tree-new")
	if err != nil {
		t.Fatalf("rename directory with subtree: %v", err)
	}
	if m != moved {
		t.Fatal("directory rename must move the same dentry object")
	}

	if got := ptLookup(t, c, dstParent, "tree-new"); got != moved {
		t.Fatal("moved directory not visible at destination key")
	}
	for path, want := range map[string]*dcache.Dentry{
		"/dst/tree-new/child":   child,
		"/dst/tree-new/grand":   grand,
		"/dst/tree-new/grand/g": grandChild,
		"/dst/tree-new/nope":    neg,
	} {
		got, ok := c.LookupPath(path)
		if !ok || got != want {
			t.Fatalf("subtree path %s: ok=%v got=%p want=%p", path, ok, got, want)
		}
	}
	for _, path := range []string{"/src/tree", "/src/tree/child", "/src/tree/grand/g"} {
		if _, ok := c.LookupPath(path); ok {
			t.Fatalf("old path %s must be gone after subtree rename", path)
		}
	}
	if child.Parent() != moved || grand.Parent() != moved || grandChild.Parent() != grand {
		t.Fatal("descendant parent pointers must remain attached to their immediate parents")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate after subtree rename: %v", err)
	}
}

// TestPT_CrossCacheGuard ensures dentries from one Cache cannot be passed to
// another Cache's rename/create/invalidation entry points.
func TestPT_CrossCacheGuard(t *testing.T) {
	c1 := dcache.New()
	c2 := dcache.New()
	r1 := c1.Root()
	r2 := c2.Root()

	if _, err := c1.Rename(r2, "a", r1, "b"); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("cross-cache Rename must be EINVAL, got %v", err)
	}
	if _, err := c1.Create(r2, "x", 1, dcache.TypeFile, 1); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("cross-cache Create must be EINVAL, got %v", err)
	}
	if _, err := c1.CacheNegative(r2, "x"); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("cross-cache CacheNegative must be EINVAL, got %v", err)
	}
	if err := c1.InvalidateSubtree(r2); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("cross-cache InvalidateSubtree must be EINVAL, got %v", err)
	}
	if err := c1.Unlink(r2, "x"); !errors.Is(err, dcache.ErrEINVAL) {
		t.Fatalf("cross-cache Unlink must be EINVAL, got %v", err)
	}
	_ = r1
}

// TestPT_PathWrappersAndEvictableCount exercises the path-based convenience
// wrappers and the evictable-count inspection.
func TestPT_PathWrappersAndEvictableCount(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	dir := ptMustDir(t, c, root, "d", 1)
	if got, ok := c.Peek(root, "d"); !ok || got != dir {
		t.Fatal("dir setup identity mismatch")
	}

	if _, err := c.CacheNegativePath("/d/neg"); err != nil {
		t.Fatalf("CacheNegativePath: %v", err)
	}
	if n := c.EvictableCount(); n != 1 {
		t.Fatalf("EvictableCount = %d, want 1 (only the negative leaf; d is non-leaf)", n)
	}
	if err := c.UnlinkPath("/d/missing"); !errors.Is(err, dcache.ErrENOENT) {
		t.Fatalf("UnlinkPath missing must be ENOENT, got %v", err)
	}
	if _, err := c.CreatePath("/d/f", 2, dcache.TypeFile, 1); err != nil {
		t.Fatalf("CreatePath: %v", err)
	}
	if err := c.UnlinkPath("/d/f"); err != nil {
		t.Fatalf("UnlinkPath existing file: %v", err)
	}
	// d now carries only a negative child, so Rmdir succeeds and drops it.
	if err := c.RmdirPath("/d"); err != nil {
		t.Fatalf("RmdirPath with only negative children: %v", err)
	}
	if _, ok := c.LookupPath("/d"); ok {
		t.Fatal("/d must be removed by RmdirPath")
	}

	ptMustDir(t, c, root, "x", 3)
	ptMustFile(t, c, root, "y", 4, 1)
	moved, err := c.RenamePath("/y", "/x/y-moved")
	if err != nil {
		t.Fatalf("RenamePath success: %v", err)
	}
	if moved.InodeID() != 4 {
		t.Fatalf("RenamePath returned wrong inode %d", moved.InodeID())
	}
	if got, ok := c.LookupPath("/x/y-moved"); !ok || got != moved {
		t.Fatal("RenamePath destination not visible")
	}
	if _, ok := c.LookupPath("/y"); ok {
		t.Fatal("RenamePath source must be gone")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}
