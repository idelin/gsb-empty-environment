package mglock_test

import (
	"errors"
	"fmt"

	"prescreen.local/ps-739055f8df/mglock"
)

func Example() {
	mgr := mglock.NewManager()

	db := mglock.Resource{Level: mglock.Database, Name: "db"}
	tbl := mglock.Resource{Level: mglock.Table, Name: "db/t", Parent: "db"}

	txn := mgr.Begin()
	if err := mgr.Acquire(txn, db, mglock.IX); err != nil {
		panic(err)
	}
	if err := mgr.Acquire(txn, tbl, mglock.X); err != nil {
		panic(err)
	}

	// Re-locking the same resource composes modes: IX + S -> SIX.
	if err := mgr.Acquire(txn, db, mglock.S); err != nil {
		panic(err)
	}
	mode, _ := txn.HeldMode("db")
	fmt.Println("db mode:", mode)

	// Bottom-up release is enforced; Commit releases the whole chain.
	if err := mgr.Commit(txn); err != nil {
		panic(err)
	}

	// A wounded transaction can only roll back.
	older := mgr.Begin()
	younger := mgr.Begin()
	_ = mgr.Acquire(younger, db, mglock.X)
	_ = mgr.Acquire(older, db, mglock.X) // older wounds the younger holder
	err := mgr.Acquire(younger, tbl, mglock.S)
	fmt.Println("wounded request:", errors.Is(err, mglock.ErrTxnWounded))
	_ = mgr.Rollback(younger)
	_ = mgr.Rollback(older)

	// Output:
	// db mode: SIX
	// wounded request: true
}
