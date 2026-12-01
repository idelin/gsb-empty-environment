package quorum_test

import (
	"fmt"

	"prescreen.local/ps-df67985bba/quorum"
)

// ExampleCluster shows the importable package driving a deterministic
// 3-replica replication group: bootstrap a leader, write and read a block,
// then fail over to a new epoch with Prepare recovery and read repair.
func ExampleCluster() {
	c := quorum.NewCluster(3, quorum.FaultPolicy{})

	if err := c.BootstrapLeader("n0", 1); err != nil {
		panic(err)
	}

	w := c.Write("n0", "vol-0/blk-0", []byte("volume-data"))
	fmt.Printf("write ok=%v version=%s\n", w.Ok, w.Version)

	r := c.Read("n0", "vol-0/blk-0")
	fmt.Printf("read ok=%v data=%q repaired=%v\n", r.Ok, string(r.Data), r.Repaired)

	// Leader switch: n1 runs Prepare(epoch=2), recovers state to a majority,
	// and only then becomes ready for new writes.
	if err := c.Failover("n1", 2); err != nil {
		panic(err)
	}
	c.WaitPrepare(2, quorum.DefaultMaxSteps)
	fmt.Printf("new leader ready=%v prepareErr=%v\n", c.LeaderReady("n1"), c.PrepareErr(2))

	w2 := c.Write("n1", "vol-0/blk-0", []byte("after-failover"))
	fmt.Printf("failover write ok=%v epoch=%d\n", w2.Ok, w2.Version.Epoch)

	// Output:
	// write ok=true version=e1.s1
	// read ok=true data="volume-data" repaired=false
	// new leader ready=true prepareErr=<nil>
	// failover write ok=true epoch=2
}
