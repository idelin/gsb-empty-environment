package posixlock_test

import (
	"context"
	"errors"
	"fmt"
	"math"
	"math/rand"
	"sort"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-7ef2066cff/posixlock"
)

type failureCollector struct {
	mu   sync.Mutex
	errs []error
}

func (c *failureCollector) add(err error) {
	if err == nil {
		return
	}
	c.mu.Lock()
	c.errs = append(c.errs, err)
	c.mu.Unlock()
}

func (c *failureCollector) list() []error {
	c.mu.Lock()
	defer c.mu.Unlock()
	return append([]error(nil), c.errs...)
}

func inclusiveEnd(info posixlock.LockInfo) (uint64, bool) {
	if info.Len == 0 {
		return math.MaxUint64, true
	}
	return info.Start + info.Len - 1, false
}

func lockInfosOverlap(a, b posixlock.LockInfo) bool {
	aEnd, _ := inclusiveEnd(a)
	bEnd, _ := inclusiveEnd(b)
	return a.Start <= bEnd && b.Start <= aEnd
}

func validateSnapshot(f *posixlock.FileLocker) error {
	infos := f.Snapshot()
	byOwner := make(map[posixlock.Owner][]posixlock.LockInfo)
	for _, info := range infos {
		byOwner[info.PID] = append(byOwner[info.PID], info)
	}

	for owner, segments := range byOwner {
		sort.Slice(segments, func(i, j int) bool { return segments[i].Start < segments[j].Start })
		for index, current := range segments {
			end, _ := inclusiveEnd(current)
			if current.Len != 0 && end < current.Start {
				return fmt.Errorf("owner %d has invalid interval %+v", owner, current)
			}
			if index == 0 {
				continue
			}
			previous := segments[index-1]
			previousEnd, previousUnbounded := inclusiveEnd(previous)
			if current.Start <= previousEnd {
				return fmt.Errorf("owner %d has overlapping segments %+v and %+v", owner, previous, current)
			}
			if current.Type == previous.Type &&
				!previousUnbounded && previousEnd < math.MaxUint64 &&
				current.Start == previousEnd+1 {
				return fmt.Errorf("owner %d has adjacent same-type segments not merged: %+v and %+v", owner, previous, current)
			}
		}
	}

	for i := 0; i < len(infos); i++ {
		for j := i + 1; j < len(infos); j++ {
			a := infos[i]
			b := infos[j]
			if a.PID == b.PID || !lockInfosOverlap(a, b) {
				continue
			}
			if a.Type == posixlock.F_WRLCK || b.Type == posixlock.F_WRLCK {
				return fmt.Errorf("conflicting granted locks %+v and %+v", a, b)
			}
		}
	}
	return nil
}

func startSnapshotChecker(f *posixlock.FileLocker, failures *failureCollector) (chan struct{}, *sync.WaitGroup) {
	stop := make(chan struct{})
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		ticker := time.NewTicker(5 * time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-ticker.C:
				if err := validateSnapshot(f); err != nil {
					failures.add(err)
				}
			case <-stop:
				return
			}
		}
	}()
	return stop, &wg
}

func TestRaceQueueWakeStressWithoutFalseDeadlock(t *testing.T) {
	const regions = 8
	const holderIterations = 12
	const waiterCount = 12
	const waiterIterations = 25

	f := posixlock.NewFileLocker()
	failures := &failureCollector{}
	deadlocks := atomic.Int64{}
	stopChecker, checkerWG := startSnapshotChecker(f, failures)

	var workers sync.WaitGroup
	for region := 0; region < regions; region++ {
		base := uint64(region) * 1000
		pid := posixlock.Owner(100 + region)
		workers.Add(1)
		go func() {
			defer workers.Done()
			rng := rand.New(rand.NewSource(int64(1000 + region)))
			for iteration := 0; iteration < holderIterations; iteration++ {
				ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
				err := f.SetLKW(ctx, flockRange(pid, posixlock.F_WRLCK, base, base+99))
				cancel()
				if err != nil {
					failures.add(fmt.Errorf("holder %d iteration %d: %w", pid, iteration, err))
					return
				}
				time.Sleep(time.Duration(rng.Intn(200)) * time.Microsecond)
				if err := f.SetLK(flockRange(pid, posixlock.F_UNLCK, base, base+99)); err != nil {
					failures.add(fmt.Errorf("holder %d unlock: %w", pid, err))
					return
				}
			}
		}()
	}

	for worker := 0; worker < waiterCount; worker++ {
		pid := posixlock.Owner(200 + worker)
		workers.Add(1)
		go func() {
			defer workers.Done()
			rng := rand.New(rand.NewSource(int64(2000 + worker)))
			for iteration := 0; iteration < waiterIterations; iteration++ {
				region := rng.Intn(regions)
				base := uint64(region) * 1000
				ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
				err := f.SetLKW(ctx, flockRange(pid, posixlock.F_WRLCK, base, base+99))
				cancel()
				if err != nil {
					if errors.Is(err, posixlock.EDEADLK) {
						deadlocks.Add(1)
						failures.add(fmt.Errorf("waiter %d unexpected EDEADLK", pid))
					} else {
						failures.add(fmt.Errorf("waiter %d iteration %d: %w", pid, iteration, err))
					}
					return
				}
				time.Sleep(time.Duration(rng.Intn(100)) * time.Microsecond)
				if err := f.SetLK(flockRange(pid, posixlock.F_UNLCK, base, base+99)); err != nil {
					failures.add(fmt.Errorf("waiter %d unlock: %w", pid, err))
					return
				}
			}
		}()
	}

	workers.Wait()
	close(stopChecker)
	checkerWG.Wait()

	if err := validateSnapshot(f); err != nil {
		t.Fatalf("final invariant check: %v", err)
	}
	if collected := failures.list(); len(collected) != 0 {
		t.Fatalf("queue stress failures (%d): first=%v", len(collected), collected[0])
	}
	if count := deadlocks.Load(); count != 0 {
		t.Fatalf("observed %d false EDEADLK responses", count)
	}
	if residual := f.Snapshot(); len(residual) != 0 {
		t.Fatalf("residual locked intervals after stress: %+v", residual)
	}
}

func TestRaceDowngradeWakeStressWithoutFalseDeadlock(t *testing.T) {
	const regions = 4
	const holderIterations = 30
	const readerCount = 8
	const readerIterations = 40

	f := posixlock.NewFileLocker()
	failures := &failureCollector{}
	deadlocks := atomic.Int64{}
	stopChecker, checkerWG := startSnapshotChecker(f, failures)

	var workers sync.WaitGroup
	for region := 0; region < regions; region++ {
		base := uint64(region) * 1000
		pid := posixlock.Owner(100 + region)
		workers.Add(1)
		go func() {
			defer workers.Done()
			rng := rand.New(rand.NewSource(int64(4000 + region)))
			for iteration := 0; iteration < holderIterations; iteration++ {
				ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
				err := f.SetLKW(ctx, flockRange(pid, posixlock.F_WRLCK, base, base+99))
				cancel()
				if err != nil {
					failures.add(fmt.Errorf("writer holder %d iteration %d: %w", pid, iteration, err))
					return
				}
				time.Sleep(time.Duration(rng.Intn(100)) * time.Microsecond)

				if err := f.SetLK(flockRange(pid, posixlock.F_RDLCK, base, base+99)); err != nil {
					failures.add(fmt.Errorf("writer downgrade %d: %w", pid, err))
					return
				}
				time.Sleep(time.Duration(rng.Intn(100)) * time.Microsecond)

				if err := f.SetLK(flockRange(pid, posixlock.F_UNLCK, base, base+99)); err != nil {
					failures.add(fmt.Errorf("writer release %d: %w", pid, err))
					return
				}
			}
		}()
	}

	for worker := 0; worker < readerCount; worker++ {
		pid := posixlock.Owner(200 + worker)
		workers.Add(1)
		go func() {
			defer workers.Done()
			rng := rand.New(rand.NewSource(int64(5000 + worker)))
			for iteration := 0; iteration < readerIterations; iteration++ {
				region := rng.Intn(regions)
				base := uint64(region) * 1000
				ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
				err := f.SetLKW(ctx, flockRange(pid, posixlock.F_RDLCK, base, base+99))
				cancel()
				if err != nil {
					if errors.Is(err, posixlock.EDEADLK) {
						deadlocks.Add(1)
						failures.add(fmt.Errorf("reader %d unexpected EDEADLK", pid))
					} else {
						failures.add(fmt.Errorf("reader %d iteration %d: %w", pid, iteration, err))
					}
					return
				}
				time.Sleep(time.Duration(rng.Intn(100)) * time.Microsecond)
				if err := f.SetLK(flockRange(pid, posixlock.F_UNLCK, base, base+99)); err != nil {
					failures.add(fmt.Errorf("reader release %d: %w", pid, err))
					return
				}
			}
		}()
	}

	workers.Wait()
	close(stopChecker)
	checkerWG.Wait()

	if err := validateSnapshot(f); err != nil {
		t.Fatalf("final downgrade invariant check: %v", err)
	}
	if collected := failures.list(); len(collected) != 0 {
		t.Fatalf("downgrade stress failures (%d): first=%v", len(collected), collected[0])
	}
	if count := deadlocks.Load(); count != 0 {
		t.Fatalf("observed %d false EDEADLK responses during downgrade stress", count)
	}
	if residual := f.Snapshot(); len(residual) != 0 {
		t.Fatalf("residual intervals after downgrade stress: %+v", residual)
	}
}

func TestRaceRandomOverlapInvariantsStress(t *testing.T) {
	const workerCount = 8
	const iterations = 35

	f := posixlock.NewFileLocker()
	failures := &failureCollector{}
	deadlocks := atomic.Int64{}
	stopChecker, checkerWG := startSnapshotChecker(f, failures)

	var workers sync.WaitGroup
	for worker := 0; worker < workerCount; worker++ {
		pid := posixlock.Owner(1 + worker)
		workers.Add(1)
		go func() {
			defer workers.Done()
			rng := rand.New(rand.NewSource(int64(3000 + worker)))
			for iteration := 0; iteration < iterations; iteration++ {
				start := uint64(rng.Intn(128))
				end := start + uint64(rng.Intn(48))
				lockType := posixlock.F_RDLCK
				if rng.Intn(2) == 0 {
					lockType = posixlock.F_WRLCK
				}

				ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
				err := f.SetLKW(ctx, flockRange(pid, lockType, start, end))
				cancel()
				if err != nil {
					if errors.Is(err, posixlock.EDEADLK) {
						deadlocks.Add(1)
						continue
					}
					failures.add(fmt.Errorf("worker %d iteration %d: %w", pid, iteration, err))
					return
				}

				if rng.Intn(3) == 0 {
					query := flockRange(posixlock.Owner(999), posixlock.F_RDLCK, start, end)
					if queryErr := f.GetLK(&query); queryErr != nil {
						failures.add(fmt.Errorf("worker %d GetLK: %w", pid, queryErr))
					}
				}
				time.Sleep(time.Duration(rng.Intn(150)) * time.Microsecond)
				if err := f.SetLK(flockRange(pid, posixlock.F_UNLCK, start, end)); err != nil {
					failures.add(fmt.Errorf("worker %d unlock [%d,%d]: %w", pid, start, end, err))
					return
				}
			}
		}()
	}

	workers.Wait()
	close(stopChecker)
	checkerWG.Wait()

	if err := validateSnapshot(f); err != nil {
		t.Fatalf("final overlap invariant check: %v", err)
	}
	if collected := failures.list(); len(collected) != 0 {
		t.Fatalf("overlap stress failures (%d): first=%v", len(collected), collected[0])
	}
	if residual := f.Snapshot(); len(residual) != 0 {
		t.Fatalf("residual intervals after overlap stress: %+v", residual)
	}
	t.Logf("random overlap stress observed %d expected EDEADLK responses", deadlocks.Load())
}

func TestRaceRepeatedThreePartyDeadlockCycles(t *testing.T) {
	for iteration := 0; iteration < 20; iteration++ {
		f := posixlock.NewFileLocker()
		mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 9)
		mustSetRange(t, f, 2, posixlock.F_WRLCK, 20, 29)
		mustSetRange(t, f, 3, posixlock.F_WRLCK, 40, 49)

		ch1 := asyncSetLKW(f, flockRange(1, posixlock.F_WRLCK, 20, 29))
		waitForWaiterCount(t, f, 1)
		ch2 := asyncSetLKW(f, flockRange(2, posixlock.F_WRLCK, 40, 49))
		waitForWaiterCount(t, f, 2)

		ctx, cancel := context.WithTimeout(context.Background(), time.Second)
		err := f.SetLKW(ctx, flockRange(3, posixlock.F_WRLCK, 0, 9))
		cancel()
		if !errors.Is(err, posixlock.EDEADLK) {
			t.Fatalf("iteration %d: err=%v want EDEADLK", iteration, err)
		}

		mustUnlockRange(t, f, 2, 20, 29)
		if err := waitAsync(t, ch1); err != nil {
			t.Fatalf("iteration %d ch1: %v", iteration, err)
		}
		mustUnlockRange(t, f, 3, 40, 49)
		if err := waitAsync(t, ch2); err != nil {
			t.Fatalf("iteration %d ch2: %v", iteration, err)
		}

		mustUnlockRange(t, f, 1, 0, 9)
		mustUnlockRange(t, f, 1, 20, 29)
		mustUnlockRange(t, f, 2, 40, 49)
	}
}
