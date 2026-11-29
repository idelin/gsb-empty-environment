package cilium

import (
	"net"
	"reflect"
	"strings"
	"testing"
)

func TestCIDRMinusMultipleNestedExcepts(t *testing.T) {
	got, err := CIDRMinusExceptStrings("10.0.0.0/16", []string{
		"10.0.1.0/24",
		"10.0.2.128/25",
	})
	if err != nil {
		t.Fatalf("CIDRMinusExceptStrings: %v", err)
	}
	want := []string{
		"10.0.0.0/24",
		"10.0.2.0/25",
		"10.0.3.0/24",
		"10.0.4.0/22",
		"10.0.8.0/21",
		"10.0.16.0/20",
		"10.0.32.0/19",
		"10.0.64.0/18",
		"10.0.128.0/17",
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("unexpected prefix cover\n got: %v\nwant: %v", got, want)
	}

	assertPrefixCoverage(t, got, map[string]bool{
		"10.0.0.1":   true,
		"10.0.0.255": true,
		"10.0.1.1":   false,
		"10.0.1.255": false,
		"10.0.2.0":   true,
		"10.0.2.127": true,
		"10.0.2.128": false,
		"10.0.2.255": false,
		"10.0.3.0":   true,
		"10.0.255.1": true,
		"10.1.0.1":   false,
	})
}

func TestCIDRMinusNestedAndRedundantExcepts(t *testing.T) {
	got, err := CIDRMinusExceptStrings("10.0.0.0/8", []string{
		"10.0.0.0/16",
		"10.0.0.0/24",
		"10.16.0.0/13",
		"10.16.4.0/24",
		"192.0.2.0/24",
	})
	if err != nil {
		t.Fatalf("CIDRMinusExceptStrings: %v", err)
	}
	assertPrefixCoverage(t, got, map[string]bool{
		"10.0.0.1":    false,
		"10.0.15.1":   false,
		"10.0.16.1":   false,
		"10.15.255.1": true,
		"10.16.0.1":   false,
		"10.16.7.255": false,
		"10.16.8.1":   false,
		"10.24.0.1":   true,
	})
	if hasOverlappingPrefixes(t, got) {
		t.Fatal("result contains overlapping prefixes")
	}
}

func TestCIDRMinusIPv6(t *testing.T) {
	got, err := CIDRMinusExceptStrings("2001:db8::/32", []string{"2001:db8:1::/48", "2001:db8:2:8000::/49"})
	if err != nil {
		t.Fatalf("CIDRMinusExceptStrings IPv6: %v", err)
	}
	assertPrefixCoverage(t, got, map[string]bool{
		"2001:db8::1":        true,
		"2001:db8:1::1":      false,
		"2001:db8:2::1":      true,
		"2001:db8:2:7fff::1": true,
		"2001:db8:2:8000::1": false,
		"2001:db8:3::1":      true,
		"2001:db9::1":        false,
	})
	if hasOverlappingPrefixes(t, got) {
		t.Fatal("result contains overlapping IPv6 prefixes")
	}
}

func TestCIDRMinusRejectsFamilyMismatch(t *testing.T) {
	if _, err := CIDRMinusExcept("10.0.0.0/8", []string{"2001:db8::/32"}); err == nil {
		t.Fatal("expected address family mismatch")
	}
}

func assertPrefixCoverage(t *testing.T, prefixes []string, samples map[string]bool) {
	t.Helper()
	parsed := make([]*net.IPNet, 0, len(prefixes))
	for _, value := range prefixes {
		_, prefix, err := net.ParseCIDR(value)
		if err != nil {
			t.Fatalf("bad result prefix %q: %v", value, err)
		}
		parsed = append(parsed, prefix)
	}
	for address, want := range samples {
		ip := net.ParseIP(address)
		if ip == nil {
			t.Fatalf("bad sample IP %q", address)
		}
		got := false
		for _, prefix := range parsed {
			if prefix.Contains(ip) {
				got = true
				break
			}
		}
		if got != want {
			t.Errorf("coverage for %s = %v, want %v", address, got, want)
		}
	}
}

func hasOverlappingPrefixes(t *testing.T, prefixes []string) bool {
	t.Helper()
	for i := 0; i < len(prefixes); i++ {
		for j := i + 1; j < len(prefixes); j++ {
			if prefixes[i] == prefixes[j] {
				return true
			}
			a := mustPrefix(t, prefixes[i])
			b := mustPrefix(t, prefixes[j])
			if a.Contains(b.IP) || b.Contains(a.IP) {
				return true
			}
		}
	}
	return false
}

func mustPrefix(t *testing.T, value string) *net.IPNet {
	t.Helper()
	_, prefix, err := net.ParseCIDR(strings.TrimSpace(value))
	if err != nil {
		t.Fatalf("bad prefix %q: %v", value, err)
	}
	return prefix
}
