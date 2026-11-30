package pgmvcc_test

import (
	"fmt"

	pgmvcc "prescreen.local/ps-c267afd331"
)

func ExampleHeapTupleSatisfiesMVCC() {
	clog := pgmvcc.CLOGMap{
		10: pgmvcc.COMMITTED,
		20: pgmvcc.ABORTED,
	}
	snapshot := pgmvcc.NewSnapshot(3, 100, nil, 1)
	header := pgmvcc.NewHeapTupleHeader(10, 20, 0, 0)

	fmt.Println(pgmvcc.HeapTupleSatisfiesMVCC(&header, snapshot, clog, nil, nil))
	fmt.Println(pgmvcc.XidPrecedes(0xfffffff0, 3), pgmvcc.XidAge(3, 0xfffffff0))
	// Output:
	// true
	// true 19
}
