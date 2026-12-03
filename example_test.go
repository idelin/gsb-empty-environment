package wfg_test

import (
	"fmt"

	wfg "prescreen.local/ps-dfd9304b61"
)

// ExampleDetector_Detect demonstrates a cross-shard ring
// T1 -> T2 -> T3 -> T1 and the deterministic single-victim arbitration:
// T2 modified the fewest rows and is the unique cheapest candidate.
func ExampleDetector_Detect() {
	c := wfg.NewCollector()
	c.RegisterTxn(wfg.TxnInfo{ID: "T1", ModifiedRows: 3, StartSeq: 1})
	c.RegisterTxn(wfg.TxnInfo{ID: "T2", ModifiedRows: 0, StartSeq: 2})
	c.RegisterTxn(wfg.TxnInfo{ID: "T3", ModifiedRows: 5, StartSeq: 3})

	node := c.Reporter("shard-7")
	node.WaitFor("T1", "T2", "row:1001", 1)
	node.WaitFor("T2", "T3", "row:1002", 1)
	node.WaitFor("T3", "T1", "row:1003", 1)

	rep := wfg.NewDetector(c).Detect()
	fmt.Printf("cycles=%d cyclic_sccs=%d\n", len(rep.Cycles), len(rep.SCCs))
	for _, victim := range rep.Victims {
		fmt.Printf("victim=%s modified_rows=%d cycles_covered=%d\n",
			victim.ID, victim.Rank.ModifiedRows, len(victim.Covers))
	}
	// Output:
	// cycles=1 cyclic_sccs=1
	// victim=T2 modified_rows=0 cycles_covered=1
}
