package cluster

import (
	"fmt"
	"testing"
)

// newCluster3 builds a 3-node cluster with the slot space split in thirds
// and a converged slot table.
func newCluster3(t *testing.T) (*Cluster, *Node, *Node, *Node) {
	t.Helper()
	c := NewCluster()
	a := c.AddNode("aaaaaaaa", "127.0.0.1:7001")
	b := c.AddNode("bbbbbbbb", "127.0.0.1:7002")
	d := c.AddNode("cccccccc", "127.0.0.1:7003")
	mustOK(t, c.AssignSlots(a.ID(), 0, 5460))
	mustOK(t, c.AssignSlots(b.ID(), 5461, 10922))
	mustOK(t, c.AssignSlots(d.ID(), 10923, 16383))
	c.GossipConverge()
	return c, a, b, d
}

// findTag returns a "{...}" hash tag whose slot satisfies accept, plus
// the slot. Keys built as tag+"1", tag+"2", ... all share that slot.
func findTag(t *testing.T, accept func(slot uint16) bool) (string, uint16) {
	t.Helper()
	for i := 0; i < 1<<20; i++ {
		tag := fmt.Sprintf("{t%d}", i)
		if slot := KeySlot(tag); accept(slot) {
			return tag, slot
		}
	}
	t.Fatal("no hash tag found for slot range")
	return "", 0
}

func mustOK(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
}

func mustRedirect(t *testing.T, err error, typ RouteType) *Redirect {
	t.Helper()
	r, ok := err.(*Redirect)
	if !ok {
		t.Fatalf("expected %s redirect, got: %v", typ, err)
	}
	if r.Type != typ {
		t.Fatalf("expected %s redirect, got %s", typ, r.Type)
	}
	return r
}

// mustExec executes a command that must be served locally.
func mustExec(t *testing.T, c *Cluster, nodeID string, sess *Session, cmd Command) Reply {
	t.Helper()
	rep, err := c.Execute(nodeID, sess, cmd)
	if err != nil {
		t.Fatalf("expected local execution, got: %v", err)
	}
	return rep
}
