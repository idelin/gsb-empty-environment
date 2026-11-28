package rediscluster_test

import (
	"fmt"

	rediscluster "prescreen.local/ps-b30d0b72e9/rediscluster"
)

// Example shows the complete online resharding flow as seen by a smart
// client: ASK redirection with a one-shot ASKING prefix and no slot-table
// pollution, followed by a MOVED-driven permanent convergence.
func Example() {
	cluster := rediscluster.NewCluster()
	src := rediscluster.NewNode("127.0.0.1:7000")
	dst := rediscluster.NewNode("127.0.0.1:7001")
	_ = cluster.AddNode(src)
	_ = cluster.AddNode(dst)
	_ = cluster.AssignSlots()

	client, _ := rediscluster.NewClient(cluster, rediscluster.ClientConfig{})
	defer client.Close()

	key := "{order:42}:profile"
	slot := rediscluster.Slot(key)
	owner := cluster.SlotOwner(slot)
	var targetAddr string
	if owner == src.Addr() {
		targetAddr = dst.Addr()
	} else {
		targetAddr = src.Addr()
	}

	_ = client.Set(key, "v1")

	// Migrate the single key while keeping the slot ownership unchanged.
	_, _ = cluster.BeginMigration(slot, owner, targetAddr)
	_ = cluster.MigrateKey(slot, key)

	// The client still routes to the old owner, receives ASK, sends
	// ASKING + GET to the target, and never rewrites its slot table.
	if value, err := client.Get(key); err == nil {
		fmt.Println("via ASK:", value)
	}
	fmt.Println("table unchanged:", client.SlotTarget(slot) == owner)

	// Finish the reshard: ownership switches with the migration epoch and
	// the next stale-table request converges through MOVED.
	_ = cluster.CompleteMigration(slot)
	if value, err := client.Get(key); err == nil {
		fmt.Println("after MOVED:", value)
	}
	fmt.Println("table converged:", client.SlotTarget(slot) == targetAddr)

	// Output:
	// via ASK: v1
	// table unchanged: true
	// after MOVED: v1
	// table converged: true
}
