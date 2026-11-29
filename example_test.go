package rangelease_test

import (
	"fmt"

	"prescreen.local/ps-b109b6af36"
)

func ExampleEngine() {
	e := rangelease.NewEngine("n1", "n2", "n3")
	_, _ = e.AcquireLease(1, "n1", 0, 1000)
	_, _ = e.Write(1, "n1", "k", []byte("v"), 10)
	_, _ = e.AdvanceClosedTimestamp(1, "n1", 20)

	value, found, _ := e.FollowerRead(1, "n2", "k", 20)
	fmt.Println(string(value), found)

	left, right, _ := e.Split(1, "m")
	merged, _ := e.Merge(left.ID, right.ID)
	fmt.Println(left.EndKey, right.StartKey, merged.ClosedTS)

	// Output:
	// v true
	// m m 20
}
