package changebuffer_test

import (
	"fmt"

	"prescreen.local/ps-b24b8745c3/changebuffer"
)

// ExampleEngine demonstrates the lazy Change Buffer lifecycle: hot inserts
// touch the resident B+ tree, evicting leaves makes them cold, subsequent
// increments land in the ordered buffer, and MergeAll fuses them in commit
// order before the final scan exposes the consistent index.
func ExampleEngine() {
	eng, err := changebuffer.NewEngine(changebuffer.EngineConfig{
		SpaceID:      1,
		Name:         "idx_demo",
		PageSize:     1024,
		PoolCapacity: 4,
		HighWater:    1024,
		LowWater:     16,
	})
	if err != nil {
		panic(err)
	}
	defer eng.Close()

	must := func(err error) {
		if err != nil {
			panic(err)
		}
	}

	must(eng.Insert(changebuffer.RID{Key: 1, PK: 1}, []byte("row-1")))
	must(eng.Insert(changebuffer.RID{Key: 2, PK: 1}, []byte("row-2")))

	// Force the leaf cold: later mutations are buffered instead of reading disk.
	eng.EvictAllLeaves()

	must(eng.Insert(changebuffer.RID{Key: 3, PK: 1}, []byte("row-3")))
	must(eng.DeleteMark(changebuffer.RID{Key: 1, PK: 1}))
	must(eng.DeletePurge(changebuffer.RID{Key: 2, PK: 1}))

	fmt.Printf("buffered before merge: %d\n", eng.BufferLen())
	report, err := eng.MergeAll()
	must(err)
	fmt.Printf("merged pages=%d ops=%d canceled=%d\n", report.Pages, report.Ops, report.Canceled)

	recs, err := eng.ScanAll()
	must(err)
	fmt.Printf("visible records: %d\n", len(recs))
	for _, r := range recs {
		fmt.Printf("key=%d state=%s payload=%q\n", r.RID.Key, r.State, string(r.Payload))
	}
	// Output:
	// buffered before merge: 3
	// merged pages=1 ops=3 canceled=0
	// visible records: 2
	// key=1 state=deleted payload="row-1"
	// key=3 state=alive payload="row-3"
}
