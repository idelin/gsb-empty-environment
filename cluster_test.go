package vrrp

import (
	"errors"
	"net"
	"testing"
	"time"
)

func TestClusterKeepsVRIDsIsolated(t *testing.T) {
	now := time.Unix(1000, 0)
	cluster := NewCluster()
	cfg1 := testConfig(1, 100, 100*time.Millisecond, "10.0.0.2")
	cfg2 := testConfig(2, 200, 100*time.Millisecond, "10.0.0.3")
	if _, err := cluster.AddConfig(cfg1); err != nil {
		t.Fatal(err)
	}
	if _, err := cluster.AddConfig(cfg2); err != nil {
		t.Fatal(err)
	}
	start, err := cluster.Start(now)
	if err != nil {
		t.Fatal(err)
	}
	if len(start) != 2 {
		t.Fatalf("start actions for %d VRIDs, want 2", len(start))
	}

	v1, _ := cluster.Instance(1)
	v2, _ := cluster.Instance(2)
	deadline1, _ := v1.MasterDownDeadline()
	deadline2, _ := v2.MasterDownDeadline()

	ad2 := testAdvertisement(t, 2, 200, 100*time.Millisecond, "10.0.0.3")
	actions, err := cluster.HandlePacket(ad2, net.ParseIP("10.0.0.3"), now)
	if err != nil {
		t.Fatal(err)
	}
	if len(actions) != 0 {
		t.Fatalf("equal-priority advertisement caused actions: %v", actions)
	}
	v1After, _ := v1.MasterDownDeadline()
	v2After, _ := v2.MasterDownDeadline()
	if !v1After.Equal(deadline1) {
		t.Fatalf("VRID 1 deadline changed from %s to %s", deadline1, v1After)
	}
	if !v2After.Equal(deadline2) {
		t.Fatalf("VRID 2 deadline changed from %s to %s", deadline2, v2After)
	}

	if _, err := cluster.HandlePacket(testAdvertisement(t, 3, 100, time.Second, "10.0.0.4"), net.ParseIP("10.0.0.4"), now); !errors.Is(err, ErrVRIDMismatch) {
		t.Fatalf("unknown VRID error = %v", err)
	}
}

func TestClusterRoutesOnlyMatchingAdvertisement(t *testing.T) {
	now := time.Unix(1000, 0)
	cluster := NewCluster()
	v1, err := cluster.AddConfig(testConfig(1, 100, 100*time.Millisecond, "10.0.0.2"))
	if err != nil {
		t.Fatal(err)
	}
	v2, err := cluster.AddConfig(testConfig(2, 200, 100*time.Millisecond, "10.0.0.3"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := cluster.Start(now); err != nil {
		t.Fatal(err)
	}

	ad1 := testAdvertisement(t, 1, 100, 100*time.Millisecond, "10.0.0.9")
	if _, err := cluster.HandlePacket(ad1, net.ParseIP("10.0.0.9"), now); err != nil {
		t.Fatal(err)
	}
	d1, _ := v1.MasterDownDeadline()
	d2, _ := v2.MasterDownDeadline()
	if !d1.Equal(now.Add(360 * time.Millisecond)) {
		t.Fatalf("VRID 1 deadline = %s, want 360ms", d1)
	}
	if !d2.Equal(now.Add(v2.MasterDownInterval())) {
		t.Fatalf("VRID 2 deadline changed by VRID 1 packet: %s", d2)
	}
}
