package ipam

import (
	"net"
	"testing"
	"time"
)

func mustIP(t *testing.T, s string) net.IP {
	t.Helper()
	ip := net.ParseIP(s)
	if ip == nil {
		t.Fatalf("bad test IP %q", s)
	}
	return canonicalIP(ip)
}

func newTestAllocator(t *testing.T, cfg Config, now *time.Time) *Allocator {
	t.Helper()
	a, err := New(cfg, WithClock(func() time.Time { return *now }))
	if err != nil {
		t.Fatalf("New failed: %v", err)
	}
	return a
}

func ipv4Range() Config {
	return Config{Ranges: []Range{{Subnet: "10.0.0.0/29", Gateway: "10.0.0.1"}}}
}
