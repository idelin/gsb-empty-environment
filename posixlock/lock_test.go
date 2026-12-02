package posixlock_test

import (
	"context"
	"errors"
	"reflect"
	"sort"
	"syscall"
	"testing"
	"time"

	"prescreen.local/ps-7ef2066cff/posixlock"
)

func flockRange(pid posixlock.Owner, typ posixlock.LockType, start, end uint64) posixlock.Flock {
	return posixlock.Flock{
		Type:  typ,
		Start: start,
		Len:   end - start + 1,
		PID:   pid,
	}
}

func mustSetRange(t *testing.T, f *posixlock.FileLocker, pid posixlock.Owner, typ posixlock.LockType, start, end uint64) {
	t.Helper()
	if err := f.SetLK(flockRange(pid, typ, start, end)); err != nil {
		t.Fatalf("SetLK(%d,%d-%d,%v) failed: %v", pid, start, end, typ, err)
	}
}

func mustUnlockRange(t *testing.T, f *posixlock.FileLocker, pid posixlock.Owner, start, end uint64) {
	t.Helper()
	if err := f.SetLK(flockRange(pid, posixlock.F_UNLCK, start, end)); err != nil {
		t.Fatalf("Unlock(%d,%d-%d) failed: %v", pid, start, end, err)
	}
}

func segmentsFor(t *testing.T, f *posixlock.FileLocker, pid posixlock.Owner) []posixlock.LockInfo {
	t.Helper()
	var result []posixlock.LockInfo
	for _, info := range f.Snapshot() {
		if info.PID == pid {
			result = append(result, info)
		}
	}
	sort.Slice(result, func(i, j int) bool { return result[i].Start < result[j].Start })
	return result
}

func assertSegments(t *testing.T, f *posixlock.FileLocker, pid posixlock.Owner, want []posixlock.LockInfo) {
	t.Helper()
	got := segmentsFor(t, f, pid)
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("segments for owner %d mismatch\ngot:  %+v\nwant: %+v", pid, got, want)
	}
}

func waitForWaiterCount(t *testing.T, f *posixlock.FileLocker, want int) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if f.WaiterCount() == want {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("waiter count = %d, want %d", f.WaiterCount(), want)
}

func asyncSetLKW(f *posixlock.FileLocker, lk posixlock.Flock) <-chan error {
	ch := make(chan error, 1)
	go func() {
		ch <- f.SetLKW(context.Background(), lk)
	}()
	return ch
}

func waitAsync(t *testing.T, ch <-chan error) error {
	t.Helper()
	select {
	case err := <-ch:
		return err
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for blocking lock")
		return nil
	}
}

func TestPOSIXConstantsAndInvalidRange(t *testing.T) {
	if posixlock.F_RDLCK != 0 || posixlock.F_WRLCK != 1 || posixlock.F_UNLCK != 2 {
		t.Fatal("lock type constants do not match POSIX/Linux values")
	}
	if posixlock.F_GETLK != 5 || posixlock.F_SETLK != 6 || posixlock.F_SETLKW != 7 {
		t.Fatal("fcntl command constants do not match Linux values")
	}
	if !errors.Is(posixlock.EDEADLK, syscall.EDEADLK) {
		t.Fatal("EDEADLK is not the platform errno")
	}

	f := posixlock.NewFileLocker()
	err := f.SetLK(posixlock.Flock{Type: posixlock.F_WRLCK, PID: 1, Start: 1<<64 - 1, Len: 2})
	if !errors.Is(err, posixlock.EINVAL) {
		t.Fatalf("overflow range error = %v, want EINVAL", err)
	}

	if err := f.SetLK(posixlock.Flock{Type: posixlock.F_WRLCK, PID: 1, Start: 10, Len: 0}); err != nil {
		t.Fatalf("unbounded lock failed: %v", err)
	}
	assertSegments(t, f, 1, []posixlock.LockInfo{
		{PID: 1, Type: posixlock.F_WRLCK, Start: 10, Len: 0},
	})
}

func TestSameOwnerSplitUpgradeDowngradeAndMerge(t *testing.T) {
	f := posixlock.NewFileLocker()
	const pid posixlock.Owner = 1

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 0, 100)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 101},
	})

	mustSetRange(t, f, pid, posixlock.F_RDLCK, 30, 70)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 30},
		{PID: pid, Type: posixlock.F_RDLCK, Start: 30, Len: 41},
		{PID: pid, Type: posixlock.F_WRLCK, Start: 71, Len: 30},
	})

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 30, 70)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 101},
	})

	mustUnlockRange(t, f, pid, 40, 60)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 40},
		{PID: pid, Type: posixlock.F_WRLCK, Start: 61, Len: 40},
	})

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 40, 60)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 101},
	})

	if err := f.Unlock(pid, 0, 0); err != nil {
		t.Fatalf("unbounded unlock failed: %v", err)
	}
	assertSegments(t, f, pid, nil)

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 0, 10)
	mustSetRange(t, f, pid, posixlock.F_WRLCK, 11, 20)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 21},
	})

	mustSetRange(t, f, pid, posixlock.F_RDLCK, 21, 30)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 21},
		{PID: pid, Type: posixlock.F_RDLCK, Start: 21, Len: 10},
	})

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 21, 30)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 0, Len: 31},
	})

	if err := f.Unlock(pid, 0, 0); err != nil {
		t.Fatalf("unbounded unlock failed: %v", err)
	}

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 10, 10)
	if err := f.SetLK(posixlock.Flock{Type: posixlock.F_WRLCK, PID: pid, Start: 10, Len: 0}); err != nil {
		t.Fatalf("unbounded lock failed: %v", err)
	}
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 10, Len: 0},
	})

	mustSetRange(t, f, pid, posixlock.F_RDLCK, 20, 30)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 10, Len: 10},
		{PID: pid, Type: posixlock.F_RDLCK, Start: 20, Len: 11},
		{PID: pid, Type: posixlock.F_WRLCK, Start: 31, Len: 0},
	})

	mustSetRange(t, f, pid, posixlock.F_WRLCK, 20, 30)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 10, Len: 0},
	})

	mustUnlockRange(t, f, pid, 20, 30)
	assertSegments(t, f, pid, []posixlock.LockInfo{
		{PID: pid, Type: posixlock.F_WRLCK, Start: 10, Len: 10},
		{PID: pid, Type: posixlock.F_WRLCK, Start: 31, Len: 0},
	})

	if err := f.Unlock(pid, 10, 0); err != nil {
		t.Fatalf("unbounded prefix unlock failed: %v", err)
	}
	assertSegments(t, f, pid, nil)
}

func TestGetLKReturnsFirstConflictingLock(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 100, 200)
	mustSetRange(t, f, 2, posixlock.F_WRLCK, 0, 10)
	mustSetRange(t, f, 4, posixlock.F_RDLCK, 30, 40)

	query := flockRange(3, posixlock.F_RDLCK, 0, 200)
	if err := f.GetLK(&query); err != nil {
		t.Fatalf("GetLK failed: %v", err)
	}
	want := posixlock.Flock{Type: posixlock.F_WRLCK, Start: 0, Len: 11, PID: 2}
	if !reflect.DeepEqual(query, want) {
		t.Fatalf("first broad conflict = %+v, want %+v", query, want)
	}

	query = flockRange(3, posixlock.F_RDLCK, 50, 100)
	if err := f.GetLK(&query); err != nil {
		t.Fatalf("GetLK failed: %v", err)
	}
	want = posixlock.Flock{Type: posixlock.F_WRLCK, Start: 100, Len: 101, PID: 1}
	if !reflect.DeepEqual(query, want) {
		t.Fatalf("endpoint conflict = %+v, want %+v", query, want)
	}

	query = flockRange(3, posixlock.F_RDLCK, 35, 35)
	if err := f.GetLK(&query); err != nil {
		t.Fatalf("GetLK failed: %v", err)
	}
	if query.Type != posixlock.F_UNLCK {
		t.Fatalf("RD/RD overlap reported conflict: %+v", query)
	}

	query = flockRange(4, posixlock.F_RDLCK, 30, 40)
	if err := f.GetLK(&query); err != nil {
		t.Fatalf("GetLK own lock failed: %v", err)
	}
	if query.Type != posixlock.F_UNLCK {
		t.Fatalf("same-owner lock reported conflict: %+v", query)
	}

	query = flockRange(3, posixlock.F_WRLCK, 30, 40)
	if err := f.GetLK(&query); err != nil {
		t.Fatalf("GetLK write query failed: %v", err)
	}
	want = posixlock.Flock{Type: posixlock.F_RDLCK, Start: 30, Len: 11, PID: 4}
	if !reflect.DeepEqual(query, want) {
		t.Fatalf("write/read conflict = %+v, want %+v", query, want)
	}
}

func TestSetLKConflictReturnsEAGAIN(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 9)

	err := f.SetLK(flockRange(2, posixlock.F_RDLCK, 0, 9))
	if !errors.Is(err, posixlock.EAGAIN) {
		t.Fatalf("read conflict error = %v, want EAGAIN", err)
	}
	err = f.SetLK(flockRange(2, posixlock.F_WRLCK, 0, 9))
	if !errors.Is(err, posixlock.EAGAIN) {
		t.Fatalf("write conflict error = %v, want EAGAIN", err)
	}
	if err := f.SetLK(flockRange(2, posixlock.F_RDLCK, 10, 20)); err != nil {
		t.Fatalf("adjacent non-overlapping lock failed: %v", err)
	}
}

func TestWaitQueueOrderAndAllDisjointWaitersWake(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 100)

	ch2 := asyncSetLKW(f, flockRange(2, posixlock.F_WRLCK, 10, 20))
	waitForWaiterCount(t, f, 1)
	ch3 := asyncSetLKW(f, flockRange(3, posixlock.F_RDLCK, 30, 40))
	waitForWaiterCount(t, f, 2)
	ch4 := asyncSetLKW(f, flockRange(4, posixlock.F_WRLCK, 50, 60))
	waitForWaiterCount(t, f, 3)
	ch5 := asyncSetLKW(f, flockRange(5, posixlock.F_WRLCK, 0, 9))
	waitForWaiterCount(t, f, 4)

	queued := f.WaiterSnapshot()
	gotOwners := []posixlock.Owner{queued[0].PID, queued[1].PID, queued[2].PID, queued[3].PID}
	wantOwners := []posixlock.Owner{2, 3, 4, 5}
	if !reflect.DeepEqual(gotOwners, wantOwners) {
		t.Fatalf("queue order = %v, want %v", gotOwners, wantOwners)
	}

	mustUnlockRange(t, f, 1, 0, 100)
	for index, ch := range []<-chan error{ch2, ch3, ch4, ch5} {
		if err := waitAsync(t, ch); err != nil {
			t.Fatalf("waiter %d did not wake: %v", index+2, err)
		}
	}
	waitForWaiterCount(t, f, 0)

	assertSegments(t, f, 2, []posixlock.LockInfo{{PID: 2, Type: posixlock.F_WRLCK, Start: 10, Len: 11}})
	assertSegments(t, f, 3, []posixlock.LockInfo{{PID: 3, Type: posixlock.F_RDLCK, Start: 30, Len: 11}})
	assertSegments(t, f, 4, []posixlock.LockInfo{{PID: 4, Type: posixlock.F_WRLCK, Start: 50, Len: 11}})
	assertSegments(t, f, 5, []posixlock.LockInfo{{PID: 5, Type: posixlock.F_WRLCK, Start: 0, Len: 10}})

	for _, item := range []struct {
		pid        posixlock.Owner
		start, end uint64
	}{
		{2, 10, 20}, {3, 30, 40}, {4, 50, 60}, {5, 0, 9},
	} {
		mustUnlockRange(t, f, item.pid, item.start, item.end)
	}
	if len(f.Snapshot()) != 0 {
		t.Fatalf("residual locks after cleanup: %+v", f.Snapshot())
	}
}

func TestPumpWakesOnlyWaitersWithoutConflicts(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 100)

	ch2 := asyncSetLKW(f, flockRange(2, posixlock.F_WRLCK, 0, 10))
	waitForWaiterCount(t, f, 1)
	ch3 := asyncSetLKW(f, flockRange(3, posixlock.F_WRLCK, 0, 10))
	waitForWaiterCount(t, f, 2)
	ch4 := asyncSetLKW(f, flockRange(4, posixlock.F_RDLCK, 50, 60))
	waitForWaiterCount(t, f, 3)

	mustUnlockRange(t, f, 1, 0, 100)
	if err := waitAsync(t, ch2); err != nil {
		t.Fatalf("FIFO head waiter failed: %v", err)
	}
	if err := waitAsync(t, ch4); err != nil {
		t.Fatalf("non-conflicting later waiter failed: %v", err)
	}
	waitForWaiterCount(t, f, 1)

	queued := f.WaiterSnapshot()
	if len(queued) != 1 || queued[0].PID != 3 {
		t.Fatalf("remaining waiter = %+v, want owner 3", queued)
	}

	mustUnlockRange(t, f, 2, 0, 10)
	if err := waitAsync(t, ch3); err != nil {
		t.Fatalf("duplicate waiter did not wake after release: %v", err)
	}
	waitForWaiterCount(t, f, 0)

	mustUnlockRange(t, f, 3, 0, 10)
	mustUnlockRange(t, f, 4, 50, 60)
	if len(f.Snapshot()) != 0 {
		t.Fatalf("residual locks: %+v", f.Snapshot())
	}
}

func TestPartialDowngradeWakesCompatibleReadWaiters(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 100)

	broadReader := asyncSetLKW(f, flockRange(2, posixlock.F_RDLCK, 0, 100))
	waitForWaiterCount(t, f, 1)
	middleReader := asyncSetLKW(f, flockRange(3, posixlock.F_RDLCK, 40, 60))
	waitForWaiterCount(t, f, 2)

	mustSetRange(t, f, 1, posixlock.F_RDLCK, 30, 70)
	if err := waitAsync(t, middleReader); err != nil {
		t.Fatalf("read waiter inside downgraded segment did not wake: %v", err)
	}
	waitForWaiterCount(t, f, 1)

	queued := f.WaiterSnapshot()
	if len(queued) != 1 || queued[0].PID != 2 {
		t.Fatalf("broad reader should remain blocked on outer write pieces: %+v", queued)
	}

	mustSetRange(t, f, 1, posixlock.F_RDLCK, 0, 100)
	if err := waitAsync(t, broadReader); err != nil {
		t.Fatalf("broad reader did not wake after full downgrade: %v", err)
	}
	waitForWaiterCount(t, f, 0)

	assertSegments(t, f, 1, []posixlock.LockInfo{{PID: 1, Type: posixlock.F_RDLCK, Start: 0, Len: 101}})
	assertSegments(t, f, 2, []posixlock.LockInfo{{PID: 2, Type: posixlock.F_RDLCK, Start: 0, Len: 101}})
	assertSegments(t, f, 3, []posixlock.LockInfo{{PID: 3, Type: posixlock.F_RDLCK, Start: 40, Len: 21}})

	mustUnlockRange(t, f, 3, 40, 60)
	mustUnlockRange(t, f, 2, 0, 100)
	mustUnlockRange(t, f, 1, 0, 100)
	if len(f.Snapshot()) != 0 {
		t.Fatalf("residual locks after downgrade cleanup: %+v", f.Snapshot())
	}
}

func TestThreePartyCycleReturnsEDEADLKBeforeEnqueue(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 10)
	mustSetRange(t, f, 2, posixlock.F_WRLCK, 20, 30)
	mustSetRange(t, f, 3, posixlock.F_WRLCK, 40, 50)

	ch1 := asyncSetLKW(f, flockRange(1, posixlock.F_WRLCK, 20, 30))
	waitForWaiterCount(t, f, 1)
	ch2 := asyncSetLKW(f, flockRange(2, posixlock.F_WRLCK, 40, 50))
	waitForWaiterCount(t, f, 2)

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	err := f.SetLKW(ctx, flockRange(3, posixlock.F_WRLCK, 0, 10))
	if !errors.Is(err, posixlock.EDEADLK) {
		t.Fatalf("third cycle request error = %v, want EDEADLK", err)
	}
	if count := f.WaiterCount(); count != 2 {
		t.Fatalf("deadlocked request was enqueued; count=%d want 2", count)
	}

	mustUnlockRange(t, f, 2, 20, 30)
	if err := waitAsync(t, ch1); err != nil {
		t.Fatalf("cycle participant 1 wake failed: %v", err)
	}
	mustUnlockRange(t, f, 3, 40, 50)
	if err := waitAsync(t, ch2); err != nil {
		t.Fatalf("cycle participant 2 wake failed: %v", err)
	}
	waitForWaiterCount(t, f, 0)

	mustUnlockRange(t, f, 1, 0, 10)
	mustUnlockRange(t, f, 1, 20, 30)
	mustUnlockRange(t, f, 2, 40, 50)
	if len(f.Snapshot()) != 0 {
		t.Fatalf("residual locks after deadlock cleanup: %+v", f.Snapshot())
	}
}

func TestAcyclicWaitGraphIsNotFalseDeadlock(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 10)
	mustSetRange(t, f, 2, posixlock.F_WRLCK, 20, 30)
	mustSetRange(t, f, 5, posixlock.F_WRLCK, 40, 50)

	ch3 := asyncSetLKW(f, flockRange(3, posixlock.F_WRLCK, 0, 10))
	waitForWaiterCount(t, f, 1)
	ch4 := asyncSetLKW(f, flockRange(4, posixlock.F_WRLCK, 20, 30))
	waitForWaiterCount(t, f, 2)
	ch1 := asyncSetLKW(f, flockRange(1, posixlock.F_WRLCK, 20, 30))
	waitForWaiterCount(t, f, 3)

	mustUnlockRange(t, f, 1, 0, 10)
	if err := waitAsync(t, ch3); err != nil {
		t.Fatalf("owner 3 wake: %v", err)
	}

	mustUnlockRange(t, f, 2, 20, 30)
	if err := waitAsync(t, ch4); err != nil {
		t.Fatalf("owner 4 wake before duplicate: %v", err)
	}

	mustUnlockRange(t, f, 4, 20, 30)
	if err := waitAsync(t, ch1); err != nil {
		t.Fatalf("owner 1 wake after chain release: %v", err)
	}
	waitForWaiterCount(t, f, 0)

	mustUnlockRange(t, f, 3, 0, 10)
	mustUnlockRange(t, f, 4, 20, 30)
	mustUnlockRange(t, f, 1, 20, 30)
	mustUnlockRange(t, f, 5, 40, 50)
	if len(f.Snapshot()) != 0 {
		t.Fatalf("residual locks: %+v", f.Snapshot())
	}
}

func TestContextCancellationRemovesQueuedWaiter(t *testing.T) {
	f := posixlock.NewFileLocker()
	mustSetRange(t, f, 1, posixlock.F_WRLCK, 0, 10)

	ctx, cancel := context.WithCancel(context.Background())
	ch := make(chan error, 1)
	go func() { ch <- f.SetLKW(ctx, flockRange(2, posixlock.F_WRLCK, 0, 10)) }()
	waitForWaiterCount(t, f, 1)

	cancel()
	select {
	case err := <-ch:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("cancel error = %v, want context.Canceled", err)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("canceled waiter did not return")
	}
	waitForWaiterCount(t, f, 0)

	mustUnlockRange(t, f, 1, 0, 10)
	if len(f.Snapshot()) != 0 {
		t.Fatalf("holder remains: %+v", f.Snapshot())
	}
}

func TestManagerRegistryAndFcntl(t *testing.T) {
	manager := posixlock.NewManager()
	first := manager.File("/data/file")
	second := manager.File("/data/file")
	if first != second {
		t.Fatal("Manager.File did not return the same lock space")
	}
	if manager.File("/data/other") == first {
		t.Fatal("different resources shared a lock space")
	}

	lock := flockRange(1, posixlock.F_WRLCK, 0, 10)
	if err := manager.Fcntl("/data/file", posixlock.F_SETLK, &lock); err != nil {
		t.Fatalf("F_SETLK failed: %v", err)
	}

	query := flockRange(2, posixlock.F_RDLCK, 0, 10)
	if err := manager.Fcntl("/data/file", posixlock.F_GETLK, &query); err != nil {
		t.Fatalf("F_GETLK failed: %v", err)
	}
	if query.Type != posixlock.F_WRLCK || query.PID != 1 {
		t.Fatalf("manager F_GETLK returned %+v", query)
	}

	conflict := flockRange(2, posixlock.F_WRLCK, 0, 10)
	err := manager.Fcntl("/data/file", posixlock.F_SETLK, &conflict)
	if !errors.Is(err, posixlock.EAGAIN) {
		t.Fatalf("manager F_SETLK conflict = %v, want EAGAIN", err)
	}

	err = manager.Fcntl("/data/file", posixlock.Command(99), &lock)
	if !errors.Is(err, posixlock.EINVAL) {
		t.Fatalf("unknown command error = %v, want EINVAL", err)
	}
}
