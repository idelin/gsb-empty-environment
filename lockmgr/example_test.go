package lockmgr_test

import (
	"context"
	"errors"
	"fmt"

	"prescreen.local/ps-e1140dc2c0/lockmgr"
)

// ExampleManager_waitDie shows the Wait-Die rule and timestamp-preserving
// retry: the youngest transaction dies against the older holder, retries
// with its original timestamp after the holder commits, and succeeds.
func ExampleManager_waitDie() {
	mgr := lockmgr.NewManager(lockmgr.WaitDie)
	ctx := context.Background()

	older := mgr.Begin() // timestamp 1
	if err := older.LockExclusive(ctx, "account:42"); err != nil {
		panic(err)
	}

	younger := mgr.Begin() // timestamp 2
	err := younger.LockExclusive(ctx, "account:42")
	if errors.Is(err, lockmgr.ErrAborted) {
		fmt.Println("younger transaction died")
	}

	if err := older.Commit(); err != nil {
		panic(err)
	}

	if err := younger.Restart(); err != nil {
		panic(err)
	}
	if err := younger.LockExclusive(ctx, "account:42"); err != nil {
		panic(err)
	}
	if err := younger.Commit(); err != nil {
		panic(err)
	}

	fmt.Println("retry committed with timestamp", younger.Timestamp())
	// Output:
	// younger transaction died
	// retry committed with timestamp 2
}

// ExampleManager_woundWait shows Wound-Wait preemption: the older requester
// wounds the younger exclusive holder, whose lock is stripped immediately.
func ExampleManager_woundWait() {
	mgr := lockmgr.NewManager(lockmgr.WoundWait)
	ctx := context.Background()

	oldTx := mgr.Begin()   // timestamp 1 (Older)
	youngTx := mgr.Begin() // timestamp 2 (Younger)
	if err := youngTx.LockExclusive(ctx, "stock:7"); err != nil {
		panic(err)
	}
	if err := oldTx.LockExclusive(ctx, "stock:7"); err != nil {
		panic(err)
	}
	fmt.Println("older requester acquired the key after wounding")
	if youngTx.State() == lockmgr.StateAborted {
		fmt.Println("young holder was wounded")
	}
	if err := oldTx.Commit(); err != nil {
		panic(err)
	}
	// Output:
	// older requester acquired the key after wounding
	// young holder was wounded
}
