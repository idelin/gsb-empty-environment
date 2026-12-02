package posixlock_test

import (
	"math/rand"
	"reflect"
	"testing"

	"prescreen.local/ps-7ef2066cff/posixlock"
)

func modelBytes(model map[posixlock.Owner][]posixlock.LockType, owner posixlock.Owner, size int) []posixlock.LockType {
	bytes := model[owner]
	if bytes == nil {
		bytes = make([]posixlock.LockType, size)
		for index := range bytes {
			bytes[index] = posixlock.F_UNLCK
		}
		model[owner] = bytes
	}
	return bytes
}

func verifyByteModel(t *testing.T, f *posixlock.FileLocker, model map[posixlock.Owner][]posixlock.LockType, size int, step int) {
	t.Helper()

	actual := make(map[posixlock.Owner][]posixlock.LockInfo)
	for _, info := range f.Snapshot() {
		actual[info.PID] = append(actual[info.PID], info)
	}

	for owner, bytes := range model {
		var want []posixlock.LockInfo
		for start := 0; start < size; {
			lockType := bytes[start]
			if lockType == posixlock.F_UNLCK {
				start++
				continue
			}
			end := start + 1
			for end < size && bytes[end] == lockType {
				end++
			}
			want = append(want, posixlock.LockInfo{
				PID:   owner,
				Type:  lockType,
				Start: uint64(start),
				Len:   uint64(end - start),
			})
			start = end
		}

		got := actual[owner]
		if !reflect.DeepEqual(got, want) {
			t.Fatalf("step %d owner %d mismatch\ngot:  %+v\nwant: %+v", step, owner, got, want)
		}
		delete(actual, owner)
	}

	if len(actual) != 0 {
		t.Fatalf("step %d unexpected owners in snapshot: %+v", step, actual)
	}
}

func TestRandomByteModelIntervalAlignment(t *testing.T) {
	const size = 64
	const steps = 2000

	f := posixlock.NewFileLocker()
	rng := rand.New(rand.NewSource(74720261203))
	model := make(map[posixlock.Owner][]posixlock.LockType)

	for step := 0; step < steps; step++ {
		owner := posixlock.Owner(1 + rng.Intn(4))
		start := rng.Intn(size)
		extra := rng.Intn(size - start)
		end := start + extra
		length := uint64(end - start + 1)
		bytes := modelBytes(model, owner, size)

		if rng.Intn(100) < 30 {
			if err := f.Unlock(owner, uint64(start), length); err != nil {
				t.Fatalf("step %d unlock failed: %v", step, err)
			}
			for offset := start; offset <= end; offset++ {
				bytes[offset] = posixlock.F_UNLCK
			}
		} else {
			lockType := posixlock.F_RDLCK
			if rng.Intn(2) == 0 {
				lockType = posixlock.F_WRLCK
			}
			err := f.SetLK(posixlock.Flock{
				Type:  lockType,
				Start: uint64(start),
				Len:   length,
				PID:   owner,
			})
			if err != nil {
				if err != posixlock.EAGAIN {
					t.Fatalf("step %d SetLK unexpected error: %v", step, err)
				}
				continue
			}
			for offset := start; offset <= end; offset++ {
				bytes[offset] = lockType
			}
		}

		if step%25 == 0 || step == steps-1 {
			verifyByteModel(t, f, model, size, step)
		}
	}
}
