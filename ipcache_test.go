package cilium

import (
	"net"
	"testing"
)

func TestIPCacheLongestPrefixMatchIPv4(t *testing.T) {
	cache := NewIPCache()
	mustInsertCIDR(t, cache, "10.0.0.0/8", 100)
	mustInsertCIDR(t, cache, "10.1.0.0/16", 200)
	mustInsertCIDR(t, cache, "10.1.2.0/24", 300)
	mustInsertCIDR(t, cache, "0.0.0.0/0", 2)

	tests := []struct {
		ip   string
		want Identity
	}{
		{"10.1.2.3", 300},
		{"10.1.3.3", 200},
		{"10.2.3.4", 100},
		{"192.0.2.1", 2},
	}
	for _, test := range tests {
		got, ok := cache.LookupString(test.ip)
		if !ok || got != test.want {
			t.Errorf("Lookup(%s) = %d,%v, want %d,true", test.ip, got, ok, test.want)
		}
	}
}

func TestIPCacheIPv6AndClone(t *testing.T) {
	cache := NewIPCache()
	mustInsertCIDR(t, cache, "2001:db8::/32", 400)
	mustInsertCIDR(t, cache, "2001:db8:1::/48", 500)

	if got, _ := cache.LookupString("2001:db8:1::99"); got != 500 {
		t.Fatalf("IPv6 LPM = %d, want 500", got)
	}
	if got, _ := cache.LookupString("2001:db8:2::99"); got != 400 {
		t.Fatalf("IPv6 parent LPM = %d, want 400", got)
	}
	if _, ok := cache.LookupString("2001:db9::1"); ok {
		t.Fatal("unexpected IPv6 match outside configured prefixes")
	}

	clone := cache.Clone()
	if got, _ := clone.LookupString("2001:db8:1::1"); got != 500 {
		t.Fatalf("clone lookup = %d, want 500", got)
	}
	if clone.Delete(mustPrefix(t, "2001:db8:1::/48")) != true {
		t.Fatal("Delete should report true")
	}
	if got, _ := clone.LookupString("2001:db8:1::1"); got != 400 {
		t.Fatalf("after delete LPM = %d, want 400", got)
	}
	if got, _ := cache.LookupString("2001:db8:1::1"); got != 500 {
		t.Fatalf("original cache was modified by clone delete: %d", got)
	}
}

func TestIPCacheInsertIPIsHostPrefix(t *testing.T) {
	cache := NewIPCache()
	if err := cache.InsertIP(net.ParseIP("192.0.2.10"), 700); err != nil {
		t.Fatalf("InsertIP: %v", err)
	}
	if got, _ := cache.LookupString("192.0.2.10"); got != 700 {
		t.Fatalf("host lookup = %d, want 700", got)
	}
	if _, ok := cache.LookupString("192.0.2.11"); ok {
		t.Fatal("host prefix leaked to neighboring address")
	}
}

func mustInsertCIDR(t *testing.T, cache *IPCache, cidr string, identity Identity) {
	t.Helper()
	if err := cache.InsertCIDR(cidr, identity); err != nil {
		t.Fatalf("InsertCIDR(%s): %v", cidr, err)
	}
}
