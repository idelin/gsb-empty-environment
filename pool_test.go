package dhcpv6

import (
	"errors"
	"net/netip"
	"testing"
	"time"
)

func TestPrefixPoolVariableLengthAndBuddyMerge(t *testing.T) {
	pool, err := NewPrefixPool("pd", netip.MustParsePrefix("2001:db8:100::/48"))
	if err != nil {
		t.Fatal(err)
	}
	first, err := pool.Allocate(56, "a")
	if err != nil {
		t.Fatal(err)
	}
	second, err := pool.Allocate(56, "b")
	if err != nil {
		t.Fatal(err)
	}
	if first.Overlaps(second) {
		t.Fatalf("overlapping prefixes: %s and %s", first, second)
	}
	sixty, err := pool.Allocate(60, "c")
	if err != nil {
		t.Fatal(err)
	}
	sixtyFour, err := pool.Allocate(64, "d")
	if err != nil {
		t.Fatal(err)
	}
	for _, allocated := range []netip.Prefix{first, second, sixty, sixtyFour} {
		if !pool.Parent().Contains(allocated.Addr()) || !pool.Parent().Overlaps(allocated) {
			t.Fatalf("%s escaped parent %s", allocated, pool.Parent())
		}
	}
	if first.Overlaps(sixty) || first.Overlaps(sixtyFour) || second.Overlaps(sixty) || second.Overlaps(sixtyFour) || sixty.Overlaps(sixtyFour) {
		t.Fatal("variable-length allocations overlap")
	}
	if pool.State(first) != PrefixAllocated {
		t.Fatalf("unexpected first state: %v", pool.State(first))
	}
	if !pool.Release(first) {
		t.Fatal("failed to release first prefix")
	}
	if !containsPrefix(pool.FreeBlocks(), first) {
		t.Fatalf("released /56 was not returned as a free block: %v", pool.FreeBlocks())
	}
	if pool.Release(second) != true {
		t.Fatal("failed to release buddy prefix")
	}
	buddyParent := netip.PrefixFrom(first.Addr(), 55).Masked()
	if !containsPrefix(pool.FreeBlocks(), buddyParent) {
		t.Fatalf("buddies did not merge to /55: %v", pool.FreeBlocks())
	}
	pool.Release(sixty)
	pool.Release(sixtyFour)
	if !containsPrefix(pool.FreeBlocks(), pool.Parent()) {
		t.Fatalf("buddies did not merge to parent: %v", pool.FreeBlocks())
	}
}

func TestPrefixPoolPreventsParentAndChildOverlap(t *testing.T) {
	pool, err := NewPrefixPool("pd", netip.MustParsePrefix("2001:db8:200::/48"))
	if err != nil {
		t.Fatal(err)
	}
	reserved := netip.MustParsePrefix("2001:db8:200:100::/56")
	if err := pool.Reserve(reserved); err != nil {
		t.Fatal(err)
	}
	if _, err := pool.Allocate(48, "parent"); !errors.Is(err, ErrPoolExhausted) {
		t.Fatalf("parent allocation should fail, got %v", err)
	}
	if err := pool.AllocateExact(reserved, "duplicate", time.Time{}); !errors.Is(err, ErrAlreadyAllocated) {
		t.Fatalf("reserved prefix should be unavailable, got %v", err)
	}
	if _, err := pool.Allocate(64, "child"); err != nil {
		t.Fatal(err)
	}

	other, err := NewPrefixPool("pd2", netip.MustParsePrefix("2001:db8:300::/48"))
	if err != nil {
		t.Fatal(err)
	}
	parent := netip.MustParsePrefix("2001:db8:300:100::/56")
	if err := other.AllocateExact(parent, "parent", time.Time{}); err != nil {
		t.Fatal(err)
	}
	if err := other.Reserve(netip.MustParsePrefix("2001:db8:300:100::/64")); !errors.Is(err, ErrAlreadyAllocated) {
		t.Fatalf("child reserve should fail under allocated parent, got %v", err)
	}
	if err := other.AllocateExact(netip.MustParsePrefix("2001:db8:300:100::/64"), "child", time.Time{}); !errors.Is(err, ErrAlreadyAllocated) {
		t.Fatalf("child allocation should fail under allocated parent, got %v", err)
	}
}

func TestPrefixPoolExpiryReclaimsAndMerges(t *testing.T) {
	pool, err := NewPrefixPool("pd", netip.MustParsePrefix("2001:db8:400::/48"))
	if err != nil {
		t.Fatal(err)
	}
	now := time.Unix(1000, 0)
	first, err := pool.AllocateUntil(56, "a", now.Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	second, err := pool.AllocateUntil(56, "b", now.Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	if pool.ReclaimExpired(now.Add(30*time.Second)) != 0 {
		t.Fatal("prefix reclaimed too early")
	}
	if pool.ReclaimExpired(now.Add(2*time.Minute)) != 2 {
		t.Fatal("expired prefixes were not reclaimed")
	}
	if !containsPrefix(pool.FreeBlocks(), pool.Parent()) {
		t.Fatalf("expired buddy allocations did not merge: %v", pool.FreeBlocks())
	}
	if first.Overlaps(second) {
		t.Fatal("unexpected overlapping allocations")
	}
}

func TestAddressPoolDeclineQuarantine(t *testing.T) {
	pool, err := NewAddressPool("hosts", netip.MustParsePrefix("2001:db8:500::/126"))
	if err != nil {
		t.Fatal(err)
	}
	now := time.Unix(2000, 0)
	first, err := pool.Allocate("a")
	if err != nil {
		t.Fatal(err)
	}
	if err := pool.Decline(first, now.Add(10*time.Second)); err != nil {
		t.Fatal(err)
	}
	if pool.State(first) != AddressQuarantined {
		t.Fatalf("expected quarantine, got %v", pool.State(first))
	}
	if err := pool.AllocateExact(first, "b", time.Time{}); !errors.Is(err, ErrQuarantined) {
		t.Fatalf("quarantined address was allocated, got %v", err)
	}
	second, err := pool.Allocate("b")
	if err != nil {
		t.Fatal(err)
	}
	if second == first {
		t.Fatal("quarantined address was handed to another client")
	}
	if pool.ReclaimExpired(now.Add(5*time.Second)) != 0 {
		t.Fatal("quarantine released too early")
	}
	if pool.ReclaimExpired(now.Add(11*time.Second)) != 1 {
		t.Fatal("quarantine was not reclaimed")
	}
	if pool.State(first) != AddressFree {
		t.Fatalf("expected free address after quarantine, got %v", pool.State(first))
	}
	if err := pool.AllocateExact(first, "c", now.Add(time.Hour)); err != nil {
		t.Fatalf("address should be allocatable after quarantine: %v", err)
	}
	if second == first {
		t.Fatal("test setup error")
	}
}

func TestAddressPoolLeaseExpiry(t *testing.T) {
	pool, err := NewAddressPool("hosts", netip.MustParsePrefix("2001:db8:600::/120"))
	if err != nil {
		t.Fatal(err)
	}
	now := time.Unix(3000, 0)
	address, err := pool.AllocateUntil("a", now.Add(time.Minute))
	if err != nil {
		t.Fatal(err)
	}
	if pool.ReclaimExpired(now.Add(30*time.Second)) != 0 {
		t.Fatal("lease reclaimed too early")
	}
	if pool.ReclaimExpired(now.Add(2*time.Minute)) != 1 {
		t.Fatal("expired address lease was not reclaimed")
	}
	if pool.State(address) != AddressFree {
		t.Fatalf("expected free address, got %v", pool.State(address))
	}
}

func TestAddressPoolExclusionsAndCapacity(t *testing.T) {
	pool, err := NewAddressPool("hosts", netip.MustParsePrefix("2001:db8:700::/126"))
	if err != nil {
		t.Fatal(err)
	}
	if err := pool.Exclude(netip.MustParsePrefix("2001:db8:700::2/128")); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		if _, err := pool.Allocate("client"); err != nil {
			t.Fatalf("allocation %d failed: %v", i, err)
		}
	}
	if _, err := pool.Allocate("overflow"); !errors.Is(err, ErrPoolExhausted) {
		t.Fatalf("expected exhaustion, got %v", err)
	}
	if !pool.IsFull() {
		t.Fatal("pool should report full")
	}

	excluded, err := NewAddressPool("excluded", netip.MustParsePrefix("2001:db8:800::/126"))
	if err != nil {
		t.Fatal(err)
	}
	if err := excluded.Exclude(netip.MustParsePrefix("2001:db8:800::/126")); err != nil {
		t.Fatal(err)
	}
	if _, err := excluded.Allocate("nobody"); !errors.Is(err, ErrPoolExhausted) {
		t.Fatalf("fully excluded pool should be exhausted, got %v", err)
	}
}

func containsPrefix(prefixes []netip.Prefix, target netip.Prefix) bool {
	for _, prefix := range prefixes {
		if prefix == target {
			return true
		}
	}
	return false
}
