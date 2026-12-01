package mvkv_test

import (
	"context"
	"errors"
	"fmt"

	"prescreen.local/ps-9504ed00d2"
)

func Example() {
	e := mvkv.New()
	defer e.Close()

	// Global revisions and versioned records.
	pr, _ := e.Put([]byte("name"), []byte("alice"), 0)
	fmt.Println("put revision:", pr.Revision)

	// Compare-and-swap transaction: only overwrite when the value matches.
	resp, _ := e.Txn().
		If(mvkv.Cmp{Key: []byte("name"), Target: mvkv.CmpValue, Op: mvkv.CmpEqual, BytesValue: []byte("alice")}).
		Then(mvkv.Op{Type: mvkv.OpPut, Key: []byte("name"), Value: []byte("bob")}).
		Commit()
	fmt.Println("cas succeeded:", resp.Succeeded, "at revision:", resp.Revision)

	// A lease bound key disappears atomically when the lease is revoked.
	lease, _ := e.Grant(30)
	e.Put([]byte("session/1"), []byte("token"), lease.ID)
	dr, _ := e.Revoke(lease.ID)
	fmt.Println("cascade deleted keys:", dr.Deleted, "in revision:", dr.Revision)

	// Historical watch with a compaction watermark check.
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	ch, _, _ := e.Watch(ctx, []byte("name"), mvkv.WithStartRevision(1))
	for r := range ch {
		for _, ev := range r.Events {
			fmt.Println("watch:", ev.Type, string(ev.Kv.Key), "rev", r.Revision)
		}
		cancel()
		break
	}

	// Compaction rejects stale start revisions with the watermark attached.
	e.Compact(e.Revision())
	_, _, err := e.Watch(ctx, []byte("name"), mvkv.WithStartRevision(1))
	var ce *mvkv.CompactionError
	if errors.As(err, &ce) {
		fmt.Println("compacted at watermark:", ce.CompactRevision)
	}

	// Output:
	// put revision: 1
	// cas succeeded: true at revision: 2
	// cascade deleted keys: 1 in revision: 4
	// watch: PUT name rev 1
	// compacted at watermark: 4
}
