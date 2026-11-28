package raft_test

import (
	"testing"

	root "prescreen.local/ps-7abef39662"
	child "prescreen.local/ps-7abef39662/raft"
)

func TestRaftSubpackageReExports(t *testing.T) {
	var _ *root.Node = root.NewNode(root.Config{ID: 1, Peers: []root.NodeID{1}})
	n := child.New(child.Config{ID: 1, Peers: []child.NodeID{1}, ElectionTick: 5})
	if err := n.Step(child.Message{Type: child.MsgHup, To: 1}); err != nil {
		t.Fatal(err)
	}
	if !n.IsLeader() {
		t.Fatal("single-node child-package node did not become leader")
	}
}
