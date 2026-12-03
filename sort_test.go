package happyeyeballs_test

import (
	"net"
	"reflect"
	"testing"

	he "prescreen.local/ps-62a2678b6a"
)

func addr(ip string, port int) he.Address {
	return he.Address{IP: parseIP(ip), Port: port}
}

func addressIPs(addresses []he.Address) []string {
	out := make([]string, len(addresses))
	for i, a := range addresses {
		out[i] = a.IP.String()
	}
	return out
}

func TestRFC6724RankDefaultPolicyTable(t *testing.T) {
	cases := []struct {
		ip         string
		precedence int
	}{
		{"::1", 50},
		{"2001:db8::1", 40},       // documentation range falls through to ::/0
		{"2001:0:0:1::1", 5},      // Teredo 2001::/32
		{"2002:0304:0506::1", 30}, // 6to4 2002::/16
		{"198.51.100.1", 35},      // IPv4 as ::ffff:0:0/96
		{"127.0.0.1", 35},
	}
	for _, tc := range cases {
		precedence, label := he.RFC6724Rank(net.ParseIP(tc.ip))
		if precedence != tc.precedence {
			t.Errorf("RFC6724Rank(%s) precedence = %d (label %d), want %d", tc.ip, precedence, label, tc.precedence)
		}
	}
}

func TestSortAddresses_RFC6724Order(t *testing.T) {
	input := []he.Address{
		addr("198.51.100.1", 443),
		addr("2001:0:0:1::1", 443),
		addr("2002:0304:0506::1", 443),
		addr("2001:db8::1", 443),
		addr("::1", 443),
	}
	got := he.SortAddresses(input, -1)
	want := []string{
		"::1",
		"2001:db8::1",
		"198.51.100.1",
		"2002:304:506::1",
		"2001:0:0:1::1",
	}
	if !reflect.DeepEqual(addressIPs(got), want) {
		t.Fatalf("pure RFC 6724 order = %v, want %v", addressIPs(got), want)
	}

	// Input must not be mutated.
	if got := addressIPs(input); got[0] != "198.51.100.1" {
		t.Fatalf("SortAddresses mutated input: %v", got)
	}
}

func TestSortAddresses_StrictAlternationDefault(t *testing.T) {
	input := []he.Address{
		addr("2001:db8::1", 443),
		addr("2001:db8::2", 443),
		addr("2001:db8::3", 443),
		addr("198.51.100.1", 443),
		addr("198.51.100.2", 443),
	}
	got := he.SortAddresses(input, 0) // 0 => default strict alternation
	want := []string{
		"2001:db8::1",
		"198.51.100.1",
		"2001:db8::2",
		"198.51.100.2",
		"2001:db8::3", // leftover IPv6 tail
	}
	if !reflect.DeepEqual(addressIPs(got), want) {
		t.Fatalf("strict alternation = %v, want %v", addressIPs(got), want)
	}

	// Explicit cap 1 is identical.
	if got := he.SortAddresses(input, 1); !reflect.DeepEqual(addressIPs(got), want) {
		t.Fatalf("cap=1 alternation = %v, want %v", addressIPs(got), want)
	}
}

func TestSortAddresses_MaxConsecutiveSameFamilyCap(t *testing.T) {
	input := []he.Address{
		addr("2001:db8::1", 443),
		addr("2001:db8::2", 443),
		addr("2001:db8::3", 443),
		addr("2001:db8::4", 443),
		addr("198.51.100.1", 443),
		addr("198.51.100.2", 443),
	}

	cases := []struct {
		name   string
		maxRun int
		want   []string
	}{
		{
			name:   "cap2 blocks",
			maxRun: 2,
			want: []string{
				"2001:db8::1", "2001:db8::2",
				"198.51.100.1", "198.51.100.2",
				"2001:db8::3", "2001:db8::4",
			},
		},
		{
			name:   "cap3 blocks",
			maxRun: 3,
			want: []string{
				"2001:db8::1", "2001:db8::2", "2001:db8::3",
				"198.51.100.1", "198.51.100.2",
				"2001:db8::4",
			},
		},
		{
			name:   "negative disables alternation",
			maxRun: -1,
			want: []string{
				"2001:db8::1", "2001:db8::2", "2001:db8::3", "2001:db8::4",
				"198.51.100.1", "198.51.100.2",
			},
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := he.SortAddresses(input, tc.maxRun)
			if !reflect.DeepEqual(addressIPs(got), tc.want) {
				t.Fatalf("maxRun=%d order = %v, want %v", tc.maxRun, addressIPs(got), tc.want)
			}
			assertMaxRun(t, got, tc.maxRun)
		})
	}
}

func TestSortAddresses_IPv6FirstWithShuffledInput(t *testing.T) {
	input := []he.Address{
		addr("198.51.100.9", 443),
		addr("198.51.100.2", 443),
		addr("2001:db8::9", 443),
		addr("2001:db8::1", 443),
	}
	got := he.SortAddresses(input, 1)
	if got[0].Family() != he.FamilyIPv6 {
		t.Fatalf("first candidate family = %v, want IPv6 (%s)", got[0].Family(), got[0].NetworkAddress())
	}
	// Equal RFC 6724 precedence keeps stable resolver/input order within a
	// family; strict alternation then emits the first IPv6, first IPv4, ...
	want := []string{
		"2001:db8::9",
		"198.51.100.9",
		"2001:db8::1",
		"198.51.100.2",
	}
	if !reflect.DeepEqual(addressIPs(got), want) {
		t.Fatalf("shuffled alternation = %v, want %v", addressIPs(got), want)
	}
}

// assertMaxRun verifies no same-family run exceeds maxRun when maxRun >= 1
// and both families are present.
func assertMaxRun(t *testing.T, addresses []he.Address, maxRun int) {
	t.Helper()
	if maxRun < 1 {
		return
	}
	last := he.FamilyUnknown
	run := 0
	for i, a := range addresses {
		f := a.Family()
		if f == last {
			run++
		} else {
			last = f
			run = 1
		}
		if run > maxRun {
			t.Fatalf("run of %s length %d exceeds cap %d at index %d: %v", f, run, maxRun, i, addressIPs(addresses))
		}
	}
}
