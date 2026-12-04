package dcache_test

import (
	"errors"
	"fmt"
	"math/rand"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-8ba287b475/dcache"
)

// ptWait fails the test if wg does not complete within timeout; this turns a
// lock-order deadlock into a clear, bounded failure instead of waiting for the
// global go test timeout.
func ptWait(t *testing.T, wg *sync.WaitGroup, timeout time.Duration, what string) {
	t.Helper()
	done := make(chan struct{})
	go func() {
		wg.Wait()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(timeout):
		t.Fatalf("%s did not finish within %s: suspected lock deadlock", what, timeout)
	}
}

// ptAssertRenameOK records unexpected rename failures. Allowed errors are
// caller-side races (a concurrent worker already moved the source).
func ptAssertRenameOK(t *testing.T, err error, ctx string) {
	t.Helper()
	if err != nil && !errors.Is(err, dcache.ErrENOENT) {
		t.Errorf("%s: unexpected rename error: %v", ctx, err)
	}
}

// TestPT_ConcurrentCrossRenameStress fans out cross-directory renames over
// several parent pairs while other workers hammer the ancestor-cycle guard.
// The run must finish (no deadlock) and the final tree must pass Validate
// (acyclic index/tree/LRU invariants).
func TestPT_ConcurrentCrossRenameStress(t *testing.T) {
	c := dcache.New(dcache.WithNegativeTTL(time.Hour))
	root := c.Root()

	a := ptMustDir(t, c, root, "A", 1)
	b := ptMustDir(t, c, root, "B", 2)
	cc := ptMustDir(t, c, root, "C", 3)

	// Ancestor-trap subtree, including a trap directory inside A so the
	// cycle-guard workers contend for the same heavily used A lock.
	top := ptMustDir(t, c, root, "top", 10)
	sub := ptMustDir(t, c, top, "sub", 11)
	deep := ptMustDir(t, c, sub, "deep", 12)
	ptMustFile(t, c, deep, "leaf", 13, 1)
	trap := ptMustDir(t, c, a, "trap", 20)

	pairs := [][2]*dcache.Dentry{{a, b}, {b, cc}, {a, cc}}

	var wg sync.WaitGroup

	// Group 1: each worker owns a unique name and strictly alternates the
	// same key across one parent pair. Every call must succeed; this is the
	// deterministic lock-ordering workload.
	const shuffleWorkers = 6
	for w := 0; w < shuffleWorkers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(1000 + w)))
			pair := pairs[w%len(pairs)]
			name := fmt.Sprintf("w%d", w)
			ptMustFile(t, c, pair[0], name, uint64(100+w), 1)
			iters := 300 + rng.Intn(120)
			for i := 0; i < iters; i++ {
				var src, dst *dcache.Dentry
				if i%2 == 0 {
					src, dst = pair[0], pair[1]
				} else {
					src, dst = pair[1], pair[0]
				}
				_, err := c.Rename(src, name, dst, name)
				if err != nil {
					t.Errorf("shuffle worker %d iter %d: %v", w, i, err)
					return
				}
			}
		}(w)
	}

	// Group 2: shared names that exist in both A and B; seed before launch so
	// the overwrite path is genuinely exercised. Concurrent arbitrary cross
	// renames then exercise atomic overwrite and ENOENT races.
	const sharedWorkers = 4
	for i := 0; i < 3; i++ {
		ptMustFile(t, c, a, fmt.Sprintf("s%d", i), uint64(300+i), 1)
		ptMustFile(t, c, b, fmt.Sprintf("s%d", i), uint64(400+i), 1)
	}
	for w := 0; w < sharedWorkers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(2000 + w)))
			for i := 0; i < 250; i++ {
				name := fmt.Sprintf("s%d", rng.Intn(3))
				var src, dst *dcache.Dentry
				if rng.Intn(2) == 0 {
					src, dst = a, b
				} else {
					src, dst = b, a
				}
				_, err := c.Rename(src, name, dst, name)
				ptAssertRenameOK(t, err, fmt.Sprintf("shared worker %d iter %d", w, i))
			}
		}(w)
	}

	// Group 3: concurrent ancestor traps. Every attempt must be rejected with
	// EINVAL and must never mutate the tree.
	const trapWorkers = 4
	for w := 0; w < trapWorkers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			for i := 0; i < 150; i++ {
				var err error
				switch (w + i) % 5 {
				case 0:
					_, err = c.Rename(top, "sub", sub, "moved")
				case 1:
					_, err = c.Rename(root, "top", sub, "inside")
				case 2:
					_, err = c.Rename(sub, "deep", deep, "x")
				case 3:
					_, err = c.Rename(a, "trap", trap, "deep")
				default:
					_, err = c.RenamePath("/top/sub", "/top/sub/deep/relocated")
				}
				if !errors.Is(err, dcache.ErrEINVAL) {
					t.Errorf("trap worker %d iter %d: want EINVAL, got %v", w, i, err)
					return
				}
			}
		}(w)
	}

	ptWait(t, &wg, 60*time.Second, "concurrent cross-rename stress")

	if err := c.Validate(); err != nil {
		t.Fatalf("tree invariants after stress: %v", err)
	}
	// The trap subtree must be untouched.
	if got := ptLookup(t, c, deep, "leaf"); got.InodeID() != 13 {
		t.Fatal("ancestor-trap leaf mutated during stress")
	}
	if got := ptLookup(t, c, a, "trap"); got != trap {
		t.Fatal("A/trap pointer changed despite rejected cycle renames")
	}
	if _, ok := c.LookupPath("/top/sub/deep/relocated"); ok {
		t.Fatal("cycle rename created a forbidden destination")
	}
}

// TestPT_ConcurrentLockOrderOpposite creates the classic lock-order inversion
// pattern: workers move the same pair of directories in opposite argument
// directions behind a start barrier. A non-ordered dual-lock implementation
// deadlocks here; the global id-ordered acquisition must not.
func TestPT_ConcurrentLockOrderOpposite(t *testing.T) {
	c := dcache.New()
	root := c.Root()
	dirA := ptMustDir(t, c, root, "A", 1)
	dirB := ptMustDir(t, c, root, "B", 2)

	start := make(chan struct{})
	var wg sync.WaitGroup

	runPair := func(name string, initial *dcache.Dentry, workers, iters int) {
		counterpart := dirB
		if initial == dirB {
			counterpart = dirA
		}
		for w := 0; w < workers; w++ {
			wg.Add(1)
			go func(w int) {
				defer wg.Done()
				<-start
				entryName := fmt.Sprintf("%s%d", name, w)
				// Strict alternation relative to the seeded parent keeps the
				// source key present on every iteration.
				for i := 0; i < iters; i++ {
					var srcParent, dstParent *dcache.Dentry
					if i%2 == 0 {
						srcParent, dstParent = initial, counterpart
					} else {
						srcParent, dstParent = counterpart, initial
					}
					if _, err := c.Rename(srcParent, entryName, dstParent, entryName); err != nil {
						t.Errorf("opposite-order worker %s%d iter %d: %v", name, w, i, err)
						return
					}
				}
			}(w)
		}
	}

	// Names starting in A and names starting in B run simultaneously; their
	// naive lock acquisition orders are inverted relative to each other.
	runPair("ax", dirA, 4, 400)
	runPair("bx", dirB, 4, 400)

	// Seed the entries the workers expect.
	for w := 0; w < 4; w++ {
		ptMustFile(t, c, dirA, fmt.Sprintf("ax%d", w), uint64(500+w), 1)
		ptMustFile(t, c, dirB, fmt.Sprintf("bx%d", w), uint64(600+w), 1)
	}

	close(start)
	ptWait(t, &wg, 20*time.Second, "opposite lock-order rename storm")

	if err := c.Validate(); err != nil {
		t.Fatalf("Validate after lock-order storm: %v", err)
	}
}

// TestPT_ConcurrentNegativePromotion hammers the same negative key with
// promotions and negative fills; the key must always converge to a consistent
// positive dentry and the cache must stay valid.
func TestPT_ConcurrentNegativePromotion(t *testing.T) {
	c := dcache.New(dcache.WithNegativeTTL(time.Hour))
	root := c.Root()
	neg := ptMustNegative(t, c, root, "same")

	var wg sync.WaitGroup
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			for i := 0; i < 200; i++ {
				switch (g + i) % 3 {
				case 0:
					if _, err := c.Create(root, "same", 4242, dcache.TypeFile, uint64(i)); err != nil {
						t.Errorf("concurrent Create: %v", err)
						return
					}
				case 1:
					if _, err := c.CacheNegative(root, "same"); err != nil {
						t.Errorf("concurrent CacheNegative: %v", err)
						return
					}
				default:
					_, _ = c.Lookup(root, "same")
				}
			}
		}(g)
	}
	ptWait(t, &wg, 30*time.Second, "concurrent negative promotion")

	got, ok := c.Lookup(root, "same")
	if !ok || got.IsNegative() || got.InodeID() != 4242 {
		t.Fatalf("final key must be positive inode 4242, ok=%v got=%+v", ok, got)
	}
	if got != neg {
		// Promotion preserves pointer; later CacheNegative/Create converge in
		// place for the same key, so identity must remain stable.
		t.Fatal("same-key dentry identity must remain stable under concurrent promotion")
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

// TestPT_ConcurrentMixedWorkload runs renames, creates, unlinks, LRU eviction
// and subtree invalidation at the same time. It is primarily a race/deadlock
// smoke test; every error from deliberately racing operations is tolerated.
func TestPT_ConcurrentMixedWorkload(t *testing.T) {
	c := dcache.New(dcache.WithNegativeTTL(time.Hour))
	root := c.Root()
	dirs := make([]*dcache.Dentry, 4)
	for i := range dirs {
		dirs[i] = ptMustDir(t, c, root, fmt.Sprintf("d%d", i), uint64(700+i))
	}
	// Pin the long-lived parent directories so LRU cascade reclamation cannot
	// remove them while workers hold parent handles; leaf churn remains
	// evictable and races are tolerated by the workload.
	for _, d := range dirs {
		d.Ref()
	}

	var wg sync.WaitGroup

	// Per-directory slot renames plus ephemeral create/unlink churn.
	for w := 0; w < 3; w++ {
		parent := dirs[w]
		ptMustFile(t, c, parent, "slotA", uint64(800+w), 1)
		wg.Add(1)
		go func(w int, parent *dcache.Dentry) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(3000 + w)))
			for i := 0; i < 120; i++ {
				if i%2 == 0 {
					_, _ = c.Rename(parent, "slotA", parent, "slotB")
				} else {
					_, _ = c.Rename(parent, "slotB", parent, "slotA")
				}
				name := fmt.Sprintf("tmp-%d-%d", w, i)
				if f, err := c.Create(parent, name, uint64(9000+w*1000+i), dcache.TypeFile, 1); err == nil {
					_ = f
					_ = c.Unlink(parent, name)
				}
				if rng.Intn(2) == 0 {
					_, _ = c.CacheNegative(parent, fmt.Sprintf("neg-%d", rng.Intn(5)))
				}
				_, _ = c.Lookup(parent, "slotA")
				_, _ = c.Lookup(parent, "slotB")
			}
		}(w, parent)
	}

	// Cross-directory shufflers on d0 <-> d1 with worker-private names.
	for w := 0; w < 2; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			name := fmt.Sprintf("cross%d", w)
			ptMustFile(t, c, dirs[0], name, uint64(1100+w), 1)
			for i := 0; i < 150; i++ {
				if i%2 == 0 {
					_, _ = c.Rename(dirs[0], name, dirs[1], name)
				} else {
					_, _ = c.Rename(dirs[1], name, dirs[0], name)
				}
			}
		}(w)
	}

	// LRU reclaimer.
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 300; i++ {
			c.Evict(1)
			if i%10 == 0 {
				c.SweepExpired()
			}
		}
	}()

	// Lease-revocation invalidator that also re-creates its target.
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 60; i++ {
			if i%2 == 0 {
				_ = c.InvalidatePath("/d3")
			} else {
				if d, err := c.CreatePath("/d3", uint64(1200+i), dcache.TypeDir, 1); err == nil {
					_, _ = c.Create(d, "k", uint64(1300+i), dcache.TypeFile, 1)
				}
			}
		}
	}()

	ptWait(t, &wg, 45*time.Second, "mixed workload")

	for _, d := range dirs {
		d.Unref()
	}
	if err := c.Validate(); err != nil {
		t.Fatalf("Validate after mixed workload: %v", err)
	}
	_ = c.Stats()
}
